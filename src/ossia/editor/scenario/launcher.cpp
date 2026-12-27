#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_utils.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/math.hpp>
#include <ossia/editor/scenario/detail/continuity.hpp>
#include <ossia/editor/scenario/launcher.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/network/value/value_conversion.hpp>

#include <libremidi/message.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace ossia
{
namespace
{
constexpr int64_t never = std::numeric_limits<int64_t>::max();
//! In a tick, for each lane, unless its nodes were given room for more. Clips
//! without a length would follow each other forever.
constexpr int max_passes = int(graph_node::split_requests) - 2;
//! Requests kept for what must not be lost
constexpr std::size_t stop_room = 16;

int64_t length_of(const clip_settings& s) noexcept
{
  return s.length.infinite() ? never : std::max<int64_t>(s.length.impl, 0);
}

int64_t content_length(const launcher_clip& c) noexcept
{
  return c.player->content()->get_nominal_duration().impl;
}

//! A part of the content that loops, whatever the length of the window. Without
//! one, it is the window that loops.
struct own_loop
{
  clip_loop loop;
  //! In the time of the content, how far the first pass goes: one that starts
  //! inside of the loop ends where it started.
  int64_t first{};

  [[nodiscard]] int64_t lead_in() const noexcept { return first - loop.length(); }
};
std::optional<own_loop> loop_of(const launcher_clip& c) noexcept
{
  const auto& s = c.settings;
  if(s.end != clip_end_mode::loop || s.loop_length <= time_value{})
    return std::nullopt;
  const auto loop = clip_loop::of(s, content_length(c));
  if(loop.length() <= 0)
    return std::nullopt;
  return own_loop{
      loop, std::max(loop.end - loop.fold(s.content_start.impl), loop.length())};
}

bool is_looped(const launcher_clip& c) noexcept
{
  return c.settings.end == clip_end_mode::loop && content_length(c) > 0
         && (length_of(c.settings) > 0 || loop_of(c));
}

//! The window is the whole content: it loops in its own time, which may not be
//! the one of the launcher.
bool loops_by_itself(const launcher_clip& c) noexcept
{
  if(!is_looped(c) || c.settings.content_start != time_value{} || loop_of(c))
    return false;
  if(c.settings.length.infinite())
    return true;
  const double played = double(c.settings.length.impl) * c.player->content()->get_speed(time_value{});
  return std::abs(played - double(content_length(c))) <= 2.;
}

bool starts(const launcher_clip& c) noexcept
{
  return !c.ends || c.ends->starts();
}

bool starts_on_trigger(const launcher_clip& c) noexcept
{
  return c.ends && c.ends->starts_on_trigger();
}

bool ends_on_trigger(const launcher_clip& c) noexcept
{
  return c.ends && c.ends->ends_on_trigger();
}

struct own_passes
{
  int64_t period{};  //!< In the time of the launcher
  int64_t lead_in{}; //!< The same
  time_value loop_start{}; //!< See clip_settings
  time_value loop_length{};
};
//! For a clip that is not cut at each of its passes: it has its own loop, or
//! there would be too many.
std::optional<own_passes> counted_passes(const launcher_clip& c) noexcept
{
  const auto& content = *c.player->content();
  if(!is_looped(c) || content.has_tempo())
    return std::nullopt;
  const double speed = content.get_speed(time_value{});
  if(!(speed > 0.))
    return std::nullopt;

  own_passes res;
  const int64_t whole = content_length(c);
  if(const auto own = loop_of(c))
  {
    res.period = std::llround(double(own->loop.length()) / speed);
    res.lead_in = std::llround(double(own->lead_in()) / speed);
    res.loop_start = c.settings.loop_start;
    res.loop_length = c.settings.loop_length;
  }
  else if(loops_by_itself(c))
  {
    if(whole >= clip::short_loop.impl)
      return std::nullopt;
    res.period = c.settings.length.infinite() ? std::llround(double(whole) / speed)
                                              : c.settings.length.impl;
  }
  else
  {
    if(c.settings.length.infinite() || c.settings.content_start < time_value{})
      return std::nullopt;
    const int64_t length = std::llround(double(c.settings.length.impl) * speed);
    if(length <= 0 || length >= clip::short_loop.impl
       || length > whole - c.settings.content_start.impl)
      return std::nullopt;
    res.period = c.settings.length.impl;
    res.loop_start = c.settings.content_start;
    res.loop_length = time_value{length};
  }
  return res.period > 0 ? std::optional{res} : std::nullopt;
}
}

void launcher_content::add(launcher_lane l)
{
  auto& added = m_lanes.emplace_back();
  static_cast<launcher_lane&>(added) = std::move(l);
}

void launcher_content::add_scene(int32_t id, std::string name)
{
  m_scenes.push_back({id, std::move(name)});
}

void launcher_content::add(int32_t lane, launcher_clip c)
{
  const auto l = ossia::find_if(m_lanes, [=](const auto& l) { return l.id == lane; });
  const auto s
      = ossia::find_if(m_scenes, [&](const auto& s) { return s.id == c.scene; });
  if(l == m_lanes.end() || s == m_scenes.end())
    return;
  auto& added = m_clips.emplace_back();
  static_cast<launcher_clip&>(added) = std::move(c);
  added.lane = int32_t(l - m_lanes.begin());
  added.row = int32_t(s - m_scenes.begin());
}

void launcher_content::keep(int32_t lane, int32_t scene)
{
  if(auto l = find_lane(lane))
    l->kept.push_back(scene);
}

void launcher_content::replace(int32_t clip, int32_t by)
{
  m_replacements.emplace_back(clip, by);
}

void launcher_content::add_replaced(
    int32_t lane, launcher_clip c, int32_t by, std::optional<clip_place> place,
    bool back)
{
  const auto l = ossia::find_if(m_lanes, [=](const auto& l) { return l.id == lane; });
  if(l == m_lanes.end())
    return;
  auto& added = m_replaced.emplace_back();
  static_cast<launcher_clip&>(added) = std::move(c);
  added.lane = int32_t(l - m_lanes.begin());
  added.by_id = by;
  added.place = place;
  added.back = back;
}

void launcher_content::finish()
{
  std::stable_sort(m_clips.begin(), m_clips.end(), [](const auto& a, const auto& b) {
    return std::pair{a.lane, a.row} < std::pair{b.lane, b.row};
  });
  auto it = m_clips.data();
  const auto end = it + m_clips.size();
  for(std::size_t i = 0; i < m_lanes.size(); i++)
  {
    m_lanes[i].begin = it;
    while(it != end && it->lane == int32_t(i))
      ++it;
    m_lanes[i].end = it;
  }

  m_by_id.reserve(m_clips.size());
  for(auto& c : m_clips)
  {
    m_by_id.emplace_back(c.id, &c);
    if(c.trigger)
      m_triggered.push_back(&c);
  }
  const auto by_first
      = [](const auto& a, const auto& b) { return a.first < b.first; };
  std::stable_sort(m_by_id.begin(), m_by_id.end(), by_first);

  for(auto& c : m_replaced)
    if(const auto by = find(c.by_id); by && by->lane == c.lane)
      c.by = by;
}

auto launcher_content::find(int32_t clip) noexcept -> placed_clip*
{
  const auto it = std::partition_point(
      m_by_id.begin(), m_by_id.end(), [=](const auto& p) { return p.first < clip; });
  return it != m_by_id.end() && it->first == clip ? it->second : nullptr;
}

auto launcher_content::find_replaced(int32_t clip) noexcept -> placed_clip*
{
  const auto it
      = ossia::find_if(m_replaced, [=](const auto& c) { return c.id == clip; });
  return it != m_replaced.end() ? &*it : nullptr;
}

auto launcher_content::find_lane(int32_t id) noexcept -> lane*
{
  const auto it = ossia::find_if(m_lanes, [=](const auto& l) { return l.id == id; });
  return it != m_lanes.end() ? &*it : nullptr;
}

launcher_inputs::launcher_inputs()
{
  m_inlets.push_back(&launch);
  m_inlets.push_back(&notes);
}

launcher_inputs::~launcher_inputs() = default;

std::string launcher_inputs::label() const noexcept
{
  return "launcher_inputs";
}

void launcher_inputs::all_notes_off() noexcept { }

void launcher_inputs::run(const token_request&, exec_state_facade) noexcept
{
  // Without cables, what is there comes from an address, and was read already.
  if(m_launcher)
  {
    if(!launch.sources.empty())
      for(const auto& v : launch->get_data())
        m_launcher->read(v.value, int32_t(v.timestamp), true);
    if(!notes.sources.empty())
      m_launcher->read(*notes);
  }
  // Several tokens may run on the same data.
  launch->clear();
  notes->messages.clear();
}

launcher::launcher(std::shared_ptr<const execution_state> st)
    : m_state{std::move(st)}
    , m_content{std::make_unique<launcher_content>()}
    , m_inputs{std::make_shared<launcher_inputs>()}
{
  auto n = std::make_shared<nodes::forward_node>();
  n->audio_in.sources.reserve(128);
  node = std::move(n);
  m_inputs->m_launcher = this;
}

launcher::~launcher()
{
  m_inputs->m_launcher = nullptr;
}

void launcher::swap_content(std::unique_ptr<launcher_content>& content) noexcept
{
  auto& next = *content;
  const auto replacement = [&](int32_t id) -> placed_clip* {
    const auto it = ossia::find_if(
        next.m_replacements, [&](const auto& p) { return p.first == id; });
    return it != next.m_replacements.end() ? next.find(it->second) : nullptr;
  };
  for(const auto c : m_content->m_triggered)
    if(c->trigger->held())
    {
      auto n = next.find(c->id);
      if(!n || next.m_lanes[n->lane].id != m_content->m_lanes[c->lane].id)
        n = replacement(c->id);
      if(n && n->trigger != c->trigger && !(n->trigger && n->trigger->held()))
        push({.clip = n->id, .kind = launcher_request::release}, false);
    }
  if(m_late)
    for(const auto& c : m_content->m_clips)
      if(c.late.asked)
        if(const auto n = next.find(c.id))
          n->late = c.late;
  for(auto& old : m_content->m_lanes)
  {
    auto l = next.find_lane(old.id);
    const auto release = old.release;
    const auto same = [&](placed_clip* c) -> placed_clip* {
      if(!l || !c)
        return nullptr;
      if(auto n = next.find(c->id);
         n && n->player == c->player && n >= l->begin && n < l->end)
        return n;
      auto n = next.find_replaced(c->id);
      if(!n || n->player != c->player || &next.m_lanes[n->lane] != l)
        return nullptr;
      n->due |= c->due;
      return n;
    };

    for(auto& t : old.tails)
    {
      if(auto n = same(t.clip))
      {
        t.clip = n;
        n->player->set_ends(n->ends.get());
        l->tails.push_back(t);
      }
      else if(t.clip->player)
        t.clip->player->leave();
    }

    if(auto n = same(old.current))
    {
      const bool was_alone
          = old.counted || loops_by_itself(*old.current) || loop_of(*old.current);
      const int64_t inside = std::max<int64_t>(
          0, (n->player->content()->get_date() - n->settings.content_start).impl);
      l->position = old.position;
      l->passes = old.passes;
      l->played = old.played;
      l->since = old.since;
      l->launch = old.launch;
      l->taken = old.taken;
      l->current = n;
      apply_settings(*l);
      if(l->counted)
      {
        if(!old.counted || l->period != old.period || l->lead_in != old.lead_in)
        {
          const double speed = n->player->content()->get_speed(time_value{});
          int64_t in_pass = inside;
          if(const auto own = loop_of(*n))
          {
            const int64_t start = own->loop.fold(n->settings.content_start.impl);
            in_pass = n->player->content()->get_date().impl - start;
            if(in_pass < 0)
              in_pass = std::max<int64_t>(0, in_pass + own->loop.length());
          }
          l->position
              = l->passes * l->period
                + std::min(int64_t(double(in_pass) / speed), l->lead_in + l->period);
        }
      }
      else if(was_alone && !loops_by_itself(*n) && !loop_of(*n))
        l->position = inside;
    }
    else if(old.current)
    {
      remove(old);
    }

    if(auto& r = old.restart; l && !l->current && r.clip >= 0)
    {
      if(auto n = same(r.by))
      {
        l->restart = r;
        l->restart.by = n;
      }
      else if(const auto c = replacement(r.clip);
              c && c->player && c >= l->begin && c < l->end)
      {
        l->restart = {c, r.position, r.time, c->id};
      }
    }
    old.restart = {};

    if(l)
    {
      l->late = old.late;
      l->told = old.told;
      l->asked = old.asked;
      if(l->current || l->restart.by)
        l->release = release;
      if(old.next.kind == lane_status::stop && (l->current || l->restart.by))
        l->next = old.next;
      else if(auto n = same(old.next.clip))
      {
        l->next = old.next;
        l->next.clip = n;
      }
      if(l->next.kind == lane_status::nothing)
        l->next = std::exchange(l->release, {});
    }
    if(auto n = same(old.over); n && !l->current && (n->by_id < 0 || n->back))
    {
      l->over = n;
      l->since = old.since;
      l->launch = old.launch;
    }
    old.current = nullptr;
    old.over = nullptr;
    old.next = {};
    old.tails.clear();
  }
  std::swap(content, m_content);
  if(!unmuted())
    mute_impl(true);
  if(bypassed())
    bypass_impl(true);
}

void launcher::take_over(int32_t replaced) noexcept
{
  if(auto c = m_content->find_replaced(replaced))
    c->due = true;
}

bool launcher::uses(const ossia::clip& c) const noexcept
{
  const auto is = [&](const placed_clip* p) { return p && p->player.get() == &c; };
  return ossia::any_of(m_content->m_lanes, [&](const lane& l) {
    return is(l.current) || is(l.over) || is(l.next.clip) || is(l.restart.by)
           || ossia::any_of(l.tails, [&](const auto& t) { return is(t.clip); });
  });
}

std::shared_ptr<ossia::clip> launcher::release(const ossia::clip& c) noexcept
{
  const auto of = [&](auto& clips) {
    const auto it
        = ossia::find_if(clips, [&](const auto& p) { return p.player.get() == &c; });
    return it != clips.end() ? &*it : nullptr;
  };
  auto found = of(m_content->m_clips);
  if(!found)
    found = of(m_content->m_replaced);
  if(found)
  {
    auto& placed = *found;
    auto& l = m_content->m_lanes[placed.lane];
    if(l.current == &placed)
      remove(l);
    if(l.over == &placed)
      l.over = nullptr;
    if(l.restart.by == &placed)
      l.restart.by = nullptr;
    if(l.next.clip == &placed)
      l.next = {};
    for(auto it = l.tails.begin(); it != l.tails.end();)
    {
      if(it->clip == &placed)
      {
        placed.player->leave();
        it = l.tails.erase(it);
      }
      else
        ++it;
    }
    return std::exchange(placed.player, nullptr);
  }
  return nullptr;
}

void launcher::set_scenes(std::shared_ptr<scene_clock>& clock) noexcept
{
  if(m_scenes == clock)
    return;
  std::swap(m_scenes, clock);
  m_new_run = true;
}

void launcher::set_log(std::shared_ptr<performance_log>& next) noexcept
{
  if(m_log)
  {
    for(const auto& l : m_content->m_lanes)
      if(l.current)
        log(performance_event::stop, l, 0, 0);
    log(performance_event::end, {}, 0, 0);
  }
  std::swap(m_log, next);
  m_log_begun = false;
}

void launcher::begin_log(time_value date) noexcept
{
  m_log_begun = true;
  m_log_start = m_time;
  log(performance_event::begin, {}, 0, date.impl);
  for(const auto& l : m_content->m_lanes)
    if(l.current)
      log(performance_event::start, l, 0, pass_position(l));
}

void launcher::log(
    performance_event::kind_t k, const lane& l, int64_t into, int64_t position) noexcept
{
  if(!m_log || !m_log_begun)
    return;
  if(!m_log->events.try_enqueue(
         {.time = m_time - m_log_start + into,
          .position = position,
          .lane = l.id,
          .clip = l.current ? l.current->id : -1,
          .kind = k,
          .gain = l.gain}))
    m_log->lost.fetch_add(1, std::memory_order_relaxed);
}

request_order launcher::order_of(int32_t sample) noexcept
{
  return m_scenes ? m_scenes->order_of(sample) : request_order{};
}

bool launcher::request(const launcher_request& r) noexcept
{
  return push(r, false);
}

bool launcher::push(const launcher_request& r, bool next) noexcept
{
  const auto order = order_of(r.sample);
  if(r.kind == launcher_request::stop_all && m_scenes)
    m_scenes->request(
        {.sample = r.sample,
         .kind = scene_request::cancel,
         .source = scene_source::launcher,
         .from_node = next});

  const bool starts = r.kind == launcher_request::press || r.kind == launcher_request::start;
  const std::size_t room = m_requests.capacity() - (starts ? stop_room : 0);
  if(m_requests.size() < room)
  {
    m_requests.push_back(
        {r, order, next || !m_state ? int64_t{-1} : m_state->samples_since_start});
    if(starts && m_late)
      if(auto c = m_content->find(r.clip))
        c->late.asked = false;
    return true;
  }
  if(starts)
  {
    m_refused.fetch_add(1, std::memory_order_relaxed);
    return false;
  }

  push_late(r, order);
  return true;
}

void launcher::push_late(const launcher_request& r, request_order order) noexcept
{
  const launcher_content::late_stop late{
      .order = order,
      .rate = r.rate,
      .sample = r.sample,
      .asked = true,
      .releases = r.kind == launcher_request::release};
  const auto stop = [&](lane& l) {
    l.late = late;
    l.asked = order;
    m_late = true;
  };
  switch(r.kind)
  {
    case launcher_request::stop_all:
      for(auto& l : m_content->m_lanes)
        stop(l);
      return;
    case launcher_request::stop_lane:
      if(auto l = m_content->find_lane(r.lane))
        stop(*l);
      return;
    default:
      if(auto c = m_content->find(r.clip);
         c && (!late.releases || c->launch.mode == launch_mode::gate))
      {
        c->late = late;
        m_late = true;
      }
      return;
  }
}

void launcher::stop_late(lane& l, int64_t into) noexcept
{
  l.late.asked = false;
  if(l.late.order < l.asked)
    return;
  play(l, into);
  ask_stop(l, l.late.rate >= 0. ? l.late.rate : m_content->default_rate, into);
}

void launcher::stop_late(int64_t reached) noexcept
{
  m_late = false;
  const auto into = [&](const launcher_content::late_stop& late) {
    return std::clamp<int64_t>(into_of(late.sample), reached, m_length - 1);
  };
  for(auto& c : m_content->m_clips)
    if(std::exchange(c.late.asked, false))
      handle(
          launcher_request{
              .rate = c.late.rate,
              .clip = c.id,
              .kind = c.late.releases ? launcher_request::release
                                      : launcher_request::stop},
          into(c.late), c.late.order);
  for(auto& l : m_content->m_lanes)
    if(l.late.asked)
      stop_late(l, into(l.late));
}

void launcher::read(const ossia::value& v, int32_t sample, bool next) noexcept
{
  auto& content = *m_content;
  // Null for none
  const auto lane_of = [&](const ossia::value& v) -> lane* {
    if(auto s = v.target<std::string>())
    {
      auto it = ossia::find_if(content.m_lanes, [&](auto& l) { return l.name == *s; });
      return it != content.m_lanes.end() ? &*it : nullptr;
    }
    const int i = ossia::convert<int>(v);
    return ossia::valid_index(i, content.m_lanes) ? &content.m_lanes[i] : nullptr;
  };
  const auto scene_of = [&](const ossia::value& v) -> int32_t {
    if(auto s = v.target<std::string>())
    {
      auto it = ossia::find_if(content.m_scenes, [&](auto& l) { return l.name == *s; });
      return it != content.m_scenes.end() ? it->id : -1;
    }
    const int i = ossia::convert<int>(v);
    return ossia::valid_index(i, content.m_scenes) ? content.m_scenes[i].id : -1;
  };
  const auto clip_at = [&](const lane& l, int32_t scene) -> placed_clip* {
    for(auto c = l.begin; c != l.end; ++c)
      if(c->scene == scene)
        return c;
    return nullptr;
  };

  launcher_request r;
  r.sample = sample;
  const auto go = [&](const ossia::value& lane_v, const ossia::value& scene_v, bool on) {
    const auto l = lane_of(lane_v);
    const bool stops = !scene_v.target<std::string>() && ossia::convert<int>(scene_v) < 0;
    if(!l)
    {
      if(!lane_v.target<std::string>() && ossia::convert<int>(lane_v) < 0 && stops && on)
      {
        r.kind = launcher_request::stop_all;
        push(r, next);
      }
      return;
    }
    if(stops)
    {
      if(!on)
        return;
      r.kind = launcher_request::stop_lane;
      r.lane = l->id;
      push(r, next);
    }
    else if(const auto scene = scene_of(scene_v); scene >= 0)
    {
      if(const auto c = clip_at(*l, scene))
      {
        r.kind = on ? launcher_request::press : launcher_request::release;
        r.clip = c->id;
        push(r, next);
      }
    }
  };

  if(auto s = v.target<std::string>())
  {
    const std::string_view text = *s;
    for(auto& c : content.m_clips)
    {
      const auto& l = content.m_lanes[c.lane].name;
      const auto& scene = content.m_scenes[c.row].name;
      const bool named = !c.name.empty() && c.name == text;
      const bool placed = text.size() == l.size() + 1 + scene.size()
                          && text.starts_with(l) && text[l.size()] == '/'
                          && text.ends_with(scene);
      if(named || placed)
      {
        r.clip = c.id;
        push(r, next);
        return;
      }
    }
  }
  else if(auto l = v.target<std::vector<ossia::value>>())
  {
    if(l->size() >= 2)
      go((*l)[0], (*l)[1], l->size() < 3 || ossia::convert<float>((*l)[2]) > 0.f);
  }
  else if(auto p = v.target<ossia::vec2f>())
    go((*p)[0], (*p)[1], true);
  else if(auto p = v.target<ossia::vec3f>())
    go((*p)[0], (*p)[1], (*p)[2] > 0.f);
}

// A MIDI 1 note on of velocity 0 ends a note. In the graph it can still be a
// MIDI 2 note on of velocity 0, which libremidi gives back with a velocity of 1.
static bool starts_note(const libremidi::ump& u, const libremidi::message& m) noexcept
{
  if(m.get_message_type() != libremidi::message_type::NOTE_ON || m.bytes[2] == 0)
    return false;
  return cmidi2_ump_get_message_type(u.data) != CMIDI2_MESSAGE_TYPE_MIDI_2_CHANNEL
         || cmidi2_ump_get_midi2_note_velocity(u.data) != 0;
}

void launcher::read(const ossia::midi_port& notes) noexcept
{
  if(!m_scenes)
    return;
  const auto& scenes = m_scenes->scenes();

  // By date, as the messages of several cables are not sorted. Without room the
  // earliest goes: the latest wins.
  struct launch
  {
    int32_t sample{};
    int32_t row{};
  };
  ossia::static_vector<launch, 8> launches;
  for(const auto& ump : notes.messages)
  {
    const auto m = libremidi::midi1_from_ump(ump);
    if(!starts_note(ump, m))
      continue;
    const int row = m.bytes[1] - m_content->first_note;
    if(!ossia::valid_index(row, scenes))
      continue;
    const auto sample = int32_t(ump.timestamp);
    if(launches.size() == launches.capacity())
    {
      if(sample < launches.front().sample)
        continue;
      launches.erase(launches.begin());
    }
    launches.insert(
        std::upper_bound(
            launches.begin(), launches.end(), sample,
            [](int32_t s, const launch& l) { return s < l.sample; }),
        {sample, row});
  }

  for(const auto& [sample, row] : launches)
    m_scenes->request(
        {.rate = scenes[row].rate,
         .scene = scenes[row].id,
         .sample = sample,
         .source = scene_source::launcher,
         .from_node = true});
}

void launcher::read_addresses() noexcept
{
  if(!m_state)
    return;
  // Pulling does not change what others get.
  // What holds the launcher can loop inside a buffer: the values stay there.
  if(std::exchange(m_read_buffer, m_buffer) == m_buffer)
    return;
  auto& st = const_cast<execution_state&>(*m_state);
  auto& in = *m_inputs;
  if(in.launch.address && in.launch.sources.empty()
     && !(in.launch.flags & inlet::address_off))
  {
    in.launch->clear();
    graph_util::pull_from_parameter(in.launch, st);
    for(const auto& v : in.launch->get_data())
      read(v.value, int32_t(v.timestamp), false);
    in.launch->clear();
  }
  if(in.notes.address && in.notes.sources.empty()
     && !(in.notes.flags & inlet::address_off))
  {
    in.notes->messages.clear();
    graph_util::pull_from_parameter(in.notes, st);
    read(*in.notes);
    in.notes->messages.clear();
  }
}

int64_t launcher::into_of(int32_t sample) const noexcept
{
  const auto& tok = *m_tick;
  if(sample < 0 || tok.start_sample < 0 || tok.length_sample <= 0)
    return 0;
  const auto at = std::clamp<int64_t>(sample - tok.start_sample, 0, tok.length_sample);
  return std::llround(double(m_length) * double(at) / tok.length_sample);
}

void launcher::add_event(const event& e) noexcept
{
  if(m_events.size() == m_events.capacity())
    return;
  m_events.push_back(e);
  for(std::size_t j = m_events.size() - 1; j > 0 && m_events[j].into < m_events[j - 1].into;
      --j)
    std::swap(m_events[j], m_events[j - 1]);
}

void launcher::take_events(const token_request& tok) noexcept
{
  m_events.clear();
  const auto take_requests = [&](request_order at_start) {
    const int32_t end = tok.start_sample >= 0 && tok.length_sample > 0
                            ? tok.start_sample + tok.length_sample
                            : std::numeric_limits<int32_t>::max();
    auto kept = m_requests.begin();
    for(auto& q : m_requests)
    {
      if(q.buffer >= 0 && q.buffer != m_buffer)
        q.request.sample = -1;
      q.buffer = m_buffer;
      if(q.request.sample >= end)
      {
        *kept++ = q;
        continue;
      }
      event e;
      e.request = q.request;
      e.order = q.order;
      if(m_starting)
        e.order.date = std::max(e.order.date, at_start.date);
      e.into = into_of(q.request.sample);
      add_event(e);
    }
    m_requests.erase(kept, m_requests.end());
  };
  // What was asked before the start is for the start: its lanes do not play the
  // scene that is there.
  if(m_starting)
    take_requests(m_scenes ? m_scenes->project(tok).order : request_order{});
  if(m_scenes)
  {
    const auto span = m_scenes->project(tok);
    const auto late = [&](double quarters) {
      const double musical = tok.musical_end_position - tok.musical_start_position;
      return musical > 0. ? int64_t(quarters * double(m_length) / musical) : 0;
    };
    const auto add = [&](int32_t scene, int64_t into, double quarters,
                         request_order order) {
      event e;
      e.order = order;
      e.is_scene = true;
      e.scene = scene;
      e.into = into;
      e.late = late(quarters);
      add_event(e);
    };
    if(span.seq != m_scene_seq || m_new_run)
      if(span.scene >= 0)
        add(span.scene, 0, span.seq != m_scene_seq ? span.late : 0., span.order);
    m_scene_seq = span.seq;
    for(const auto& c : span.changes)
    {
      add(c.scene, std::clamp<int64_t>((c.date - tok.prev_date).impl, 0, m_length),
          c.late, c.order);
      m_scene_seq = c.seq;
    }
  }
  m_new_run = false;
  if(!std::exchange(m_starting, false))
    take_requests({});

  if(!m_content->m_triggered.empty())
  {
    event e;
    e.is_triggers = true;
    add_event(e);
  }
}

void launcher::take_triggers() noexcept
{
  const auto ask = [this](launcher_request::kind_t kind, const placed_clip& c) {
    handle(launcher_request{.clip = c.id, .kind = kind}, 0, order_of(-1));
  };
  // In a lane, one is launched.
  const placed_clip* pressed{};
  for(const auto c : m_content->m_triggered)
  {
    const auto change = c->trigger->take();
    if(change.released)
      ask(launcher_request::release, *c);
    if(!change.pressed)
      continue;
    if(pressed && pressed->lane != c->lane)
      ask(launcher_request::press, *pressed);
    pressed = c;
  }
  if(pressed)
    ask(launcher_request::press, *pressed);
}

std::pair<double, double> launcher::grid_at(double rate, double position) const noexcept
{
  return scene_clock::grid_at(*m_tick, rate, position);
}

std::optional<int64_t>
launcher::late(double rate, double tolerance, int64_t into) const noexcept
{
  const auto& tok = *m_tick;
  const double musical = tok.musical_end_position - tok.musical_start_position;
  if(tolerance <= 0. || !(tok.tempo > 0.) || !(musical > 0.))
    return std::nullopt;
  const auto [since, unit] = grid_at(
      rate, tok.musical_start_position + musical * (double(into) / double(m_length)));
  if(unit <= 0. || since * 60. / tok.tempo > tolerance)
    return std::nullopt;
  return int64_t(since * double(m_length) / musical);
}

int64_t launcher::next_point(double rate, int64_t from) const noexcept
{
  const auto& tok = *m_tick;
  const bool samples = tok.start_sample >= 0 && tok.length_sample > 0;
  const int64_t one = samples ? m_length / tok.length_sample : 1;
  int64_t res = never;
  tok.for_each_quantification_date(rate, [&](const quantification_point& p) {
    if(res != never)
      return;
    int64_t into = (p.date - tok.prev_date).impl;
    if(const double musical = tok.musical_end_position - tok.musical_start_position;
       samples && musical > 0.)
      into = into_of(
          tok.start_sample
          + int32_t(std::clamp<int64_t>(
              musical_to_frame(
                  p.position, tok.musical_start_position, tok.musical_end_position,
                  tok.length_sample),
              0, tok.length_sample - 1)));
    // A launch made on a point is for that point, even if it was rounded to the
    // sample after it.
    if(into >= from - one)
      res = std::max(into, from);
  });
  return res;
}

void launcher::wait(lane& l, launcher_content::waiting w, int64_t into) noexcept
{
  if(l.next.on_trigger && l.next.clip->ends)
    clip_ends::give_up(*l.next.clip->ends->start_sync);
  if(l.next.by_release && w.kind == lane_status::start)
  {
    l.release = l.next;
    l.release_fires = l.fires;
  }
  l.next = w;
  l.fires = w.kind == lane_status::nothing || w.at_end || w.on_trigger
                ? never
                : next_point(w.rate, into);
}

void launcher::launch(lane& l, placed_clip& c, double rate, int64_t into) noexcept
{
  const bool at_end = rate < 0. && c.launch.at_clip_end;
  const double r = rate >= 0. ? rate : c.launch.rate;
  if(at_end ? !l.current : r <= 0.)
    begin(l, c, into);
  else if(at_end)
    wait(l, {&c, 0., lane_status::start, true}, into);
  else if(const auto by = late(r, c.launch.late_tolerance, into))
    begin(l, c, into, *by);
  else
    wait(l, {&c, r, lane_status::start, false}, into);
}

void launcher::ask_stop(lane& l, double rate, int64_t into) noexcept
{
  l.restart = {};
  l.release = {};
  l.over = nullptr;
  if(!l.current)
    wait(l, {}, into);
  else if(rate <= 0. || late(rate, m_content->late_tolerance, into))
    end(l, into);
  else
    wait(l, {nullptr, rate, lane_status::stop, false}, into);
}

void launcher::ask_stop(
    lane& l, const placed_clip& c, double rate, int64_t into) noexcept
{
  if(rate >= 0. || !c.launch.at_clip_end)
    return ask_stop(l, rate >= 0. ? rate : c.launch.rate, into);
  l.release = {};
  if(!l.current)
    return wait(l, {}, into);
  wait(l, {nullptr, 0., lane_status::stop, true}, into);
  if(pass_left(l) == never)
    end(l, into);
}

void launcher::press(lane& l, placed_clip& c, double rate, int64_t into) noexcept
{
  const bool plays = l.current == &c;
  if(plays)
    l.release = {};
  switch(c.launch.mode)
  {
    case launch_mode::trigger:
      if(plays)
        return wait(l, {}, into);
      break;
    case launch_mode::toggle:
      if(plays)
      {
        // Not only what makes it start again
        if(l.next.kind != lane_status::nothing && l.next.clip != &c)
          return take_back(l, into);
        return ask_stop(l, c, rate, into);
      }
      if(l.next.clip == &c)
        return take_back(l, into);
      break;
    case launch_mode::gate:
      if(plays)
        return wait(l, {}, into);
      break;
    case launch_mode::retrigger:
      break;
  }
  launch(l, c, rate, into);
}

void launcher::handle(const event& e) noexcept
{
  if(e.is_scene)
    return change_scene(e.scene, e.into, e.late, e.order);
  if(e.is_triggers)
    return take_triggers();
  handle(e.request, e.into, e.order);
}

template <typename F>
void launcher::ask(lane& l, int64_t into, request_order order, F&& f) noexcept
{
  if(order < l.asked)
    return;
  if(l.late.asked && l.late.order < order)
    stop_late(l, into);
  play(l, into);
  const auto before = l.next.kind != lane_status::nothing ? l.next.before : l.asked;
  l.asked = order;
  f();
  l.next.before = before;
}

void launcher::take_back(lane& l, int64_t into) noexcept
{
  l.asked = l.next.before;
  drop_next(l, into);
}

void launcher::drop_next(lane& l, int64_t into) noexcept
{
  wait(l, {}, into);
  if(l.release.kind == lane_status::nothing)
    return;
  l.next = std::exchange(l.release, {});
  l.next.before = l.asked;
  l.fires = l.release_fires;
}

void launcher::end_released(lane& l, int64_t into) noexcept
{
  l.release = {};
  const auto waits = std::exchange(l.next, {});
  const auto fires = l.fires;
  end(l, into);
  l.next = waits;
  l.fires = fires;
  if(waits.at_end)
    start_waiting(l, into);
}

void launcher::handle(
    const launcher_request& r, int64_t into, request_order order) noexcept
{
  auto& content = *m_content;
  const auto stop_rate = r.rate >= 0. ? r.rate : content.default_rate;
  switch(r.kind)
  {
    case launcher_request::stop_all:
      for(auto& l : content.m_lanes)
        ask(l, into, order, [&] { ask_stop(l, stop_rate, into); });
      return;
    case launcher_request::stop_lane:
      if(auto l = content.find_lane(r.lane))
        ask(*l, into, order, [&] { ask_stop(*l, stop_rate, into); });
      return;
    default:
      break;
  }

  auto c = content.find(r.clip);
  if(!c)
    return;
  auto& l = content.m_lanes[c->lane];
  if(l.current && l.current->by == c)
  {
    play(l, into);
    l.current->due = true;
    take_over(l, into);
  }
  const bool releases = r.kind == launcher_request::release;
  if(!c->player && (r.kind == launcher_request::press || r.kind == launcher_request::start))
  {
    m_refused.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  switch(r.kind)
  {
    case launcher_request::press:
      return ask(l, into, order, [&] { press(l, *c, r.rate, into); });
    case launcher_request::start:
      return ask(l, into, order, [&] { launch(l, *c, r.rate, into); });
    case launcher_request::release:
      if(c->launch.mode != launch_mode::gate)
        return;
      [[fallthrough]];
    case launcher_request::stop:
      if(l.restart.clip == c->id)
        l.restart = {};
      play(l, into);
      if(l.next.clip == c)
        take_back(l, into);
      if(l.current != c)
        return;
      // Releasing a clip does not cancel what was launched meanwhile
      return ask(l, into, releases ? l.asked : order, [&] {
        const auto waits = releases && l.next.kind == lane_status::start
                               ? std::exchange(l.next, {})
                               : launcher_content::waiting{};
        ask_stop(l, *c, r.rate, into);
        l.next.by_release = releases && l.next.kind == lane_status::stop;
        if(!waits.clip)
          return;
        if(waits.at_end && !l.current)
          begin(l, *waits.clip, into);
        else
          wait(l, waits, into);
      });
    default:
      return;
  }
}

void launcher::change_scene(
    int32_t scene, int64_t into, int64_t late, request_order order) noexcept
{
  for(auto& l : m_content->m_lanes)
  {
    if(order < l.asked)
      continue;
    const auto c = scene_clip(l, scene);
    if(!c)
      continue;
    if(l.late.asked && l.late.order < order)
      stop_late(l, into);
    if(*c && (*c)->late.asked && (*c)->late.order < order)
      (*c)->late.asked = false;
    play(l, into);
    l.asked = order;
    if(*c && l.current && l.current->by == *c)
    {
      l.current->due = true;
      take_over(l, into);
    }
    if(*c && l.current == *c && (*c)->launch.legato)
    {
      l.release = {};
      wait(l, {}, into);
    }
    else if(!*c || !begin(l, **c, into, late, true))
      end(l, into);
  }
}

void launcher::apply_settings(lane& l) noexcept
{
  auto& c = *l.current;
  auto s = c.settings;
  s.gain *= l.gain;
  const auto passes = counted_passes(c);
  l.counted = bool(passes);
  l.lead_in = passes ? passes->lead_in : 0;
  if(is_looped(c))
  {
    s.length = time_value{Infinite};
    s.fade_out = time_value{};
    if(passes)
    {
      l.period = passes->period;
      s.loop_start = passes->loop_start;
      s.loop_length = passes->loop_length;
    }
    else if(l.passes > 0 && !loops_by_itself(c) && !loop_of(c))
      s.fade_in = time_value{};
  }
  else if(s.end == clip_end_mode::hold)
  {
    s.length = time_value{Infinite};
    s.fade_out = time_value{};
  }
  else if(ends_on_trigger(c))
  {
    s.length = s.max_length;
  }
  c.player->set_settings(s);
  c.player->set_ends(c.ends.get());
}

int64_t launcher::pass_position(const lane& l) const noexcept
{
  const auto& c = *l.current;
  const auto in_pass = [](int64_t played, int64_t lead_in, int64_t period) {
    return played < lead_in ? played : lead_in + (played - lead_in) % period;
  };
  if(l.counted)
    return in_pass(l.position, l.lead_in, l.period);
  if(const auto own = loop_of(c))
  {
    const double factor
        = m_tick ? std::abs(c.player->content()->local_time_factor(*m_tick)) : 1.;
    const auto played = std::max<int64_t>(0, c.player->played_content());
    return factor > 0. ? int64_t(
                             double(in_pass(played, own->lead_in(), own->loop.length()))
                             / factor)
                       : 0;
  }
  if(loops_by_itself(c))
  {
    const auto& content = *c.player->content();
    const double factor = m_tick ? std::abs(content.local_time_factor(*m_tick)) : 1.;
    return factor > 0. ? int64_t(double(content.get_date().impl) / factor) : 0;
  }
  const auto length = length_of(c.settings);
  return length > 0 && length != never && is_looped(c) ? l.position % length : l.position;
}

int64_t launcher::pass_left(const lane& l) const noexcept
{
  const auto& c = *l.current;
  if(l.counted)
  {
    int64_t pass = never;
    if((l.next.kind != lane_status::nothing && l.next.at_end) || l.release.at_end)
      pass = l.passes + 1;
    else if(c.launch.follow != follow_kind::none)
    {
      const int64_t each = std::max(c.launch.follow_loops, 1);
      pass = (l.passes / each + 1) * each;
    }
    return pass == never
               ? never
               : std::max<int64_t>(0, l.lead_in + pass * l.period - l.position);
  }
  if(const auto own = loop_of(c))
  {
    const double factor = c.player->content()->local_time_factor(*m_tick);
    const int64_t left = own->first + l.passes * own->loop.length()
                         - c.player->played_content();
    return factor > 0. ? int64_t(std::ceil(double(std::max<int64_t>(left, 0)) / factor))
                       : never;
  }
  if(loops_by_itself(c))
  {
    const auto& content = *c.player->content();
    const double factor = content.local_time_factor(*m_tick);
    const int64_t left = content_length(c) - content.get_date().impl;
    return factor > 0. ? int64_t(std::ceil(double(std::max<int64_t>(left, 0)) / factor))
                       : never;
  }
  auto length = length_of(c.settings);
  if(length == never || (ends_on_trigger(c) && !is_looped(c)))
    return never;
  if(is_looped(c))
    length = std::max(length, m_one);
  // The content stays there: its passes only count the time.
  if(c.settings.end == clip_end_mode::hold)
  {
    if(length < m_one)
      return l.passes > 0 ? never : 0;
    return std::max<int64_t>(0, length * (int64_t{l.passes} + 1) - l.position);
  }
  return std::max<int64_t>(0, length - l.position);
}

void launcher::play(lane& l, int64_t to) noexcept
{
  if(to <= l.cursor)
    return;
  if(l.current)
  {
    const int64_t next = l.position + (to - l.cursor);
    l.current->player->play(
        *m_tick, time_value{l.cursor}, time_value{l.position}, time_value{next});
    l.position = next;
    l.played += to - l.cursor;
    // The pass which ends here has yet to be seen by pass_ends()
    if(l.counted)
      l.passes = int32_t(std::clamp<int64_t>(
          (next - 1 - l.lead_in) / l.period, 0, std::numeric_limits<int32_t>::max()));
  }
  l.cursor = to;
}

bool launcher::has_room(const lane& l) const noexcept
{
  if(l.ended < max_passes)
    return true;
  if(!loop_of(*l.current) && length_of(l.current->settings) < m_one)
    return false;
  const auto& node = *l.current->player->content()->node;
  return node.requested_tokens.capacity() > graph_node::split_requests
         && clip::has_room(node);
}

void launcher::play(launcher_content::tail& t, int64_t to) noexcept
{
  const int64_t until = std::min(to, t.cursor + (t.end - t.position));
  if(until > t.cursor)
  {
    const int64_t next = t.position + (until - t.cursor);
    t.clip->player->play(
        *m_tick, time_value{t.cursor}, time_value{t.position}, time_value{next});
    t.position = next;
  }
  t.cursor = until;
}

bool launcher::begin(
    lane& l, placed_clip& c, int64_t into, int64_t late, bool by_scene) noexcept
{
  if(!starts_on_trigger(c))
    return try_enter(l, c, into, late);
  wait(
      l,
      {.clip = &c,
       .kind = lane_status::start,
       .on_trigger = true,
       .by_scene = by_scene},
      into);
  return true;
}

void launcher::take_syncs(lane& l) noexcept
{
  l.ends = never;
  if(l.current && ends_on_trigger(*l.current)
     && l.played >= l.current->settings.min_length.impl)
    if(const auto into = clip_ends::fires_in(*l.current->ends->end_sync, *m_tick))
      l.ends = into->impl;
  if(!l.next.on_trigger)
    return;
  if(!starts_on_trigger(*l.next.clip))
    l.fires = 0;
  else if(const auto into = clip_ends::fires_in(*l.next.clip->ends->start_sync, *m_tick))
    l.fires = into->impl;
}

void launcher::end_on_syncs(lane& l) noexcept
{
  if(l.current && l.played > 0 && ends_on_trigger(*l.current)
     && l.played >= l.current->settings.min_length.impl
     && clip_ends::fires_after(*l.current->ends->end_sync))
    pass_ends(l, m_length, true);
}

void launcher::start_on_syncs(lane& l) noexcept
{
  if(l.next.on_trigger && starts_on_trigger(*l.next.clip)
     && clip_ends::fires_after(*l.next.clip->ends->start_sync))
    start_waiting(l, m_length);
}

void launcher::start_waiting(lane& l, int64_t into) noexcept
{
  auto& c = *l.next.clip;
  if(!l.next.on_trigger)
  {
    begin(l, c, into);
    return;
  }
  const bool by_scene = std::exchange(l.next, {}).by_scene;
  if(c.ends)
    clip_ends::fired(*c.ends->start_sync, false);
  if(!try_enter(l, c, into) && by_scene)
    end(l, into);
}

int64_t launcher::end_left(const lane& l) const noexcept
{
  if(!ends_on_trigger(*l.current))
    return never;
  const auto max = l.current->settings.max_length;
  const auto left
      = max.infinite() ? never : std::max<int64_t>(0, max.impl - l.played);
  return l.ends == never ? left : std::min(left, std::max<int64_t>(0, l.ends - l.cursor));
}

bool launcher::try_enter(
    lane& l, placed_clip& c, int64_t into, int64_t late) noexcept
{
  const bool res = starts(c);
  if(res)
    enter(l, c, into, late);
  else
    drop_next(l, into);
  return res;
}

void launcher::enter(lane& l, placed_clip& c, int64_t into, int64_t late) noexcept
{
  l.release = {};
  wait(l, {}, into);

  int64_t from = late;
  if(c.launch.legato && l.current && l.current != &c)
  {
    from = pass_position(l);
    if(const auto length = length_of(c.settings);
       length > 0 && length != never && !loop_of(c))
      from %= length;
  }
  enter_at(l, c, into, from);
}

void launcher::enter_at(lane& l, placed_clip& c, int64_t into, int64_t from) noexcept
{
  const bool again = l.current == &c;
  bool moves = again;
  if(again)
  {
    log(performance_event::stop, l, into, 0);
    clip::release_notes(*c.player->content());
  }
  else
  {
    end(l, into);
    for(auto it = l.tails.begin(); it != l.tails.end(); ++it)
    {
      if(it->clip == &c)
      {
        play(*it, into);
        clip::release_notes(*c.player->content());
        l.tails.erase(it);
        moves = true;
        break;
      }
    }
  }

  l.current = &c;
  l.over = nullptr;
  l.passes = 0;
  l.position = from;
  l.played = from;
  l.since = m_time + into - from;
  l.launch = l.since;
  l.taken = false;
  l.ends = never;
  if(again && c.ends)
    clip_ends::give_up(*c.ends->end_sync);
  apply_settings(l);
  if(from > 0 || moves)
    mark_start_discontinuous{}(*c.player->content());
  c.player->enter(
      time_value{from}, moves ? clip::entry::loop : clip::entry::start, unmuted(), *m_tick,
      time_value{into});
  log(performance_event::start, l, into, from);
}

void launcher::end(lane& l, int64_t into) noexcept
{
  l.over = nullptr;
  l.release = {};
  wait(l, {}, into);
  if(!l.current)
    return;
  auto& c = *l.current;
  auto& player = *c.player;
  if(c.ends)
    clip_ends::give_up(*c.ends->end_sync);
  if(player.at_end())
  {
    log(performance_event::stop, l, into, 0);
    player.leave();
    l.current = nullptr;
    return;
  }
  if(unmuted())
    player.send_end(*m_tick, into);

  auto s = player.settings();
  const bool fades = clip::fading_out(s, time_value{l.position});
  const int64_t fade = fades ? s.length.impl - l.position
                             : std::max<int64_t>(c.settings.fade_out.impl, 0);
  log(performance_event::stop, l, into, fade);
  if(fade > 0)
  {
    make_tail_room(l);
    // Not up to its end, where the end state would be sent again
    s.length = time_value{l.position + fade + 1};
    if(!fades)
    {
      s.fade_out = time_value{fade};
      s.fade_out_left = time_value{};
    }
    player.set_settings(s);
    l.tails.push_back({&c, l.position, l.position + fade, into});
  }
  else
  {
    mark_end_discontinuous{}(*player.content());
    player.leave();
  }
  l.current = nullptr;
}

void launcher::make_tail_room(lane& l) noexcept
{
  using tail = launcher_content::tail;
  constexpr int64_t short_fade = 5 * flicks_per_millisecond<int64_t>;
  constexpr std::size_t long_tails = 4;
  const auto left = [](const tail& t) {
    const auto& s = t.clip->player->settings();
    return std::clamp(
        double((s.length + s.fade_out_left).impl - t.position)
            / double(std::max<int64_t>((s.fade_out + s.fade_out_left).impl, 1)),
        0., 1.);
  };
  const auto level = [&](const tail& t) {
    const auto& player = *t.clip->player;
    const auto& content = static_cast<const nodes::interval&>(*player.content()->node);
    return left(t) * std::abs(player.settings().gain * content.audio_out.gain);
  };
  const auto quieter
      = [&](const tail& a, const tail& b) { return level(a) < level(b); };

  const auto is_long = [](const tail& t) { return t.end - t.position > short_fade; };
  if(std::size_t(ossia::count_if(l.tails, is_long)) >= long_tails)
  {
    tail* quietest{};
    for(auto& t : l.tails)
      if(is_long(t) && (!quietest || quieter(t, *quietest)))
        quietest = &t;
    auto& player = *quietest->clip->player;
    auto s = player.settings();
    s.gain *= left(*quietest);
    s.length = time_value{quietest->position + short_fade + 1};
    s.fade_out = time_value{short_fade};
    s.fade_out_left = time_value{};
    player.set_settings(s);
    quietest->end = quietest->position + short_fade;
  }

  if(l.tails.size() == l.tails.capacity())
  {
    const auto it = std::min_element(l.tails.begin(), l.tails.end(), quieter);
    it->clip->player->leave();
    l.tails.erase(it);
  }
}

void launcher::leave(lane& l) noexcept
{
  l.release = {};
  if(!l.current)
    return;
  log(performance_event::stop, l, 0, 0);
  if(l.current->ends)
    clip_ends::give_up(*l.current->ends->end_sync);
  if(l.current->player)
    l.current->player->leave();
  l.current = nullptr;
}

void launcher::remove(lane& l) noexcept
{
  const int32_t id = l.current->id;
  l.restart
      = {nullptr, l.told.playing == id ? l.told.position : pass_position(l), m_time, id};
  leave(l);
}

void launcher::restart(lane& l) noexcept
{
  const auto r = l.restart;
  if(!r.by)
    return;
  l.restart = {};
  if(!r.by->player || l.current)
    return;
  int64_t from = 0;
  if(r.by->launch.legato)
  {
    from = r.position + (m_time - r.time);
    if(const auto length = length_of(r.by->settings);
       length > 0 && length != never && !loop_of(*r.by))
      from %= length;
  }
  // Until what was asked meanwhile
  if(r.by->ends && !r.by->ends->enters())
    return;
  const auto waits = std::exchange(l.next, {});
  const auto release = l.release;
  enter(l, *r.by, 0, from);
  l.next = waits;
  l.release = release;
}

void launcher::replace_next(lane& l) noexcept
{
  if(auto& next = l.next.clip; next && next->due)
  {
    if(l.next.on_trigger && next->ends)
      clip_ends::give_up(*next->ends->start_sync);
    if(next->by && next->by->player)
      next = next->by;
    else
      l.next = {};
  }
}

int64_t launcher::in_pass(const placed_clip& c, int64_t elapsed) const noexcept
{
  if(const auto own = loop_of(c))
  {
    const double factor = std::abs(c.player->content()->local_time_factor(*m_tick));
    if(!(factor > 0.))
      return 0;
    const auto lead_in = int64_t(double(own->lead_in()) / factor);
    const auto period
        = std::max<int64_t>(1, std::llround(double(own->loop.length()) / factor));
    return elapsed < lead_in ? elapsed : lead_in + (elapsed - lead_in) % period;
  }
  return elapsed % length_of(c.settings);
}

void launcher::take_over(lane& l, int64_t into) noexcept
{
  l.takes = never;
  const auto old = l.current ? l.current : l.over;
  if(!old || !old->due)
    return;

  const auto waits = std::exchange(l.next, {});
  const auto release = l.release;
  const auto fires = l.fires, release_fires = l.release_fires;
  const auto c = old->by;
  if(!c || !c->player || (c->ends && !c->ends->enters()))
  {
    end(l, into);
  }
  else
  {
    const int32_t passes = l.passes;
    const int64_t launch = l.launch;
    const auto length = length_of(c->settings);
    const bool loops = is_looped(*c);
    const auto now = m_time + into;
    int64_t from = l.current ? pass_position(l) : now - launch;
    const auto place
        = old->place && old->place->launch == launch ? old->place : std::nullopt;
    if(place)
      from = now - place->since;
    from = std::max<int64_t>(0, from);
    if(!loops)
      from = std::min(from, length);
    else if(length != never || loop_of(*c))
      from = in_pass(*c, from);

    if(l.current || loops || from < length)
    {
      enter_at(l, *c, into, from);
      if(loops && passes > 0)
      {
        if(l.counted)
          l.position += passes * l.period;
        if(l.counted || !loop_of(*c))
        {
          l.passes = passes;
          apply_settings(l);
        }
      }
    }
    else
    {
      l.over = c;
    }
    l.since = place ? place->since : now - from;
    l.launch = launch;
    l.taken = true;
    l.release = release;
    l.release_fires = release_fires;
  }
  l.next = waits;
  l.fires = fires;
}

void launcher::release_notes()
{
  for(auto& l : m_content->m_lanes)
  {
    if(l.current && l.current->player)
      clip::release_notes(*l.current->player->content());
    for(auto& t : l.tails)
      clip::release_notes(*t.clip->player->content());
  }
}

void launcher::leave_all() noexcept
{
  for(auto& l : m_content->m_lanes)
  {
    leave(l);
    l.over = nullptr;
    wait(l, {}, 0);
    l.restart = {};
    l.asked = {};
    for(auto& t : l.tails)
      if(t.clip->player)
        t.clip->player->leave();
    l.tails.clear();
  }
}

uint64_t launcher::random() noexcept
{
  m_random ^= m_random << 13;
  m_random ^= m_random >> 7;
  m_random ^= m_random << 17;
  return m_random;
}

bool launcher::follows(const lane& l) noexcept
{
  const auto& launch = l.current->launch;
  return launch.follow != follow_kind::none
         && (launch.follow_chance >= 1.
             || double(random() >> 11) * 0x1.0p-53 < launch.follow_chance);
}

auto launcher::following(const lane& l) noexcept -> placed_clip*
{
  const auto& launch = l.current->launch;
  const int64_t n = l.end - l.begin;
  const auto at = l.current->by ? l.current->by : l.current;
  if(at < l.begin || at >= l.end)
    return nullptr;
  const int64_t i = at - l.begin;

  switch(launch.follow)
  {
    case follow_kind::next:
      return l.begin + (i + 1) % n;
    case follow_kind::previous:
      return l.begin + (i + n - 1) % n;
    case follow_kind::first:
      return l.begin;
    case follow_kind::last:
      return l.end - 1;
    case follow_kind::random:
      return n > 1 ? l.begin + (i + 1 + int64_t(random() % uint64_t(n - 1))) % n
                   : l.current;
    case follow_kind::clip:
      return m_content->find(launch.follow_clip);
    default:
      return nullptr;
  }
}

auto launcher::scene_clip(const lane& l, int32_t scene) const noexcept
    -> std::optional<placed_clip*>
{
  if(l.ignores_scenes)
    return {};
  const auto c = std::find_if(
      l.begin, l.end, [=](const placed_clip& c) { return c.scene == scene; });
  if(c != l.end && c->player)
    return c;
  if(ossia::contains(l.kept, scene))
    return {};
  return nullptr;
}

bool launcher::awaits(const lane& l, int64_t into) const noexcept
{
  if(l.next.kind != lane_status::nothing)
    return true;
  return m_scenes && ossia::any_of(m_scenes->waits(), [&](const auto& w) {
    return w.order >= l.asked && into_of(w.from) <= into
           && (w.until == w.still || into < into_of(w.until)) && scene_clip(l, w.scene);
  });
}

void launcher::pass_ends(lane& l, int64_t into, bool triggered) noexcept
{
  auto& c = *l.current;
  auto& player = *c.player;
  const bool loop = is_looped(c);
  const bool holds = c.settings.end == clip_end_mode::hold;
  const bool ends = triggered || (!loop && !holds);
  l.passes++;
  // Nothing was played of what has no length: its states are still sent.
  if(ends && !triggered && length_of(c.settings) == 0)
    player.play(*m_tick, time_value{into}, time_value{}, time_value{});

  const auto finish = [&] {
    // The end of the window sent the end state and faded out already, unless it
    // was moved before what was played.
    if(!player.at_end())
    {
      const auto waits = std::exchange(l.next, {});
      const auto fires = l.fires;
      end(l, into);
      if(waits.kind == lane_status::start)
      {
        l.next = waits;
        l.fires = fires;
      }
      return;
    }
    log(performance_event::stop, l, into, 0);
    player.leave();
    l.current = nullptr;
    l.release = {};
    if(l.next.kind == lane_status::stop)
      wait(l, {}, into);
  };

  if(triggered)
    clip_ends::fired(
        *c.ends->end_sync, l.played >= c.settings.max_length.impl);

  if(l.next.kind == lane_status::start && l.next.at_end)
  {
    if(starts_on_trigger(*l.next.clip))
      begin(l, *l.next.clip, into);
    else if(!starts(*l.next.clip))
      drop_next(l, into);
  }
  if(l.next.kind == lane_status::start && l.next.at_end)
  {
    auto& next = *l.next.clip;
    if(&next != &c)
      finish();
    return enter(l, next, into);
  }

  if((l.next.kind == lane_status::stop && l.next.at_end) || l.release.at_end)
    return finish();

  const bool follows = (ends
                        || (!ends_on_trigger(c)
                            && l.passes % std::max(c.launch.follow_loops, 1) == 0))
                       && this->follows(l) && (!c.ends || c.ends->ends());
  if(follows && c.launch.follow == follow_kind::stop)
  {
    return finish();
  }
  else if(auto next = follows ? following(l) : nullptr; next == &c)
  {
    if(starts_on_trigger(c))
    {
      finish();
      if(l.next.kind == lane_status::nothing)
        begin(l, c, into);
      return;
    }
    if(!starts(c))
      return finish();
    // Until what was asked meanwhile
    const auto waits = std::exchange(l.next, {});
    const auto fires = l.fires;
    const auto release = l.release;
    enter(l, c, into);
    l.next = waits;
    l.fires = fires;
    l.release = release;
    return;
  }
  else if(next && next->player)
  {
    auto& other = m_content->m_lanes[next->lane];
    if(!awaits(l, into) && !awaits(other, into))
    {
      finish();
      play(other, into);
      begin(other, *next, into);
      return;
    }
  }

  if(ends)
  {
    finish();
    if(l.taken && !l.current)
      l.over = &c;
    return;
  }
  if(c.ends)
    c.ends->rearm();
  if(holds || l.counted || loop_of(c))
    return;
  if(loops_by_itself(c))
  {
    if(player.content()->running())
      player.content()->loop_to(time_value{});
  }
  else
  {
    clip::release_notes(*player.content());
    l.position = 0;
    apply_settings(l);
    const seek_scope scope{seek_scope::silent};
    player.enter(
        time_value{}, clip::entry::loop, false, *m_tick, time_value{into});
  }
}

void launcher::tell_scene(const lane& l, lane_status& s) const noexcept
{
  if(!m_scenes || !m_tick)
    return;
  const auto& waits = m_scenes->waiting();
  const double musical = m_tick->musical_end_position - m_tick->musical_start_position;
  if(!waits || waits->order < l.asked || waits->left < 0. || !(musical > 0.))
    return;
  const auto left = int64_t(waits->left * double(m_length) / musical);
  if(s.waits != lane_status::nothing && s.wait >= 0 && s.wait + m_one < left)
    return;

  const auto comes = scene_clip(l, waits->scene);
  if(!comes)
    return;
  const auto c = *comes;
  s.waits = lane_status::nothing;
  s.waiting = -1;
  s.wait = -1;
  if(c ? l.current == c && c->launch.legato : !l.current)
    return;
  s.waits = c ? lane_status::start : lane_status::stop;
  s.waiting = c ? c->id : -1;
  s.wait = left;
}

void launcher::tell(lane& l) noexcept
{
  if(!l.feedback)
    return;
  lane_status s;
  if(l.current)
  {
    s.playing = l.current->id;
    s.position = pass_position(l);
    const auto length = length_of(l.current->settings);
    if(l.counted)
      s.length = l.lead_in + l.period;
    else if(const auto own = loop_of(*l.current))
    {
      const auto& content = *l.current->player->content();
      const double factor = m_tick ? std::abs(content.local_time_factor(*m_tick)) : 1.;
      s.length = factor > 0. ? int64_t(double(own->first) / factor) : own->first;
    }
    else
      s.length = length == never ? content_length(*l.current) : length;
    s.passes = l.passes;
  }
  if(l.over)
    s.over = l.over->id;
  if(l.current || l.over)
  {
    s.since = l.since;
    s.launch = l.launch;
    s.elapsed = std::max<int64_t>(0, m_time + m_length - l.launch);
  }
  if(l.next.kind != lane_status::nothing)
  {
    s.waits = l.next.kind;
    s.waiting = l.next.clip ? l.next.clip->id : -1;
    if(l.next.at_end)
    {
      const auto left = l.current && m_tick ? pass_left(l) : never;
      s.wait = left == never ? -1 : left;
    }
    else if(!l.next.on_trigger && m_tick && m_length > 0)
    {
      const double musical
          = m_tick->musical_end_position - m_tick->musical_start_position;
      const auto [since, unit] = grid_at(l.next.rate, m_tick->musical_end_position);
      if(musical > 0. && unit > 0.)
        s.wait = int64_t((unit - since) * double(m_length) / musical);
    }
  }
  tell_scene(l, s);
  if(s == l.told)
    return;
  l.told = s;
  l.feedback->produce(s);
}

void launcher::state(const token_request& tok)
{
  node->request(tok);
  for(auto& l : m_content->m_lanes)
    if(l.node)
      l.node->request(tok);
  m_inputs->request(tok);
  if(clip_inputs)
    clip_inputs->request(tok);
  if(clip_outputs)
    clip_outputs->request(tok);

  m_tick = &tok;
  m_length = (tok.date - tok.prev_date).impl;
  m_one = std::max<int64_t>(1, clip::one_sample(tok));
  m_buffer = m_state ? m_state->samples_since_start : 0;
  read_addresses();

  auto& lanes = m_content->m_lanes;
  if(m_length <= 0)
  {
    // Paused, or rewinding: what plays stays where it is, and what is asked waits.
    // Nothing is played while rewinding: the notes would never end.
    if(m_length < 0 && !std::exchange(m_backwards, true))
      release_notes();
    if(m_length == 0)
      for(auto& l : lanes)
        if(l.current)
          l.current->player->play(
              tok, time_value{}, time_value{l.position}, time_value{l.position});
    m_tick = nullptr;
    return;
  }

  m_backwards = false;
  if(m_log && !m_log_begun)
    begin_log(tok.prev_date);
  take_events(tok);
  for(auto& l : lanes)
  {
    l.cursor = 0;
    l.ended = 0;
    restart(l);
    replace_next(l);
    // Not on the first sample: what plays has some to fade out, as for a launch
    const auto old = l.current ? l.current : l.over;
    l.takes = !old || !old->due ? never
              : tok.length_sample > 1
                  ? into_of(int32_t(tok.start_sample + tok.length_sample / 2))
                  : 0;
    if(l.next.kind == lane_status::nothing)
      l.fires = never;
    else if(l.next.on_trigger)
      l.fires = never;
    else if(l.next.at_end) // Of a clip that may have been removed meanwhile
      l.fires = l.current ? never : 0;
    else
      l.fires = next_point(l.next.rate, 0);
    l.release_fires = l.release.kind == lane_status::nothing || l.release.at_end
                          ? never
                          : next_point(l.release.rate, 0);
    take_syncs(l);
    for(auto& t : l.tails)
      t.cursor = 0;
  }

  // In the order of the dates; at the same one, what is asked, then what waited,
  // then the ends.
  const int64_t max_steps
      = 4096 + std::max<int64_t>(tok.length_sample, 0) * int64_t(lanes.size());
  int64_t reached = 0;
  for(int64_t step = 0; step < max_steps; step++)
  {
    int64_t at = m_events.empty() ? never : m_events.front().into;
    lane* next{};
    bool ends = false;
    bool triggered = false;
    bool released = false;
    bool takes = false;
    for(auto& l : lanes)
    {
      if(l.takes < at)
      {
        at = l.takes;
        next = &l;
        ends = triggered = released = false;
        takes = true;
      }
      if(l.release.kind != lane_status::nothing && l.release_fires < at)
      {
        at = l.release_fires;
        next = &l;
        ends = triggered = takes = false;
        released = true;
      }
      if(l.fires < at)
      {
        at = l.fires;
        next = &l;
        ends = triggered = released = takes = false;
      }
      if(l.current)
        if(const auto left = end_left(l); left != never && l.cursor + left < at)
        {
          at = l.cursor + left;
          next = &l;
          ends = triggered = true;
          released = takes = false;
        }
      if(!l.current || !has_room(l))
        continue;
      const auto left = pass_left(l);
      if(left != never && l.cursor + left < at)
      {
        at = l.cursor + left;
        next = &l;
        ends = true;
        triggered = released = takes = false;
      }
    }
    if(at >= m_length)
    {
      if(!m_late || !m_requests.empty())
        break;
      stop_late(reached);
      continue;
    }
    reached = at;

    if(!next)
    {
      handle(m_events.front());
      m_events.erase(m_events.begin());
    }
    else if(takes)
    {
      play(*next, at);
      take_over(*next, at);
    }
    else if(released)
    {
      play(*next, at);
      end_released(*next, at);
    }
    else if(ends)
    {
      play(*next, at);
      next->ended++;
      pass_ends(*next, at, triggered);
    }
    else
    {
      play(*next, at);
      next->fires = never;
      if(next->next.kind == lane_status::stop)
        end(*next, at);
      else
        start_waiting(*next, at);
    }
  }

  for(auto& l : lanes)
  {
    if(l.current && has_room(l))
      play(l, m_length);
    end_on_syncs(l);
  }
  for(auto& l : lanes)
  {
    start_on_syncs(l);
    for(auto it = l.tails.begin(); it != l.tails.end();)
    {
      play(*it, m_length);
      if(it->position >= it->end)
      {
        it->clip->player->leave();
        it = l.tails.erase(it);
      }
      else
        ++it;
    }
    tell(l);
  }

  m_time += m_length;
  if(m_log)
    m_log->now.store(m_time - m_log_start, std::memory_order_release);
  m_tick = nullptr;
}

void launcher::start()
{
  m_new_run = true;
  m_starting = true;
  for(const auto c : m_content->m_triggered)
    c->trigger->skip();
}

void launcher::stop()
{
  leave_all();
  m_requests.clear();
  m_new_run = true;
  for(auto& l : m_content->m_lanes)
  {
    l.late = {};
    tell(l);
  }
  if(std::exchange(m_late, false))
    for(auto& c : m_content->m_clips)
      c.late = {};
}

void launcher::pause()
{
  for(auto& l : m_content->m_lanes)
    if(l.current)
      l.current->player->pause();
}

void launcher::resume()
{
  for(auto& l : m_content->m_lanes)
    if(l.current)
      l.current->player->resume();
}

void launcher::loop_to(time_value) { }

void launcher::offset_impl(time_value)
{
  leave_all();
  m_new_run = true;
}

void launcher::transport_impl(time_value)
{
  leave_all();
  m_new_run = true;
}

void launcher::mute_impl(bool b)
{
  for(auto* clips : {&m_content->m_clips, &m_content->m_replaced})
    for(auto& c : *clips)
      if(c.player)
        c.player->mute_from_parent(b);
}

void launcher::bypass_impl(bool b)
{
  for(auto* clips : {&m_content->m_clips, &m_content->m_replaced})
    for(auto& c : *clips)
      if(c.player)
        c.player->bypass_from_parent(b);
}
}
