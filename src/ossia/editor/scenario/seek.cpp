#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/seek.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/editor/state/state.hpp>
#include <ossia/editor/state/state_element.hpp>
#include <ossia/network/value/destination.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <functional>
#include <utility>

namespace ossia
{
namespace
{
struct seek_lists
{
  seek_value* values{};
  seek_scene* scenes{};
  scene_clock* clocks{};
  //! The clock whose scene sends its state
  const scene_clock* sender{};
  seek_scope::pass_start pass;
  double speed{};
  int32_t sample{};
  int depth{};
  int ignored{};
  int known{};
  bool silent{};
  bool starting{};
  bool reached{};
  time_interval* moved{};
  //! The states at the position
  std::vector<seek_state> states;
};
thread_local constinit seek_lists g_seek;
constinit std::atomic<uint64_t> g_serial{};

template <typename T, typename F>
T* merge_lists(T* a, T* b, F before) noexcept
{
  T* first{};
  T** last = &first;
  while(a && b)
  {
    T*& from = before(*b, *a) ? b : a;
    *last = from;
    last = &from->next;
    from = from->next;
  }
  *last = a ? a : b;
  return first;
}

//! Stable, in place. bins[i] has 2^i elements or none.
template <typename T, typename F>
T* sort_list(T* list, F before) noexcept
{
  std::array<T*, 48> bins{};
  while(list)
  {
    T* one = list;
    list = std::exchange(one->next, nullptr);
    std::size_t i = 0;
    for(; i < bins.size() - 1 && bins[i]; i++)
      one = merge_lists(std::exchange(bins[i], nullptr), one, before);
    bins[i] = bins[i] ? merge_lists(bins[i], one, before) : one;
  }
  T* res{};
  for(T* bin : bins)
    if(bin)
      res = merge_lists(bin, res, before);
  return res;
}

bool same_part(const seek_value& a, const seek_value& b) noexcept
{
  return a.part && b.part && a.part->index == b.part->index
         && a.part->unit == b.part->unit;
}

//! What passes start with, by target, then in the order of what is set then.
//! `list` is sorted by target and age, and the latest of a pass comes first.
void rank_passes(seek_value* list) noexcept
{
  while(list)
  {
    const auto same = [first = list](const seek_value& v) {
      return v.target == first->target && v.when.age == first->when.age
             && v.when.at_end == first->when.at_end
             && v.when.pass.start == first->when.pass.start;
    };
    const auto rank = [](const seek_order& o) {
      if(o.by_node)
        return uint64_t(1) << 63 | o.node;
      return o.before > 0 ? o.pass.node : o.node;
    };
    const auto latest = rank(list->when);
    for(; list && same(*list); list = list->next)
      list->rank = list->when.before > 0 ? latest : rank(list->when);
  }
}

//! Sets the status of all the values, and returns those that are kept
seek_value* keep_latest(seek_value* v, bool starting) noexcept
{
  const auto latest_first = [](auto key) {
    return [key](const seek_value& a, const seek_value& b) {
      if(a.target != b.target)
        return std::less<>{}(a.target, b.target);
      if(a.when.age != b.when.age)
        return a.when.age < b.when.age;
      if(a.when.at_end != b.when.at_end)
        return b.when.at_end;
      if(key(a) != key(b))
        return std::less<>{}(key(b), key(a));
      return b.when < a.when;
    };
  };
  v = sort_list(v, latest_first([](const seek_value& a) { return a.when.pass.start; }));
  rank_passes(v);
  v = sort_list(v, latest_first([](const seek_value& a) { return a.rank; }));

  seek_value* kept{};
  while(v)
  {
    const void* const target = v->target;
    bool whole = false;
    bool sent_now = false;
    int count = 0;
    while(v && v->target == target)
    {
      seek_value* const next = v->next;
      bool lost = whole;
      if(v->partial)
        for(auto k = kept; !lost && k && k->target == target; k = k->next)
          lost = same_part(*k, *v);

      v->status = lost ? seek_value::dropped : seek_value::kept;
      if(!lost)
      {
        whole = !v->partial;
        // Sent by its owner, it would come after a newer part
        if(!v->by_owner)
          sent_now = true;
        else if(sent_now && !starting)
          v->by_owner = false;
        v->next = std::exchange(kept, v);
        count++;
      }
      v = next;
    }
    for(auto k = kept; k && k->target == target; k = k->next)
      k->shared = count > 1;
  }
  return kept;
}
}

seek_scope::seek_scope(kind k, int32_t sample, double speed) noexcept
    : m_previous_speed{g_seek.speed}
    , m_kind{k}
    , m_previous_sample{g_seek.sample}
{
  auto& g = g_seek;
  if(g.depth++ == 0)
  {
    g.sample = sample;
    g.silent = m_kind == silent || m_kind == reached;
    g.starting = m_kind == start;
    g.reached = m_kind == keep || m_kind == reached;
    g.moved = nullptr;
    if(g.reached)
      g_serial.fetch_add(1, std::memory_order_relaxed);
  }
  g.ignored += m_kind == ignore || m_kind == known;
  g.known += m_kind == known;
  if(speed != 0.)
    g.speed = speed;
}

seek_scope::~seek_scope()
{
  auto& g = g_seek;
  g.ignored -= m_kind == ignore || m_kind == known;
  g.known -= m_kind == known;
  g.speed = m_previous_speed;
  if(g.depth == 1)
  {
    settle();
    g.silent = false;
    g.reached = false;
  }
  if(--g.depth == 0)
    g.sample = m_previous_sample;
}

bool seek_scope::collects() noexcept
{
  return g_seek.depth > 0 && g_seek.ignored == 0;
}

bool seek_scope::is_known() noexcept
{
  return g_seek.known > 0;
}

bool seek_scope::sends_reached() noexcept
{
  return g_seek.reached;
}

void seek_scope::moves(time_interval& itv) noexcept
{
  if(g_seek.reached && !g_seek.moved && collects())
    g_seek.moved = &itv;
}

void seek_scope::add_reached(const std::shared_ptr<graph_node>& state)
{
  g_seek.states.push_back({state->graph_order, state});
}

uint64_t seek_scope::serial() noexcept
{
  return g_serial.load(std::memory_order_relaxed);
}

seek_sends seek_scope::sends(time_value date, bool by_offset) noexcept
{
  if(g_seek.silent && date == 0_tv)
    return seek_sends::latest;
  if(is_known() || collects())
    return g_seek.silent ? seek_sends::nothing : seek_sends::kept;
  return by_offset || date == 0_tv ? seek_sends::latest : seek_sends::nothing;
}

double seek_scope::speed() noexcept
{
  return g_seek.speed;
}

seek_frame seek_scope::at(time_value date) noexcept
{
  return {
      .date = date,
      .limit = g_seek.pass.limit,
      .pass = g_seek.pass.pass,
      .speed = g_seek.speed != 0. ? g_seek.speed : 1.,
      .running = true,
      .by_owner = true};
}

seek_scope::pass_start seek_scope::set_pass(pass_start p) noexcept
{
  return std::exchange(g_seek.pass, p);
}

bool seek_scope::add(seek_value& v, const seek_order& when) noexcept
{
  if(g_seek.silent && !when.at_position)
  {
    v.status = seek_value::dropped;
    return false;
  }
  if(when.wrapped && when.before > 0)
    return false;
  if(v.status == seek_value::listed)
  {
    if(when < v.when)
      return false;
  }
  else
  {
    v.status = seek_value::listed;
    v.next = std::exchange(g_seek.values, &v);
  }
  v.when = when;
  return true;
}

void seek_scope::add(seek_scene& s, const seek_order& when) noexcept
{
  if(!s.clock || s.clock == g_seek.sender || when.only_values)
    return;
  if(!s.listed)
  {
    s.listed = true;
    s.next = std::exchange(g_seek.scenes, &s);
    s.when = when;
  }
  else if(s.when < when)
  {
    s.when = when;
  }
}

void seek_scope::add(scene_clock& c, const seek_frame& f) noexcept
{
  if(f.only_values)
    return;
  auto& s = c.m_sought;
  if(!s.listed)
  {
    s = {.next = std::exchange(g_seek.clocks, &c), .listed = true};
  }
  s.spans[0] = s.spans[1];
  s.spans[1] = {.from = f.age_of(time_value{}), .to = f.running ? -1 : f.age};

  if(c.m_held)
    return;
  for(auto& m : c.m_markers)
  {
    if(m.date.impl >= f.date.impl + f.ended)
      break;
    m.seek.clock = &c;
    m.seek.request = &m.request;
    add(m.seek, f.order_of(m.date));
  }
}

namespace
{
//! A request waits for the interval of its clock to start. Leaves out those
//! that come after its end.
template <typename F>
seek_scene* scenes_in_time(seek_scene* list, F place) noexcept
{
  seek_scene* res{};
  while(list)
  {
    seek_scene* s = std::exchange(list, list->next);
    if(place(*s))
      s->next = std::exchange(res, s);
    else
      s->listed = false;
  }
  const auto marker
      = [](const seek_scene& s) { return s.request->source == scene_source::marker; };
  return sort_list(res, [=](const seek_scene& a, const seek_scene& b) {
    if(a.when.same_date(b.when) && marker(a) != marker(b))
      return marker(a);
    return a.when < b.when;
  });
}
}

void seek_scope::settle() noexcept
{
  auto& g = g_seek;

  const auto place = [](seek_scene& s) {
    const auto& c = s.clock->m_sought;
    if(!c.listed)
      return false;
    const scene_clock::sought::span* next{};
    for(const auto& span : c.spans)
    {
      if(span.from < 0)
        continue;
      if(s.when.age <= span.from && s.when.age > span.to)
        return true;
      if(s.when.age > span.from && !next)
        next = &span;
    }
    if(!next)
      return false;
    s.when.before += s.when.age - next->from;
    s.when.age = next->from;
    return true;
  };

  auto scenes = scenes_in_time(std::exchange(g.scenes, nullptr), place);
  while(scenes)
  {
    // All that is asked at a date, then what the states of these scenes ask
    seek_scene* asked = scenes;
    seek_scene* last = scenes;
    while(last->next && last->next->when.same_date(asked->when))
      last = last->next;
    scenes = std::exchange(last->next, nullptr);

    for(int chain = 0; asked; chain++)
    {
      for(auto s = asked; s; s = s->next)
        if(chain <= scene_clock::max_chain)
          s->clock->seek(*s->request, s->when.age);
      while(asked)
      {
        seek_scene* s = std::exchange(asked, asked->next);
        s->listed = false;
        if(!std::exchange(s->clock->m_sought.changed, false))
          continue;
        if(auto writer = s->clock->state_of(s->clock->m_sought.scene))
        {
          g.sender = s->clock;
          writer->held(
              {.age = s->when.age, .before = s->when.before, .pass = s->when.pass});
          g.sender = nullptr;
        }
      }
      asked = scenes_in_time(std::exchange(g.scenes, nullptr), place);
    }
  }

  for(auto c = std::exchange(g.clocks, nullptr); c;)
    c = c->end_seek();

  if(g.reached && g.moved)
  {
    std::sort(g.states.begin(), g.states.end(), [](const auto& a, const auto& b) {
      return a.node < b.node;
    });
    g.moved->set_reached(g.states);
  }
  g.states.clear();

  seek_value* kept = keep_latest(std::exchange(g.values, nullptr), g.starting);
  if(!kept)
    return;
  kept = sort_list(
      kept, [](const seek_value& a, const seek_value& b) { return a.when < b.when; });

  ossia::state parts;
  while(kept)
  {
    seek_value& v = *std::exchange(kept, kept->next);
    if(v.by_owner)
    {
      // What is at the position is part of what plays next
      v.before_tick = !g.starting && v.when.age > 0;
      continue;
    }
    if(v.when.at_position && g.moved)
    {
      v.status = seek_value::waiting;
      continue;
    }
    v.status = seek_value::dropped;
    try
    {
      v.send(v, g.sample, v.shared ? &parts : nullptr);
    }
    catch(const std::exception& e)
    {
      ossia::logger().error("A value could not be sent: {}", e.what());
    }
  }
  if(!parts.empty())
    parts.launch();
}
}
