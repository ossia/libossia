#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/step_gate.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/editor/scenario/launch_trigger.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/network/base/parameter.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace ossia
{
namespace
{
//! Set while the state of a scene is sent, for the requests it makes.
thread_local constinit uint8_t g_chain = 0;
}

direct_target::~direct_target() = default;

bool inlet_target::valid() const noexcept
{
  // The node may have changed its ports since
  return node && ossia::contains(node->root_inputs(), inlet)
         && inlet->which() == ossia::value_port::which;
}

bool inlet_target::write_inlet(
    const ossia::value& v, int32_t sample, const execution_state& st,
    bool exact) const noexcept
{
  if(!valid())
    return false;

  // An event at the very end of the buffer still belongs to it.
  const int32_t last = std::max(st.bufferSize - 1, 0);
  sample = std::clamp(sample, 0, last);
  (**inlet).write_direct(v, sample, st.samples_since_start);
  if(exact)
    (**inlet).set_exact(sample);
  return true;
}

bool inlet_target::write(
    const ossia::value& v, int32_t sample, const execution_state& st,
    bool exact) const noexcept
{
  if(!write_inlet(v, sample, st, exact))
    return false;

  // The latest in time, in whichever order the states were executed
  if(parameter)
    parameter->set_value_quiet((**inlet).get_data().back().value);
  return true;
}

const ossia::value* scene_values::find(int32_t scene) const noexcept
{
  if(auto it = values.find(scene); it != values.end())
    return &it->second;
  if(otherwise)
    return &*otherwise;
  return nullptr;
}

scene_clock::scene_clock(std::shared_ptr<const execution_state> st)
    : m_state{std::move(st)}
{
  m_deferred.reserve(max_deferred);
}

scene_clock::~scene_clock() = default;

int64_t scene_clock::buffer() const noexcept
{
  return m_state ? m_state->samples_since_start : m_buffer;
}

request_order scene_clock::order_of(int32_t sample) noexcept
{
  return {m_state ? buffer() + std::max(sample, 0) : 0, ++m_asked};
}

scene_clock::span scene_clock::span_of(const token_request& tok) noexcept
{
  if(tok.start_sample >= 0 && tok.length_sample >= 0)
    return {tok.start_sample, tok.length_sample, true};

  // One position per flick, only good to order what happens in the tick.
  constexpr int64_t max = std::numeric_limits<int32_t>::max() / 2;
  const int64_t length = std::abs((tok.date - tok.prev_date).impl);
  return {0, int32_t(std::clamp<int64_t>(length, 1, max)), false};
}

int scene_clock::find(int32_t scene) const noexcept
{
  for(std::size_t i = 0; i < m_scenes.size(); i++)
    if(m_scenes[i].id == scene)
      return int(i);
  return -1;
}

void scene_clock::swap_scenes(std::vector<entry>& scenes) noexcept
{
  using std::swap;
  swap(m_scenes, scenes);

  if(m_pending && find(m_pending->scene) < 0)
  {
    m_pending.reset();
    publish();
  }
}

void scene_clock::swap_markers(std::vector<scene_marker>& markers) noexcept
{
  using std::swap;
  swap(m_markers, markers);
}

template <typename F>
void scene_clock::for_each_marker(const token_request& tok, F f) const noexcept
{
  const auto at = [this](time_value date) {
    return std::ranges::lower_bound(m_markers, date, {}, &scene_marker::date);
  };
  if(tok.date >= tok.prev_date)
  {
    const auto end = at(tok.date);
    for(auto it = at(tok.prev_date); it != end; ++it)
      f(it->request.scene, it->date);
    return;
  }

  const auto begin = at(tok.date);
  for(auto it = at(tok.prev_date); it != begin && it - 1 != m_markers.begin(); --it)
    f((it - 2)->request.scene, (it - 1)->date);
}

void scene_clock::apply_marker(
    int32_t scene, int32_t at, const token_request& tok, span sp) noexcept
{
  if(find(scene) < 0)
    return;
  apply_requests(at, tok, sp);
  if(m_held)
    return;
  // What waited for this date plays until the next marker. Its sample may have
  // been rounded the other way.
  if(const auto fired = fire_pending(at + 2, tok, sp); fired && *fired >= at - 1)
    return;
  const request_order order{
      .date = m_state ? m_buffer + (sp.carried ? at : 0) : 0};
  m_applied = std::max(m_applied, order);
  end_wait(at);
  change(scene, at, scene_source::marker, order, 0, tok, sp);
}

void scene_clock::back(
    const queued_request& q, const token_request& tok, span sp) noexcept
{
  const int32_t at = q.request.sample;
  m_held = false;
  end_wait(at);

  // Up to the ones that round to this sample
  const time_value date
      = tok.prev_date
        + time_value{int64_t(std::floor(
            double((tok.date - tok.prev_date).impl)
            * ((double(at - sp.start) + 0.5) / double(sp.length))))};
  auto it = std::ranges::upper_bound(m_markers, date, {}, &scene_marker::date);
  if(it == m_markers.begin())
    return;
  const int32_t scene = (--it)->request.scene;
  if(find(scene) < 0)
    return;
  if(scene == m_current)
    m_current_source = scene_source::marker;
  else
    change(scene, at, scene_source::marker, q.order, q.chain, tok, sp);
}

void scene_clock::apply_markers(const token_request& tok, span sp) noexcept
{
  if(const auto scene = std::exchange(m_at_end, -1); scene >= 0)
    apply_marker(scene, sp.start, tok, sp);

  const double span = double((tok.date - tok.prev_date).impl);
  for_each_marker(tok, [&](int32_t scene, time_value date) {
    const auto at
        = sp.start
          + int32_t(std::llround(sp.length * (double((date - tok.prev_date).impl) / span)));
    if(at < sp.start + sp.length)
      apply_marker(scene, at, tok, sp);
    else
      m_at_end = scene;
  });
}

void scene_clock::apply_first(const token_request& tok, span sp) noexcept
{
  const bool opening = std::exchange(m_opening, false);
  const bool skipped = std::exchange(m_skip_first, false);
  if(!opening || skipped || find(m_first) < 0 || m_current >= 0 || m_at_end >= 0
     || !m_requests.empty())
    return;
  const auto marker
      = std::ranges::lower_bound(m_markers, tok.prev_date, {}, &scene_marker::date);
  if(!m_held && marker != m_markers.end() && marker->date == tok.prev_date)
    return;
  const request_order order{
      .date = m_state ? m_buffer + (sp.carried ? sp.start : 0) : 0};
  m_applied = std::max(m_applied, order);
  change(m_first, sp.start, scene_source::none, order, 0, tok, sp);
}

void scene_clock::apply_requests(
    int32_t until, const token_request& tok, span sp) noexcept
{
  auto it = m_requests.begin();
  for(; it != m_requests.end()
        && (it->request.sample < until || (it->sought && it->request.sample == until));
      ++it)
  {
    fire_pending(it->request.sample, tok, sp);
    apply(*it, tok, sp);
  }
  m_requests.erase(m_requests.begin(), it);
}

bool scene_clock::request(const scene_request& r) noexcept
{
  if(m_in_own_state || g_chain > max_chain)
  {
    m_refused++;
    publish();
    return false;
  }
  if(r.kind == scene_request::cancel && r.sample < 0)
    ossia::remove_erase_if(m_requests, [](const queued_request& q) {
      return !q.request.from_node && q.request.sample < 0;
    });
  if(m_requests.size() == m_requests.capacity())
  {
    m_requests.erase(m_requests.begin());
    m_refused++;
    publish();
  }

  queued_request q{r, buffer(), order_of(r.sample), std::max(r.sample, 0), g_chain};
  // This part of the buffer has been played already.
  if(!r.from_node && q.buffer == m_buffer && q.request.sample < m_ticked_until)
  {
    q.request.sample = -1;
    // Asked after all that was asked in it
    if(m_state && m_ticked_until != std::numeric_limits<int32_t>::max())
      q.order.date = q.buffer + m_ticked_until;
  }
  m_requests.push_back(q);
  return true;
}

void scene_clock::begin_tick(const token_request& tok) noexcept
{
  if(m_state)
  {
    if(m_state->samples_since_start != m_buffer)
    {
      m_previous_buffer = m_buffer;
      m_buffer = m_state->samples_since_start;
    }
  }
  else
  {
    m_previous_buffer = m_buffer++;
  }

  const span sp = span_of(tok);
  m_ticked_until = sp.start;
  m_settled = false;
  m_changes.clear();
  m_base = m_current;
  m_base_seq = m_seq;
  m_base_order = m_current_order;
}

std::pair<double, double>
scene_clock::grid_at(const token_request& tok, double rate, double position) noexcept
{
  if(!(rate > 0.) || tok.signature.upper <= 0 || tok.signature.lower <= 0)
    return {0., 0.};
  double unit, origin;
  if(rate <= 1.)
  {
    unit = 4. * tok.signature.upper / tok.signature.lower / rate;
    origin = tok.musical_start_last_signature;
  }
  else
  {
    unit = 4. / rate;
    origin = position >= tok.musical_end_last_bar ? tok.musical_end_last_bar
                                                  : tok.musical_start_last_bar;
  }
  const double since = position - origin;
  if(!(unit > 0.) || since < 0.)
    return {0., 0.};
  return {std::fmod(since, unit), unit};
}

static bool
tolerated(const token_request& tok, double quarters, double tolerance) noexcept
{
  return tolerance > 0. && quarters * 60. / tok.tempo <= tolerance;
}

std::optional<double> scene_clock::late(
    const token_request& tok, double rate, double tolerance, double position) noexcept
{
  const auto [since, unit] = grid_at(tok, rate, position);
  return unit > 0. && tolerated(tok, since, tolerance) ? std::optional{since}
                                                       : std::nullopt;
}

std::optional<double> scene_clock::late(
    int32_t at, double rate, double tolerance, int64_t age, const token_request& tok,
    span sp) noexcept
{
  if((tolerance <= 0. && age <= 0) || !(tok.tempo > 0.) || tok.backward())
    return std::nullopt;

  const double per_sample
      = (tok.musical_end_position - tok.musical_start_position) / double(sp.length);
  const auto [since, unit] = grid_at(
      tok, rate, tok.musical_start_position + per_sample * double(at - sp.start));
  if(unit <= 0.)
    return std::nullopt;
  double late = since;
  if(age > 0)
  {
    // The point of the grid is where it was asked, give or take a sample, or
    // since then.
    late -= per_sample * double(age);
    if(late <= per_sample)
      return 0.;
  }
  return tolerated(tok, late, tolerance) ? std::optional{late} : std::nullopt;
}

void scene_clock::change(
    int32_t scene, int32_t at, scene_source source, request_order order, uint8_t chain,
    const token_request& tok, span sp, double late) noexcept
{
  const int32_t sample = sp.carried ? at : -1;
  const time_value date
      = tok.prev_date
        + time_value{std::llround(
            double((tok.date - tok.prev_date).impl)
            * (double(at - sp.start) / double(sp.length)))};

  // Two at the same point: the first has never been.
  if(!m_changes.empty() && m_changes.back().date == date
     && m_changes.back().sample == sample)
  {
    auto& last = m_changes.back();
    last.scene = scene;
    last.source = source;
    last.chain = chain;
    last.seq = ++m_seq;
    last.order = order;
    last.late = late;
  }
  else if(m_changes.size() == m_changes.capacity())
  {
    // The last one asked stays
    auto& last = m_changes.back();
    last = {scene, last.previous, date, sample, source, chain, ++m_seq, order, late};
    m_refused++;
  }
  else
  {
    m_changes.push_back(
        {scene, m_current, date, sample, source, chain, ++m_seq, order, late});
  }
  m_current = scene;
  m_current_source = source;
  m_current_order = order;
}

void scene_clock::end_wait(int32_t at) noexcept
{
  if(!std::exchange(m_pending, std::nullopt))
    return;
  if(!m_waits.empty())
    m_waits.back().until = at;
}

std::optional<int32_t> scene_clock::fire_pending(
    int32_t until, const token_request& tok, span sp) noexcept
{
  if(!m_pending || tok.backward())
    return std::nullopt;

  // A request made on a grid point is for that point, even if it was rounded
  // to the sample after it.
  std::optional<int32_t> at;
  tok.for_each_quantification_date(
      m_pending->rate, [&](const quantification_point& p) {
    if(at)
      return;
    const double musical = tok.musical_end_position - tok.musical_start_position;
    const int64_t in_tick
        = musical > 0. ? musical_to_frame(
              p.position, tok.musical_start_position, tok.musical_end_position,
              sp.length)
                       : 0;
    const auto s
        = sp.start + int32_t(std::clamp<int64_t>(in_tick, 0, sp.length - 1));
    if(s >= m_pending_from - 1)
      at = std::max(s, m_pending_from);
  });

  if(at && *at < until)
  {
    const auto p = *m_pending;
    end_wait(*at);
    if(p.moves)
      return std::nullopt;
    change(p.scene, *at, p.source, p.order, 0, tok, sp);
    return at;
  }
  return std::nullopt;
}

void scene_clock::apply(
    const queued_request& q, const token_request& tok, span sp) noexcept
{
  // What a node asked comes a buffer later: something else was asked since. The
  // others come in order, but for those asked before the interval plays, which win
  // over the marker it starts on.
  if(q.request.from_node && q.order < m_applied)
    return;
  m_applied = std::max(m_applied, q.order);
  const scene_request& r = q.request;
  const int32_t at = r.sample;
  int index = -1;
  switch(r.kind)
  {
    case scene_request::cancel:
      end_wait(at);
      return;

    case scene_request::back:
      back(q, tok, sp);
      return;

    case scene_request::launch:
    case scene_request::move:
      index = find(r.scene);
      if(index < 0)
      {
        m_refused++;
        return;
      }
      break;

    case scene_request::next:
    case scene_request::previous: {
      const int from = find(m_pending ? m_pending->scene : m_current);
      index = r.kind == scene_request::next ? from + 1 : from - 1;
      if(!ossia::valid_index(index, m_scenes))
        return;
      break;
    }
  }

  const auto& target = m_scenes[index];
  const int32_t scene = target.id;
  const double rate = r.rate >= 0. ? r.rate : target.rate;
  if(r.kind == scene_request::move)
  {
    end_wait(at);
    m_pending = waiting_scene{
        .order = q.order,
        .rate = rate,
        .scene = scene,
        .source = r.source,
        .moves = true};
    m_pending_from = at;
    m_waits.push_back({.order = q.order, .scene = scene, .from = at});
    return;
  }
  int64_t age = 0;
  if(r.from_node)
    age = m_buffer - q.buffer + (sp.carried && m_state ? at - q.made : 0);
  const auto by = rate <= 0.
                      ? std::optional{q.late}
                      : late(at, rate, target.late_tolerance, age, tok, sp);
  end_wait(at);
  if(by)
  {
    change(scene, at, r.source, q.order, q.chain, tok, sp, *by);
    if(q.sought)
      m_sought_seq = m_seq;
  }
  else
  {
    m_pending = waiting_scene{
        .order = q.order, .rate = rate, .scene = scene, .source = r.source};
    m_pending_from = at;
    m_waits.push_back({.order = q.order, .scene = scene, .from = at});
  }
}

nodes::state_writer* scene_clock::state_of(int32_t scene) const noexcept
{
  const int i = find(scene);
  return i >= 0 && m_scenes[i].state
             ? dynamic_cast<nodes::state_writer*>(m_scenes[i].state->node.get())
             : nullptr;
}

void scene_clock::seek(const scene_request& r, int64_t age) noexcept
{
  auto& s = m_sought;
  const int8_t in = s.spans[1].from >= age ? 1 : 0;
  // It started afresh
  if(std::exchange(s.in, in) != in)
    s.scene = -1;

  int to = -1;
  switch(r.kind)
  {
    case scene_request::launch:
      to = find(r.scene);
      break;
    case scene_request::next:
      to = find(s.scene) + 1;
      break;
    case scene_request::previous:
      to = find(s.scene) - 1;
      break;
    case scene_request::cancel:
    case scene_request::back:
    case scene_request::move:
      break;
  }
  if(!ossia::valid_index(to, m_scenes))
    return;
  s.scene = m_scenes[to].id;
  s.source = r.source;
  s.changed = true;
}

scene_clock* scene_clock::end_seek() noexcept
{
  auto& s = m_sought;
  s.listed = false;
  const bool plays = s.in == 1 && s.spans[1].to < 0;
  if(!plays)
    s.scene = -1;
  return std::exchange(s.next, nullptr);
}

void scene_clock::take_triggers() noexcept
{
  const entry* pressed{};
  for(const auto& e : m_scenes)
    if(e.trigger && e.trigger->take().pressed)
      pressed = &e;
  if(pressed)
    request(
        {.rate = pressed->rate,
         .scene = pressed->id,
         .source = scene_source::trigger});
}

void scene_clock::advance(const token_request& tok) noexcept
{
  m_settled = true;
  const span sp = span_of(tok);
  if(sp.length <= 0)
  {
    for_each_marker(tok, [&](int32_t scene, time_value) { m_at_end = scene; });
    return;
  }

  if(const auto scene = std::exchange(m_sought.scene, -1);
     scene >= 0 && m_requests.size() < m_requests.capacity())
  {
    // Before any request made since the move
    m_requests.insert(
        m_requests.begin(),
        queued_request{
            .request = {.scene = scene, .sample = -1, .source = m_sought.source},
            .buffer = m_buffer,
            .order = {.date = m_state ? m_buffer : 0},
            .sought = true});
  }
  if(const auto scene = std::exchange(m_moved, -1);
     scene >= 0 && (m_moved_buffer == m_buffer || m_moved_buffer == m_previous_buffer)
     && m_requests.size() < m_requests.capacity())
    m_requests.insert(
        m_requests.begin(),
        queued_request{
            .request = {.scene = scene, .sample = -1, .source = scene_source::gui},
            .buffer = m_buffer,
            .order = {.date = m_state ? m_buffer : 0},
            .sought = false,
            .late = m_moved_late});
  take_triggers();

  const int32_t end = sp.start + sp.length;
  // The interval was not running since: it had stopped when the node ran.
  ossia::remove_erase_if(m_requests, [this](const queued_request& q) {
    return q.request.from_node && !q.kept && q.buffer != m_buffer
           && q.buffer != m_previous_buffer;
  });
  for(auto& q : m_requests)
  {
    const bool here = q.buffer == (q.request.from_node ? m_previous_buffer : m_buffer);
    if(!here || q.request.sample < sp.start || !sp.carried)
      q.request.sample = sp.start;
  }
  for(std::size_t i = 1; i < m_requests.size(); i++)
    for(std::size_t j = i; j > 0 && m_requests[j].request.sample
                                        < m_requests[j - 1].request.sample;
        --j)
      std::swap(m_requests[j], m_requests[j - 1]);

  m_pending_from = sp.start;
  m_waits.clear();
  if(m_pending)
    m_waits.push_back(
        {.order = m_pending->order, .scene = m_pending->scene, .from = sp.start});
  apply_first(tok, sp);
  if(!m_markers.empty())
    apply_markers(tok, sp);
  apply_requests(end, tok, sp);
  fire_pending(end, tok, sp);

  // The others are at the very end of the tick: they open the next one.
  for(auto& q : m_requests)
    q.kept = true;

  if(m_pending)
  {
    const auto [since, unit] = grid_at(tok, m_pending->rate, tok.musical_end_position);
    m_pending->left = unit > 0. ? unit - since : -1.;
  }
  m_ticked_until = sp.carried ? end : std::numeric_limits<int32_t>::max();
  publish();
}

scene_span scene_clock::project(const token_request& child) const noexcept
{
  scene_span res;
  if(child.start_sample < 0 || child.length_sample < 0)
  {
    res.scene = m_current;
    res.seq = m_seq;
    res.order = m_current_order;
    return res;
  }

  res.scene = m_base;
  res.seq = m_base_seq;
  res.order = m_base_order;
  const int32_t end = child.start_sample + child.length_sample;
  for(const auto& c : m_changes)
  {
    if(c.sample <= child.start_sample)
    {
      res.scene = c.scene;
      res.seq = c.seq;
      res.order = c.order;
      res.late = c.late;
    }
    else if(c.sample < end)
    {
      auto& in_child = res.changes.emplace_back(c);
      in_child.date
          = child.prev_date
            + time_value{std::llround(
                double((child.date - child.prev_date).impl)
                * (double(c.sample - child.start_sample) / child.length_sample))};
    }
  }
  return res;
}

void scene_follower::prepare()
{
  if(!table)
    return;
  // The values stay as long as their copies
  struct loans_of_table : value_loans
  {
    std::shared_ptr<const scene_values> table;
  };
  auto loans = std::make_shared<loans_of_table>();
  loans->table = table;
  for(const auto& [scene, v] : table->values)
    loans->add(v);
  if(table->otherwise)
    loans->add(*table->otherwise);
  m_loans = std::move(loans);
}

void scene_clock::add_follower(std::shared_ptr<scene_follower> f)
{
  if(!f)
    return;
  if(f->target.valid())
    (**f->target.inlet).swap_loans(f->m_loans);
  m_followers.push_back(std::move(f));
}

void scene_clock::add_follower(std::shared_ptr<scene_follower> f, follower_list& room)
{
  if(room.capacity() > m_followers.capacity() && room.empty())
  {
    room.insert(
        room.end(), std::make_move_iterator(m_followers.begin()),
        std::make_move_iterator(m_followers.end()));
    std::swap(room, m_followers);
  }
  add_follower(std::move(f));
}

void scene_clock::remove_follower(const scene_follower* f) noexcept
{
  auto it = ossia::find_if(m_followers, [=](const auto& p) { return p.get() == f; });
  if(it != m_followers.end())
    m_followers.erase(it);
}

void scene_follower::supersede() noexcept
{
  m_held = nullptr;
  m_superseded.store(m_count, std::memory_order_release);
}

void scene_follower::tell() noexcept
{
  m_told = !written || written(m_scene, m_count);
}

void scene_follower::check_held() noexcept
{
  if(!m_held)
    return;
  if(m_mirrored.load(std::memory_order_acquire) == m_count)
    m_held = nullptr;
  else if(!target.valid() || (**target.inlet).direct_writes() != m_writes)
    supersede();
}

void scene_follower::hold(int32_t sample, const execution_state& st) noexcept
{
  check_held();
  if(!m_held)
    return;
  if(!m_told)
    tell();
  // Only in place of the address, which is not read in this buffer then
  const auto& in = *target.inlet;
  if((*in).is_event || !in.sources.empty() || (in.flags & (inlet::address_off | inlet::address_mixed)))
    return;
  target.write_inlet(*m_held, sample, st);
  m_writes = (*in).direct_writes();
}

void scene_follower::write(
    int32_t scene, int32_t sample, const execution_state& st) noexcept
{
  const auto* v = table->find(scene);
  if(!v)
    return;
  const bool memory = value_loans::memory(*v);
  if(memory ? !target.write_inlet(*v, sample, st, true)
            : !target.write(*v, sample, st, true))
    return;

  if(m_held)
    supersede();
  m_scene = scene;
  m_count++;
  if(memory && target.parameter)
  {
    const auto& port = **target.inlet;
    if(port.get_data().back().timestamp > std::min(sample, std::max(st.bufferSize - 1, 0)))
    {
      supersede();
    }
    else
    {
      m_held = v;
      m_writes = port.direct_writes();
    }
  }
  tell();
}

void scene_clock::write_followers(const token_request& tok) noexcept
{
  if(!m_state)
    return;

  for(const auto& ptr : m_followers)
  {
    scene_follower& f = *ptr;
    if(!f.target.node || !f.table)
      continue;

    for(const token_request& tk : f.target.node->requested_tokens)
    {
      if(tk.length_sample == 0 || tk.start_sample < tok.start_sample)
        continue;

      const scene_span sp = project(tk);
      const bool starting
          = f.m_last_buffer != m_buffer && f.m_last_buffer != m_previous_buffer;
      if((starting || sp.seq != f.m_seq) && f.table->find(sp.scene))
        f.write(sp.scene, tk.start_sample, *m_state);
      else if(f.m_held && f.m_last_buffer != m_buffer)
        f.hold(tk.start_sample, *m_state);
      f.m_seq = sp.seq;
      for(const auto& c : sp.changes)
      {
        f.write(c.scene, c.sample, *m_state);
        f.m_seq = c.seq;
      }
      f.m_last_buffer = m_buffer;
    }
  }
}

void scene_clock::send_states(const token_request& tok) noexcept
{
  if(m_changes.empty())
    return;

  m_in_own_state = true;
  for(const auto& c : m_changes)
  {
    const int i = find(c.scene);
    if(i < 0 || !m_scenes[i].state)
      continue;

    if(c.seq == m_sought_seq)
    {
      if(auto writer = state_of(c.scene))
      {
        if(writer->state() == node_state::active)
          writer->write_others(c.sample);
        continue;
      }
    }

    time_process& p = *m_scenes[i].state;
    token_request at{0_tv, 0_tv, 0_tv, tok.offset + (c.date - tok.prev_date), tok.speed,
                     {},   {}};
    at.start_sample = c.sample;
    at.length_sample = c.sample >= 0 ? 0 : -1;
    const auto chain = std::exchange(g_chain, uint8_t(c.chain + 1));
    p.start();
    p.state(at);
    p.stop();
    g_chain = chain;
  }
  m_in_own_state = false;
  for(const auto& f : m_followers)
    f->check_held();
}

void scene_clock::defer(time_process& p, const token_request& tok)
{
  if(m_settled)
  {
    p.state(tok);
  }
  else if(m_deferred.size() == m_deferred.capacity())
  {
    m_refused++;
    p.state(tok);
  }
  else
  {
    m_deferred.push_back({&p, request_gate::current(), tok});
  }
}

void scene_clock::run(deferred& d) noexcept
{
  // What it runs may defer others, or stop some.
  const deferred next = d;
  d.process = nullptr;
  if(!next.process)
    return;
  const request_gate gate{request_gate::resumed{next.gate}};
  next.process->state(next.token);
}

void scene_clock::run_deferred() noexcept
{
  for(std::size_t i = 0; i < m_deferred.size(); i++)
    run(m_deferred[i]);
  m_deferred.clear();
}

void scene_clock::flush_deferred(const time_process& process) noexcept
{
  for(std::size_t i = 0; i < m_deferred.size(); i++)
    if(m_deferred[i].process == &process)
      run(m_deferred[i]);
}

void scene_clock::start() noexcept
{
  m_opening = true;
  for(const auto& e : m_scenes)
    if(e.trigger)
      e.trigger->skip();
}

void scene_clock::stop() noexcept
{
  if(m_held)
  {
    int32_t to = m_pending && m_pending->moves ? m_pending->scene : -1;
    for(const auto& q : m_requests)
      if(q.request.kind == scene_request::move)
        to = q.request.scene;
    if(to >= 0)
    {
      m_moved = to;
      m_moved_buffer = buffer();
    }
  }
  const double late = std::exchange(m_moved_late, 0.);
  if(m_moved >= 0)
    m_moved_late = late;
  m_requests.clear();
  m_sought.scene = -1;
  m_pending.reset();
  m_waits.clear();
  m_changes.clear();
  m_ticked_until = 0;
  m_opening = false;
  m_skip_first = false;
  m_at_end = -1;
  if(m_current >= 0)
    m_seq++;
  m_current = m_base = -1;
  m_base_seq = m_seq;
  m_base_order = m_current_order = m_applied = {};
  m_current_source = scene_source::none;
  m_refused = 0;
  publish();
}

void scene_clock::seek() noexcept
{
  const auto scene = seek_scope::is_known() ? m_sought.scene : -1;
  const bool opening = m_opening, skip = m_skip_first;
  stop();
  m_opening = opening;
  m_skip_first = skip;
  m_sought.scene = scene;
}

bool scene_clock::loop() noexcept
{
  if(!m_held)
  {
    seek();
    return false;
  }
  m_at_end = -1;
  return true;
}

void scene_clock::publish() noexcept
{
  scene_snapshot s;
  s.seq = m_seq;
  s.current = m_current;
  s.source = m_current_source;
  if(m_pending)
  {
    s.left = m_pending->left;
    s.pending = m_pending->scene;
    s.pending_source = m_pending->source;
  }
  s.refused = m_refused;
  if(s == m_published)
    return;
  m_published = s;
  m_snapshot.produce(s);
}
}
