#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/dataflow/exec_state_facade.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/graph_edge.hpp>
#include <ossia/dataflow/midi_merge.hpp>
#include <ossia/dataflow/nodes/effect_lanes.hpp>
#include <ossia/dataflow/nodes/effect_node_ports.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/requested_frames.hpp>
#include <ossia/dataflow/step_messages.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/math.hpp>

#include <algorithm>
#include <cmath>

namespace ossia
{
using namespace step_detail;
static std::unique_ptr<inlet> make_inlet(int kind)
{
  switch(kind)
  {
    case audio_port::which:
      return std::make_unique<audio_inlet>();
    case midi_port::which:
      return std::make_unique<midi_inlet>();
    case value_port::which:
      return std::make_unique<value_inlet>();
    case texture_port::which:
      return std::make_unique<texture_inlet>();
    case geometry_port::which:
      return std::make_unique<geometry_inlet>();
    default:
      return {};
  }
}

static std::unique_ptr<outlet> make_outlet(int kind)
{
  switch(kind)
  {
    case audio_port::which:
      return std::make_unique<audio_outlet>();
    case midi_port::which:
      return std::make_unique<midi_outlet>();
    case value_port::which:
      return std::make_unique<value_outlet>();
    case texture_port::which:
      return std::make_unique<texture_outlet>();
    case geometry_port::which:
      return std::make_unique<geometry_outlet>();
    default:
      return {};
  }
}

struct effect_grid_node::view
{
  const effect_pattern& p;
  const lane_list& ids;

  int length() const noexcept { return p.length; }
  int division() const noexcept { return p.division; }
  int lane_count() const noexcept { return int(p.lanes.size()); }
  int lane_length(int i) const noexcept
  {
    const auto& l = p.lanes[i];
    return std::min(l.length > 0 ? l.length : p.length, int(l.steps.size()));
  }
  int lane_division(int i) const noexcept
  {
    const auto& l = p.lanes[i];
    return l.division > 0 ? l.division : p.division;
  }
  static bool leads(int) noexcept { return false; }
};

struct effect_grid_node::visitor
{
  effect_grid_node& self;
  const token_request& tk;
  const step_tick& tick;

  void before(double position) const noexcept
  {
    if(tick.timed && self.m_changes.size() >= max_changes / 2)
      self.flush(tk, tick, position);
  }
  void main_point() const noexcept { }
  void after_point(int64_t) const noexcept { }
  void step(int i, int64_t n, double position, double unit, int64_t offset) const noexcept
  {
    auto& l = self.lanes[i];
    if(tick.timed)
    {
      const auto& lane = self.m_patterns[self.current_pattern].lanes[i];
      const view v{self.m_patterns[self.current_pattern], self.m_lanes};
      self.play_in_time(
          l, n, v.lane_length(i), position, unit,
          [&](int s) { return lane.steps[s].offset; },
          [&](int s) -> double {
        const float r = lane.steps[s].offset_random;
        if(r <= 0.f || (lane.random_per_hit & effect_pattern::lane::offset_per_hit))
          return 0.;
        return std::uniform_real_distribution<>{-r, r}(self.m_rng);
      },
          [&](int64_t k, double, double at) { self.play_step(i, k, at, unit); });
      return;
    }

    // Going backwards, the start of a step is where the one before it is
    // entered.
    if(tick.rewinding)
      n--;
    const int64_t head = n >= 0 ? self.block_start(i, n) : -1;
    const bool on = head >= 0 && self.plays(i, n);
    l.shown = -1;
    l.early = -1;
    l.velocity = 1.f;
    self.set(i, tick.start + offset, on, on && !tick.rewinding && head == n);
  }
};

effect_grid_node::effect_grid_node(std::shared_ptr<effect_routing> routing)
    : m_routing{std::move(routing)}
{
  m_changes.reserve(max_changes);
  m_saved.changes.reserve(max_changes);
  for(int kind = 0; kind < effect_kinds; kind++)
  {
    m_inlets.push_back((in[kind] = make_inlet(kind)).get());
    m_outlets.push_back((out[kind] = make_outlet(kind)).get());
  }
  for(auto p :
      {&pattern_select, &switch_quantification, &fill_in, &density_in, &velocity_in,
       &swing_in, &ratchet_in, &pace_in, &repeat_time_in, &input_level_in})
    m_inlets.push_back(p);
  for(auto p : {&pattern_select, &switch_quantification, &fill_in})
    (*p)->is_event = true;
}

effect_grid_node::~effect_grid_node() = default;

static bool is_rendered(int kind) noexcept
{
  return kind == texture_port::which || kind == geometry_port::which;
}

const inlet* effect_grid_node::forwarded_inlet(const outlet& o) const noexcept
{
  const int kind = int(o.which());
  return is_rendered(kind) && &o == out[kind].get() ? in[kind].get() : nullptr;
}

void effect_grid_node::replace(
    lane_list& list, std::vector<effect_pattern>& patterns) noexcept
{
  end_preview();
  if(valid_index(current_pattern, m_patterns) && valid_index(current_pattern, patterns))
    follow(
        view{m_patterns[current_pattern], m_lanes}, view{patterns[current_pattern], list},
        [](const view& v, int i) { return v.ids[i]->id; });
  std::swap(m_lanes, list);
  std::swap(m_patterns, patterns);
  m_refresh = true;
}

void effect_grid_node::prepare(const execution_state& st) noexcept
{
  graph_node::prepare(st);
  m_ratio = st.modelToSamplesRatio;
}

void effect_grid_node::start() noexcept
{
  end_preview();
  restart(std::numeric_limits<double>::quiet_NaN());
  forget_pattern();
  m_scene_seq = -1;
  transport_requested = false;
  m_transport_at = -1;
  m_refresh = true;
  m_fresh_input = true;
  m_changes.clear();
  for(auto& l : m_lanes)
  {
    l->gate.reset();
    l->levels.reset();
    l->taken.reset();
    l->blocks.clear();
    l->stepping = false;
    l->was_open = false;
    l->missed_start = false;
    l->starts.clear();
    l->previewed.clear();
  }
  for(auto& any : m_routing->any)
    any.reset();
}

//! A run starts inside an execution: the gates keep what they were until there.
void effect_grid_node::restart_at(int64_t sample) noexcept
{
  restart(std::numeric_limits<double>::quiet_NaN());
  forget_pattern();
  m_refresh = true;
  m_changes.clear();
  set_all(sample, false);
  if(m_previewing)
    return;
  for(auto& l : m_lanes)
  {
    if(l->restarts.size() == l->restarts.capacity())
      l->restarts.pop_back();
    l->restarts.push_back(sample);
  }
}

void effect_grid_node::begin_gates() noexcept
{
  end_preview();
  for(auto& l : m_lanes)
  {
    l->starts.clear();
    l->previewed.clear();
    l->was_open = l->gate.before() || l->gate.on() || !l->gate.changes().empty();
    l->gate.begin();
    l->taken.begin();
    l->restarts.clear();
    l->blocks.clear();
  }
  for(auto& any : m_routing->any)
    any.begin();
}

void effect_grid_node::set_rate(float v) noexcept
{
  if(safe_isfinite(v))
    switch_rate = std::clamp(v, 0.f, 64.f);
}

void effect_grid_node::set_input_level(float v) noexcept
{
  if(safe_isfinite(v))
    m_routing->input_level = std::clamp(v, 0.f, 1.f);
}

void effect_grid_node::select_pattern(int pattern) noexcept
{
  end_preview();
  request_pattern(pattern, int(m_patterns.size()));
}

void effect_grid_node::read_controls() noexcept
{
  read_patterns(*pattern_select, int(m_patterns.size()));
  if(const auto& v = switch_quantification->get_data(); !v.empty())
    set_rate(ossia::convert<float>(v.back().value));
  if(const auto& v = fill_in->get_data(); !v.empty())
    fill = ossia::convert<bool>(v.back().value);
  if(const auto& v = density_in->get_data(); !v.empty())
    set_density(ossia::convert<float>(v.back().value));
  if(const auto& v = velocity_in->get_data(); !v.empty())
    set_velocity_scale(ossia::convert<float>(v.back().value));
  if(const auto& v = swing_in->get_data(); !v.empty())
    set_swing(ossia::convert<float>(v.back().value));
  if(const auto& v = ratchet_in->get_data(); !v.empty())
    set_ratchet_scale(ossia::convert<float>(v.back().value));
  if(const auto& v = pace_in->get_data(); !v.empty())
    set_pace_offset(ossia::convert<float>(v.back().value));
  if(const auto& v = repeat_time_in->get_data(); !v.empty())
    set_repeat_time(ossia::convert<ossia::vec2f>(v.back().value));
  if(const auto& v = input_level_in->get_data(); !v.empty())
    set_input_level(ossia::convert<float>(v.back().value));
}

int64_t effect_grid_node::block_start(int i, int64_t n) const noexcept
{
  const view v{m_patterns[current_pattern], m_lanes};
  const int len = v.lane_length(i);
  if(len <= 0)
    return -1;
  const auto& steps = v.p.lanes[i].steps;
  const int step = int(n % len);
  if(steps[step].state == effect_step::off)
    return -1;
  int first = step;
  while(first > 0 && steps[first].state == effect_step::tie
        && steps[first - 1].state != effect_step::off)
    first--;
  return n - (step - first);
}

float effect_grid_node::spread(float r) noexcept
{
  return r > 0.f ? std::uniform_real_distribution<float>{-r, r}(m_rng) : 0.f;
}

bool effect_grid_node::plays(int i, int64_t n) noexcept
{
  const int64_t head = block_start(i, n);
  return head >= 0 && decide(i, head).plays;
}

const effect_lane_state::decided&
effect_grid_node::decide(int i, int64_t head) noexcept
{
  auto& decisions = lanes[i].decisions;
  for(const auto& d : decisions)
    if(d.head == head)
      return d;

  const view v{m_patterns[current_pattern], m_lanes};
  const int len = v.lane_length(i);
  const auto& s = v.p.lanes[i].steps[head % len];
  const double chance = double(s.chance) * density;
  auto& d = decisions[0].head <= decisions[1].head ? decisions[0] : decisions[1];
  d.head = head;
  d.plays = condition_holds(s.condition, s.cycle_a, s.cycle_b, head / len)
            && (chance >= 1. || std::uniform_real_distribution<>{}(m_rng) < chance);
  d.velocity = s.velocity;
  if(d.plays && !(v.p.lanes[i].random_per_hit & effect_pattern::lane::velocity_per_hit))
    d.velocity += spread(s.velocity_random);
  return d;
}

void effect_grid_node::push(change c) noexcept
{
  // The ends keep some room: one that is lost leaves its lane open until the
  // next step.
  constexpr std::size_t ends = 2 * max_lanes;
  if(m_changes.size() >= (c.on ? max_changes - ends : max_changes)
     || !safe_isfinite(c.position))
    return;
  c.order = m_order++;
  m_changes.push_back(c);
}

//! The n-th step of a lane, which starts at `at`: what it does, and its hits.
void effect_grid_node::play_step(int i, int64_t n, double at, double unit) noexcept
{
  const auto& pattern = m_patterns[current_pattern].lanes[i];
  const int len = view{m_patterns[current_pattern], m_lanes}.lane_length(i);
  const int64_t head = block_start(i, n);
  change c{.position = at, .n = n, .lane = int16_t(i)};
  if(!plays(i, n))
  {
    push(c);
    return;
  }

  const auto& s = pattern.steps[n % len];
  using lane = effect_pattern::lane;
  const bool velocities = pattern.random_per_hit & lane::velocity_per_hit;
  const bool offsets = pattern.random_per_hit & lane::offset_per_hit;
  const bool gates = pattern.random_per_hit & lane::gate_per_hit;
  const float velocity = decide(i, head).velocity;
  const float velocity_random
      = velocities ? pattern.steps[head % len].velocity_random : 0.f;
  const float gate = gates ? 0.f : spread(s.gate_random);

  std::array<step_hit, max_step_hits> h;
  const int count = hits(s.ratchet, s.pace, unit, h, [&](int) {
    return s.gate + (gates ? spread(s.gate_random) : gate);
  });
  for(int k = 0; k < count; k++)
  {
    const double next = k + 1 < count ? h[k + 1].on : 1.;
    double shift = 0.;
    if(offsets)
    {
      shift = double(spread(s.offset_random)) * (next - h[k].on);
      if(k == 0)
        shift = std::max(0., shift);
    }
    c.on = true;
    // A block is as loud as its first step, all along.
    c.first = k > 0 || head == n;
    c.velocity = velocity + (c.first ? spread(velocity_random) : 0.f);
    c.velocity = std::clamp(c.velocity, 0.f, 1.f) * velocity_scale;
    c.position = at + (h[k].on + shift) * unit;
    push(c);
    if(h[k].off < next - 1e-9)
    {
      c.on = false;
      c.first = false;
      c.position = at + (h[k].off + shift) * unit;
      push(c);
    }
  }
}

void effect_grid_node::set(int i, int64_t sample, bool on, bool first) noexcept
{
  lanes[i].on = on;
  open(i, sample, first);
}

void effect_grid_node::open(int i, int64_t sample, bool first) noexcept
{
  auto& lane = *m_lanes[i];
  const bool on = lanes[i].on && lane.enabled;
  if(m_previewing)
  {
    const bool starts = on && (!std::exchange(lane.will_step, on) || first);
    if(starts && lane.starts.size() < lane.starts.capacity()
       && lane.previewed.size() < lane.previewed.capacity())
    {
      lane.starts.push_back({.sample = sample});
      lane.previewed.push_back(sample);
    }
    return;
  }
  const bool before = std::exchange(lane.stepping, on);
  const float velocity = lanes[i].velocity;
  const bool always = lane.plays == lane_plays::always;
  lane.gate.set(sample, always ? lane.enabled : on, always ? 1.f : velocity);
  const auto tell = [&](bool start) {
    if(lane.blocks.size() < effect_lane::max_blocks)
      lane.blocks.push_back({sample, start, velocity});
  };
  if(before && (!on || first))
    tell(false);
  if(on && (!before || first))
  {
    tell(true);
    if(lane.from_start && !ossia::contains(lane.previewed, sample))
      lane.missed_start = true;
  }

  for(int kind = 0; kind < int(m_routing->any.size()); kind++)
    m_routing->any[kind].set(sample, ossia::any_of(m_lanes, [=](const auto& l) {
      return l->gate.on()
             && (kind == value_port::which ? l->gives >> kind & 1 : l->replaces(kind));
    }));

  bool taken = false;
  for(const auto& l : m_lanes)
  {
    l->taken.set(sample, taken);
    taken |= !m_routing->parallel && l->gate.on() && l->replaces(midi_port::which);
  }
}

bool effect_grid_node::needs(
    const effect_lane& lane, const token_request& tk) const noexcept
{
  // What was open fades out
  if(lane.was_open || lane.gate.on()
     || (m_previewing && (lane.will_step || !lane.previewed.empty())))
    return true;
  if(!lane.enabled)
    return false;
  if(lane.plays != lane_plays::steps)
    return true;
  const auto it
      = ossia::find_if(m_lanes, [&](const auto& l) { return l.get() == &lane; });
  const int i = int(it - m_lanes.begin());
  return it == m_lanes.end() || i >= max_lanes || may_open(i, tk);
}

bool effect_grid_node::may_open(int i, const token_request& tk) const noexcept
{
  const int patterns = int(m_patterns.size());
  if(patterns == 0)
    return false;
  if(tk.backward() || tk.discontinuity || tk.restarts || transport_requested
     || m_transport_at >= 0 || m_refresh || pending_pattern >= 0
     || !(tk.musical_end_position > tk.musical_start_position)
     || !pattern_select.sources.empty() || !pattern_select->get_data().empty()
     || !valid_index(current_pattern, m_patterns))
    return true;
  if(const auto& scenes = followed_by().clock)
    if(const auto s = scenes->project(tk); int64_t(s.seq) != m_scene_seq || !s.changes.empty())
      return true;
  if(waiting())
    return false;
  const double end = tk.musical_end_position;
  if(ossia::any_of(m_changes, [&](const change& c) {
       return c.lane == i && c.on && c.position < end;
     }))
    return true;

  const view v{m_patterns[current_pattern], m_lanes};
  if(!valid_index(i, v.p.lanes))
    return false;
  const auto& l = lanes[i];
  const int len = v.lane_length(i);
  if(len <= 0)
    return false;
  if(l.last < 0 || l.last + 1 != l.played)
    return true;
  const double unit = 4. / v.lane_division(i);
  const double bar = quarters_in_bar(tk) / unit;
  // The grid starts again at each bar: a step can be shorter
  const double shorter = std::abs(bar - std::round(bar)) > 1e-6 ? 1. : 0.;
  const auto& steps = v.p.lanes[i].steps;
  for(int k = 0; k < len; k++)
  {
    const auto& s = steps[(l.played + k) % len];
    const double early = shorter + std::max(0.f, s.offset_random - s.offset);
    const double at = l.last_at + (k + 1 - early) * unit;
    if(at - unit * 2. >= end)
      break;
    if(s.state != effect_step::off && at < end + 1e-9)
      return true;
  }
  return false;
}

void effect_grid_node::set_all(int64_t sample, bool on) noexcept
{
  for(int i = 0; i < std::min(int(m_lanes.size()), max_lanes); i++)
    set(i, sample, on);
}

void effect_grid_node::flush(
    const token_request& tk, const step_tick& tick, double position) noexcept
{
  const auto due = std::partition(m_changes.begin(), m_changes.end(), [=](auto& c) {
    return c.position < position - 1e-9;
  });
  std::sort(m_changes.begin(), due, [](const change& a, const change& b) {
    return a.position != b.position ? a.position < b.position : a.order < b.order;
  });
  for(auto it = m_changes.begin(); it != due; ++it)
  {
    auto& l = lanes[it->lane];
    if(it->n < l.shown)
      continue;
    l.shown = it->n;
    if(it->on && (it->first || !l.on))
      l.velocity = it->velocity;
    const double at = std::max(it->position, tk.musical_start_position);
    set(it->lane, tick.start + tk.physical_position(at, tick.ratio), it->on, it->first);
  }
  m_changes.erase(m_changes.begin(), due);
}

//! What the lanes do at a point they did not step to: after a jump or an edit.
void effect_grid_node::refresh(const token_request& tk, const step_tick& tick) noexcept
{
  m_changes.clear();
  if(waiting())
    return set_all(tick.start, false);
  for(int i = 0; i < std::min(int(m_lanes.size()), max_lanes); i++)
    refresh(i, tk, tick);
}

void effect_grid_node::refresh(
    int i, const token_request& tk, const step_tick& tick) noexcept
{
  const view v{m_patterns[current_pattern], m_lanes};
  auto& l = lanes[i];
  l.early = -1;
  l.shift_for = -1;
  l.shown = -1;
  const int64_t n = l.played - 1;
  if(l.last < 0)
    l.last = n;
  const int len = v.lane_length(i);
  if(!tick.timed || n < 0 || len <= 0)
  {
    l.velocity = 1.f;
    set(i, tick.start, n >= 0 && plays(i, n));
    return;
  }

  const double now = tk.musical_start_position;
  const int division = v.lane_division(i);
  const double unit = 4. / division;
  const double here
      = point_before(now, tk.musical_start_last_bar, quarters_in_bar(tk), division);
  const auto pushed = std::ssize(m_changes);
  const auto play = [&](int64_t k) {
    const int step = int(k % len);
    play_step(
        i, k,
        here
            + (double(k - n) + v.p.lanes[i].steps[step].offset + swing_delay(step)) * unit,
        unit);
  };
  if(n > 0)
    play(n - 1);
  play(n);
  if(v.p.lanes[i].steps[(n + 1) % len].offset < 0.f)
  {
    play(n + 1);
    l.early = n + 1;
  }

  // What was before now makes the state; the rest is to come.
  const auto begin = m_changes.begin() + pushed;
  std::sort(begin, m_changes.end(), [](const change& a, const change& b) {
    return a.position != b.position ? a.position < b.position : a.order < b.order;
  });
  bool on = false;
  auto it = begin;
  for(; it != m_changes.end() && it->position < now - 1e-9; ++it)
  {
    if(it->n < l.shown)
      continue;
    l.shown = it->n;
    if(it->on && (it->first || !on))
      l.velocity = it->velocity;
    on = it->on;
  }
  m_changes.erase(begin, it);
  set(i, tick.start, on);
}

void effect_grid_node::play(
    const token_request& tk, const step_tick& tick, int64_t from, int64_t to) noexcept
{
  if(waiting())
    return;
  walk(
      view{m_patterns[current_pattern], m_lanes}, tk, tick, from, to,
      visitor{*this, tk, tick});
}

void effect_grid_node::evaluate(const token_request& tk, double ratio) noexcept
{
  const step_tick tick{tk, ratio};
  const int count = int(m_patterns.size());
  update_tempo(tk.tempo);
  if(tk.model_read_duration() == 0_tv)
  {
    settle(tick.start, count);
    return;
  }
  if(m_patterns.empty())
  {
    set_all(tick.start, false);
    return;
  }

  current_pattern = std::clamp(current_pattern, 0, count - 1);
  const bool waited = waiting();
  begin_tick(tk, tick.start, ratio, count);
  if(waited && !waiting())
    m_refresh = true;

  const int n = std::min(int(m_lanes.size()), max_lanes);
  const auto grid = [this] { return view{m_patterns[current_pattern], m_lanes}; };
  const bool joining = join(tk);
  if(joining)
    start_on_request(count);
  if(turn(grid(), tk))
    m_refresh = true;
  if(transport_requested || (joining && tick.timed))
  {
    transport_requested = false;
    reposition(grid(), tk);
    m_refresh = true;
  }
  if(tick.timed)
    resync(grid(), tk, [this](int) { m_refresh = true; });
  if(!tick.timed)
    m_changes.clear();
  if(m_refresh)
  {
    m_refresh = false;
    refresh(tk, tick);
  }
  // Muted, or put aside by a solo.
  for(int i = 0; i < n; i++)
    open(i, tick.start);

  int64_t from = 0;
  while(const auto at = next_switch(tk, ratio, count))
  {
    play(tk, tick, from, at->offset);
    if(tick.timed)
      flush(tk, tick, at->position);
    take_pending();
    restart(at->position);
    m_changes.clear();
    set_all(tick.start + at->offset, false);
    from = at->offset;
  }
  play(tk, tick, from, std::numeric_limits<int64_t>::max());
  if(tick.timed)
    flush(tk, tick, tk.musical_end_position);
}

namespace
{
//! Long enough not to click, short enough to stay on the beat.
double ramp_step(exec_state_facade st) noexcept
{
  return 1. / std::max(16., std::round(st.sampleRate() * 0.002));
}
}

void effect_grid_node::ramp_input(
    const token_request& tk, exec_state_facade st) noexcept
{
  const window w{tk, st};
  auto& r = *m_routing;
  for(auto v : {&r.input, &r.dry_left})
    if(std::ssize(*v) < w.to)
      v->resize(w.to);
  std::fill(r.dry_left.begin() + w.from, r.dry_left.begin() + w.to, 1.);

  const double to = r.input_level;
  if(std::exchange(m_fresh_input, false))
    m_input = to;
  const double step = ramp_step(st);
  for(int64_t k = w.from; k < w.to; k++)
    r.input[k] = m_input
        = to > m_input ? std::min(to, m_input + step) : std::max(to, m_input - step);
}

void effect_grid_node::advance(const token_request& tk, double ratio) noexcept
{
  if(tk.restarts)
    restart_at(step_tick{tk, ratio}.start);
  if(tk.discontinuity)
    transport_requested = true;
  if(m_transport_at >= 0 && m_runs > m_transport_at)
  {
    transport_requested = true;
    m_transport_at = -1;
  }
  // What plays on a step that was moved to has to be told where it is
  if(m_previewing && transport_requested)
    for(auto& l : m_lanes)
      l->will_step = false;
  evaluate(tk, ratio);
}

//! The inlet only has what the scenes ask for once all that plays was requested.
void effect_grid_node::expect_scenes(const token_request& tk, int64_t start) noexcept
{
  const auto& [clock, table] = followed_by();
  if(!clock || !table)
    return;
  const auto expect = [&](int32_t scene, int64_t sample) {
    if(const auto v = table->find(scene))
      expect_pattern(sample, ossia::convert<int>(*v));
  };
  const auto s = clock->project(tk);
  if(int64_t(s.seq) != m_scene_seq)
    expect(s.scene, start);
  for(const auto& change : s.changes)
    expect(change.scene, change.sample);
}

void effect_grid_node::preview() noexcept
{
  if(requested_tokens.empty()
     || ossia::none_of(m_lanes, [](const auto& l) { return l->from_start; }))
    return;
  if(!std::exchange(m_previewing, true))
  {
    m_saved.patterns = *this;
    m_saved.walker = *this;
    m_saved.controls = *this;
    m_saved.changes.assign(m_changes.begin(), m_changes.end());
    m_saved.rng = m_rng;
    m_saved.order = m_order;
    m_saved.transport_at = m_transport_at;
    m_saved.refresh = m_refresh;
    for(auto& l : m_lanes)
      l->will_step = l->stepping;
    read_controls();
  }
  const auto& tk = requested_tokens.back();
  const step_tick tick{tk, m_ratio};
  for(auto& l : m_lanes)
  {
    l->starts.clear();
    if(std::exchange(l->missed_start, false) && l->stepping && l->from_start)
      l->starts.push_back({.sample = tick.start});
  }
  m_runs = int(requested_tokens.size());
  expect_scenes(tk, tick.start);
  advance(tk, m_ratio);

  const auto frames = (tk.speed == 0. && tk.length_sample < 0)
                          ? 0
                          : int64_t(tk.physical_write_duration(m_ratio));
  const double unit = frames > 0 ? double((tk.date - tk.prev_date).impl) / frames : 0.;
  for(auto& l : m_lanes)
    for(auto& s : l->starts)
    {
      const auto at = std::clamp<int64_t>(s.sample - tick.start, 0, frames);
      s.at = time_value{int64_t(std::round(double(at) * unit))};
    }
}

//! The run does the same again, and for good.
void effect_grid_node::end_preview() noexcept
{
  if(!std::exchange(m_previewing, false))
    return;
  static_cast<step_pattern_switch&>(*this) = m_saved.patterns;
  set_follows(bool(followed_by().clock));
  static_cast<step_walker<effect_lane_state>&>(*this) = m_saved.walker;
  static_cast<step_controls&>(*this) = m_saved.controls;
  m_changes.swap(m_saved.changes);
  m_rng = m_saved.rng;
  m_order = m_saved.order;
  m_transport_at = m_saved.transport_at;
  m_refresh = m_saved.refresh;
}

void effect_grid_node::run(const token_request& tk, exec_state_facade st) noexcept
{
  end_preview();
  if(m_runs++ == 0)
  {
    read_controls();
    out[audio_port::which]->cast<audio_port>() = in[audio_port::which]->cast<audio_port>();
    out[midi_port::which]->cast<midi_port>().messages
        = in[midi_port::which]->cast<midi_port>().messages;
    requested_frames{*this, st}.keep_inside(
        out[midi_port::which]->cast<midi_port>().messages);
    std::swap(
        in[value_port::which]->cast<value_port>().get_data(),
        out[value_port::which]->cast<value_port>().get_data());
  }

  ramp_input(tk, st);

  m_ratio = st.modelToSamples();
  advance(tk, m_ratio);
  if(const auto& scenes = followed_by().clock)
  {
    const auto s = scenes->project(tk);
    m_scene_seq = int64_t(s.changes.empty() ? s.seq : s.changes.back().seq);
  }

  if(m_runs >= int(requested_tokens.size()))
  {
    for(auto& l : m_lanes)
      l->gate.finish(*st.impl);
    for(auto& any : m_routing->any)
      any.finish(*st.impl);
    publish();
  }
}

void effect_grid_node::publish() noexcept
{
  constexpr auto relaxed = std::memory_order_relaxed;
  const int n = std::min(int(m_lanes.size()), max_lanes);
  for(int i = 0; i < n; i++)
  {
    shown.steps[i].store(lanes[i].last, relaxed);
    shown.on[i].store(m_lanes[i]->gate.on(), relaxed);
  }
  shown.pattern.store(m_patterns.empty() || waiting() ? -1 : current_pattern, relaxed);
  shown.pending.store(pending_pattern, relaxed);
}

effect_node::~effect_node() = default;

namespace
{
class lane_events final : public effect_node
{
public:
  explicit lane_events(std::shared_ptr<effect_lane> l)
      : lane{std::move(l)}
  {
    for(auto& p : m_out)
      m_outlets.push_back(&p);
  }
  std::string label() const noexcept override { return "effect_events"; }

  void run(const token_request&, exec_state_facade) noexcept override
  {
    if(!std::exchange(m_first, false))
      return;
    for(const auto& b : lane->blocks)
    {
      if(b.start)
        m_out[int(lane_event::velocity)]->write_value(b.velocity, b.sample);
      m_out[int(b.start ? lane_event::start : lane_event::end)]->write_value(
          ossia::impulse{}, b.sample);
      m_out[int(lane_event::gate)]->write_value(b.start, b.sample);
    }
  }

  const std::shared_ptr<effect_lane> lane;

private:
  std::array<value_outlet, lane_event_count> m_out;
};

class lane_level final : public effect_node
{
public:
  explicit lane_level(std::shared_ptr<effect_lane> l)
      : lane{std::move(l)}
  {
    m_inlets.push_back(&m_in);
  }
  std::string label() const noexcept override { return "effect_level"; }
  void start() noexcept override
  {
    level = 1.f;
    lane->levels.reset();
  }

  void run(const token_request&, exec_state_facade) noexcept override
  {
    if(!std::exchange(m_first, false))
      return;
    const auto& gate = lane->gate;
    auto& levels = lane->levels;
    const auto& changes = gate.changes();
    bool on = gate.before();
    const bool as_steps = ossia::any_of(m_in.sources, [](const graph_edge* e) {
      return e->out_node && (e->out_node->muted() || e->out_node->bypassed());
    });
    if(m_in.sources.empty())
      level = 1.f;
    else if(as_steps)
      level = gate.level_before();
    if(levels.on() != on || levels.level() != level)
      levels.set(0, on, level);
    levels.begin();
    if(as_steps)
    {
      for(const auto& c : changes)
        levels.set(c.sample, c.on, level = c.level);
      return;
    }

    std::size_t next = 0;
    int64_t last = 0;
    const auto open_until = [&](int64_t sample) {
      for(; next < changes.size() && changes[next].sample <= sample; next++)
      {
        on = changes[next].on;
        levels.set(last = changes[next].sample, on, level);
      }
    };
    for(const auto& v : m_in->get_data())
    {
      const float to = ossia::convert<float>(v.value);
      if(!ossia::safe_isfinite(to))
        continue;
      const auto at = std::max(last, v.timestamp);
      open_until(at - 1);
      level = std::clamp(to, 0.f, 1.f);
      levels.set(last = at, on, level);
    }
    open_until(never);
  }

  const std::shared_ptr<effect_lane> lane;

private:
  value_inlet m_in;
  float level{1.f};
};

template <typename In, typename Out, std::size_t N = 1>
class feed_ports : public effect_node_ports<In, Out, N>
{
public:
  explicit feed_ports(std::shared_ptr<effect_lane> l)
      : lane{std::move(l)}
  {
  }
  std::string label() const noexcept override { return "effect_feed"; }

  const std::shared_ptr<effect_lane> lane;
};

/// Audio ///

//! A gate, made of short ramps rather than of steps.
struct gate_ramp
{
  double value{};
  //! The last one it was open at.
  double level{1.};
  //! It opened since the start: a lane that rings stays open from there on, and
  //! what one that never was makes is not heard.
  bool opened{};
  bool started{};

  enum stay_t : uint8_t
  {
    closed,
    never,
    once_opened,
    always
  };

  void start() noexcept { *this = gate_ramp{}; }

  //! False when it stayed at `value` all along; `env` is not written.
  //! @p levels: opens as much as the gate says.
  bool render(
      const step_gate& gate, int64_t from, int64_t to, double step, stay_t stay,
      std::vector<double>& env, bool levels = false) noexcept
  {
    const auto target = [&](bool on, float at) {
      on &= stay != closed;
      opened |= on;
      if(on && levels)
        level = at;
      return on || stay == always || (stay == once_opened && opened) ? level : 0.;
    };
    if(!std::exchange(started, true) && stay == always)
      value = 1.;
    if(gate.changes().empty() && value == target(gate.before(), gate.level_before()))
      return false;
    if(std::ssize(env) < to - from)
      env.resize(to - from);
    gate.for_each_part(from, to, [&](int64_t a, int64_t b, bool on, float at) {
      const double t = target(on, at);
      for(; a < b && value != t; a++)
      {
        value = t > value ? std::min(t, value + step) : std::max(t, value - step);
        env[a - from] = value;
      }
      std::fill(env.begin() + (a - from), env.begin() + (b - from), value);
    });
    return true;
  }
};

//! Calls f for each of some positions, as the samples given reach them.
template <typename Positions, typename F>
struct at_each
{
  const Positions& positions;
  F f;
  std::size_t next{};
  void operator()(int64_t sample) noexcept
  {
    for(; next < positions.size() && sample >= positions[next]; next++) [[unlikely]]
      f(positions[next]);
  }
};
template <typename P, typename F>
at_each(const P&, F) -> at_each<P, F>;

class audio_feed final : public feed_ports<audio_inlet, audio_outlet>
{
public:
  using feed_ports::feed_ports;
  void start() noexcept override { ramp.start(); }
  void prepare(const execution_state& st) noexcept override { env.resize(st.bufferSize); }

  void run(const token_request& tk, exec_state_facade st) noexcept override
  {
    if(tk.restarts)
      start();
    const window w{tk, st};
    const audio_port& i = *in[0];
    audio_port& o = *out;
    make_channels(o, i.channels(), st.bufferSize());
    const bool ramps
        = ramp.render(
            lane->gate, w.from, w.to, ramp_step(st),
            lane->cut == lane_cut::output ? gate_ramp::always : gate_ramp::never, env);
    if(!ramps && ramp.value == 0.)
      return;
    for(std::size_t c = 0; c < i.channels(); c++)
    {
      auto src = source(i, c, w.to);
      if(!src)
        continue;
      auto& dst = o.channel(c);
      if(!ramps)
        std::copy(src->begin() + w.from, src->begin() + w.to, dst.begin() + w.from);
      else
        for(int64_t k = w.from; k < w.to; k++)
          dst[k] = (*src)[k] * env[k - w.from];
    }
  }

  std::vector<double> env;
  gate_ramp ramp;
};

class audio_mix final : public effect_node_ports<audio_inlet, audio_outlet, 2>
{
public:
  audio_mix(std::shared_ptr<effect_lane> l, std::shared_ptr<effect_routing> r)
      : lane{std::move(l)}
      , routing{std::move(r)}
  {
  }
  std::string label() const noexcept override { return "effect_mix"; }
  void start() noexcept override
  {
    dry_ramp.start();
    wet_ramp.start();
  }
  void prepare(const execution_state& st) noexcept override
  {
    dry_env.resize(st.bufferSize);
    wet_env.resize(st.bufferSize);
  }

  void run(const token_request& tk, exec_state_facade st) noexcept override
  {
    if(tk.restarts)
      start();
    const window w{tk, st};
    if(std::exchange(fresh, false))
    {
      mix = lane->mix;
      volume = lane->volume;
      pan = lane->pan;
    }
    const audio_port& dry = *in[0];
    const audio_port& wet = *in[1];
    audio_port& o = *out;
    const std::size_t channels = std::max(dry.channels(), wet.channels());
    make_channels(o, channels, st.bufferSize());

    const double step = ramp_step(st);
    const bool dry_ramps
        = dry_ramp.render(
            lane->opening(), w.from, w.to, step,
            lane->replaces(audio_port::which) ? gate_ramp::never : gate_ramp::closed,
            dry_env, true);
    const bool wet_ramps
        = wet_ramp.render(
            lane->opening(), w.from, w.to, step,
            lane->cut == lane_cut::input ? gate_ramp::once_opened : gate_ramp::never,
            wet_env, true);

    const double frames = std::max<int64_t>(1, w.to - w.from);
    const double d_mix = (lane->mix - mix) / frames;
    const double d_volume = (lane->volume - volume) / frames;
    const double d_pan = (lane->pan - pan) / frames;
    const bool parallel = routing->parallel;
    const bool silent
        = !dry_ramps && !wet_ramps && dry_ramp.value == 0. && wet_ramp.value == 0.;

    if(!silent && !parallel)
    {
      double m = mix;
      for(int64_t k = w.from; k < w.to; k++)
      {
        m += d_mix;
        const double g = dry_ramps ? dry_env[k - w.from] : dry_ramp.value;
        routing->dry_left[k] *= 1. - g * m;
      }
    }

    for(std::size_t c = 0; c < channels; c++)
    {
      const auto d = source(dry, c, w.to);
      const auto e = source(wet, c, w.to);
      auto& dst = o.channel(c);

      if(silent)
      {
        if(d && !parallel)
          std::copy(d->begin() + w.from, d->begin() + w.to, dst.begin() + w.from);
        continue;
      }

      double m = mix, v = volume, p = pan;
      for(int64_t k = w.from; k < w.to; k++)
      {
        m += d_mix;
        v += d_volume;
        p += d_pan;
        const double g = dry_ramps ? dry_env[k - w.from] : dry_ramp.value;
        const double h = wet_ramps ? wet_env[k - w.from] : wet_ramp.value;
        double side = 1.;
        if(channels == 2)
          side = c == 0 ? std::min(1., 1. - p) : std::min(1., 1. + p);
        const double dry_gain = parallel ? g * (1. - m) : 1. - g * m;
        dst[k] = (d ? (*d)[k] * dry_gain : 0.) + (e ? (*e)[k] * h * m * v * side : 0.);
      }
    }
    mix = lane->mix;
    volume = lane->volume;
    pan = lane->pan;
  }

  std::shared_ptr<effect_lane> lane;
  std::shared_ptr<effect_routing> routing;
  std::vector<double> dry_env, wet_env;
  gate_ramp dry_ramp, wet_ramp;
  double mix{1.}, volume{1.}, pan{0.};
  //! The settings of the lane are only read when it runs: until then they change
  //! on another thread than the one that makes it.
  bool fresh{true};
};

//! What the lanes make, and what comes to the sequencer, at its level, where no lane
//! takes it.
struct audio_output
{
  void run(
      const audio_port& dry, const audio_port& lanes, audio_port& o,
      const effect_routing& routing, const token_request& tk,
      exec_state_facade st) noexcept
  {
    if(tk.restarts)
      ramp.start();
    const window w{tk, st};
    const std::size_t channels = std::max(dry.channels(), lanes.channels());
    make_channels(o, channels, st.bufferSize());

    for(std::size_t c = 0; c < channels; c++)
      if(auto s = source(lanes, c, w.to))
        std::copy(s->begin() + w.from, s->begin() + w.to, o.channel(c).begin() + w.from);

    const bool ramps = ramp.render(
        routing.any[audio_port::which], w.from, w.to, ramp_step(st), gate_ramp::never,
        env);
    if(std::ssize(gain) < w.to)
      gain.resize(w.to);
    bool any = false;
    for(int64_t k = w.from; k < w.to; k++)
    {
      const double open = ramps ? env[k - w.from] : ramp.value;
      const double level = routing.input[k];
      // In series it is there already, for what the lanes left of it.
      gain[k] = routing.parallel
                    ? level * (1. - open)
                    : (level - 1.) * std::min(1. - open, routing.dry_left[k]);
      any |= gain[k] != 0.;
    }
    if(!any)
      return;
    for(std::size_t c = 0; c < channels; c++)
      if(auto s = source(dry, c, w.to))
        for(int64_t k = w.from; k < w.to; k++)
          o.channel(c)[k] += (*s)[k] * gain[k];
  }

  std::vector<double> env, gain;
  gate_ramp ramp;
};

/// MIDI ///
bool is_silence(const libremidi::ump& m) noexcept
{
  return silenced_channel(m) >= 0;
}

//! An All Notes Off and an All Sound Off go everywhere, whatever the lanes are: what
//! the lanes let through of those is there twice. Returns how many messages are left.
std::size_t drop_silences(
    midi_messages& made, std::size_t count, const midi_messages& everywhere) noexcept
{
  if(ossia::none_of(everywhere, is_silence))
    return count;
  const auto end = made.begin() + count;
  const auto left = std::remove_if(made.begin(), end, [&](const libremidi::ump& m) {
    return is_silence(m) && ossia::any_of(everywhere, [&](const libremidi::ump& o) {
      return o.timestamp == m.timestamp && o.data[0] == m.data[0]
             && ((m.data[0] >> 28) == CMIDI2_MESSAGE_TYPE_MIDI_1_CHANNEL
                 || o.data[1] == m.data[1]);
    });
  });
  const auto res = std::size_t(left - made.begin());
  made.erase(left, end);
  return res;
}

//! What the lanes make, then what goes past them: a note that both hold ends with
//! the last of them.
class two_streams
{
public:
  two_streams() { start(); }

  void start() noexcept
  {
    m_merge.set_streams(2, 512);
    m_used = false;
  }
  //! There is only one of them now.
  void leave() noexcept
  {
    if(m_used)
      start();
  }

  //! The second one is from \p second on.
  void merge(midi_messages& messages, std::size_t second) noexcept
  {
    if(messages.empty())
      return;
    m_used = true;
    m_merge.sources[0].begin = 0;
    m_merge.sources[0].end = second;
    m_merge.sources[1].begin = second;
    m_merge.sources[1].end = messages.size();
    m_merge.merge(messages, 0);
  }

private:
  midi_merge m_merge;
  bool m_used{};
};

class midi_feed final : public feed_ports<midi_inlet, midi_outlet, 2>
{
public:
  using feed_ports::feed_ports;
  void prepare(const execution_state&) noexcept override
  {
    in[0]->messages.reserve(512);
    out->messages.reserve(512);
  }
  void start() noexcept override
  {
    past.clear();
    sides.start();
    notes.clear();
    held.clear();
    always = false;
  }

  void run(const token_request&, exec_state_facade st) noexcept override
  {
    if(!std::exchange(m_first, false))
      return;
    hear();
    const bool was_always = std::exchange(always, lane->cut == lane_cut::output);
    if(was_always && !always && !lane->gate.before())
      close(0);
    if(lane->plays_held_notes())
      return play_blocks(std::max(0, st.bufferSize() - 1));

    with_changes(
        lane->gate, in[0]->messages, false,
        [&](const step_gate::change& c) {
      if(!c.on && !always)
        close(c.sample);
    },
        [&](const libremidi::ump& m, bool on) {
      held.track(m);
      if((notes.route(m, on || always) & midi_lane_route::to_lane) || is_silence(m))
        out->messages.push_back(m);
    });
  }

private:
  //! What the lanes before this one make, and what they did not take.
  void hear() noexcept
  {
    auto& heard = in[0]->messages;
    const std::size_t made = drop_silences(heard, heard.size(), in[1]->messages);
    with_changes(lane->taken, in[1]->messages, false, [](const auto&) {
    }, [&](const libremidi::ump& m, bool on) {
      if((past.route(m, on) & midi_lane_route::to_dry) || is_silence(m))
        heard.push_back(m);
    });
    if(root_inputs()[0]->sources.empty())
      sides.leave();
    else
      sides.merge(heard, made);
  }

  void close(int64_t sample) noexcept
  {
    notes.lane.release(out->messages, sample);
    notes.cut();
  }

  //! Each block starts with what is held there, and leaves nothing behind.
  void play_blocks(int64_t last) noexcept
  {
    auto& o = out->messages;
    const auto& messages = in[0]->messages;
    bool on = lane->gate.before();
    std::size_t next = 0;
    const auto pass = [&](const libremidi::ump& m) {
      held.track(m);
      const note_message n{m};
      if(n.ends() ? n.held(notes.lane) : on || is_silence(m))
      {
        notes.lane.track(m);
        o.push_back(m);
      }
    };
    for(const auto& b : lane->blocks)
    {
      for(; next < messages.size() && messages[next].timestamp < b.sample; next++)
        pass(messages[next]);
      on = b.start;
      if(!on)
      {
        close(b.sample);
        continue;
      }
      // What ends on this very sample is not started again.
      for(auto i = next; i < messages.size() && messages[i].timestamp == b.sample; i++)
        if(note_message{messages[i]}.ends() || is_silence(messages[i]))
          held.track(messages[i]);
      const auto from = o.size();
      held.play(o, b.sample);
      for(auto i = from; i < o.size(); i++)
        notes.lane.track(o[i]);
    }
    for(; next < messages.size(); next++)
      pass(messages[next]);
    if(!lane->gate.on() && !notes.lane.empty())
      close(last);
  }

  midi_lane_route past;
  two_streams sides;
  midi_lane_route notes;
  held_notes held;
  bool always{};
};

class midi_mix final : public effect_node_ports<midi_inlet, midi_outlet, 2>
{
public:
  midi_mix(std::shared_ptr<effect_lane> l, std::shared_ptr<effect_routing> r)
      : lane{std::move(l)}
      , routing{std::move(r)}
  {
  }
  std::string label() const noexcept override { return "effect_mix"; }
  void start() noexcept override
  {
    notes.clear();
    held.clear();
    sides.start();
    opened = false;
  }

  void run(const token_request&, exec_state_facade) noexcept override
  {
    if(!std::exchange(m_first, false))
      return;
    auto& o = out->messages;
    opened |= lane->gate.before();
    const auto rings = [this] { return lane->cut == lane_cut::input && opened; };
    // The lane rang until now, and was told not to.
    if(!lane->gate.before() && !rings() && !held.empty())
    {
      held.release(o, 0);
      held.clear();
    }
    at_each restart{lane->restarts, [&](int64_t sample) {
      held.release(o, sample);
      held.clear();
      opened = false;
    }};

    with_changes(
        lane->gate, in[1]->messages, true,
        [&](const step_gate::change& c) {
      restart(c.sample);
      opened |= c.on;
      if(!c.on && !rings())
      {
        held.release(o, c.sample);
        held.clear();
      }
    },
        [&](const libremidi::ump& m, bool on) {
      restart(m.timestamp);
      const note_message n{m};
      const bool stops = n.ends();
      const bool ends = stops && n.held(held);
      if(!on && !rings() && !ends)
        return;
      // Of one that started before the lane was heard
      if(stops && !ends && lane->cut == lane_cut::output)
        return;
      held.track(m);
      o.push_back(m);
    });
    restart(never);

    if(routing->parallel)
      return sides.leave();
    const std::size_t wet = o.size();
    const bool replaces = lane->replaces(midi_port::which);
    with_changes(
        lane->gate, in[0]->messages, false,
        [&](const step_gate::change& c) {
      if(!c.on)
        notes.cut();
    },
        [&](const libremidi::ump& m, bool on) {
      if(notes.route(m, on && replaces) & midi_lane_route::to_dry)
        o.push_back(m);
    });
    sides.merge(o, wet);
  }

  std::shared_ptr<effect_lane> lane;
  std::shared_ptr<effect_routing> routing;
  midi_lane_route notes;
  midi_group_tracker held;
  two_streams sides;
  bool opened{};
};

struct midi_output
{
  void run(
      const midi_messages& dry, const midi_messages& lanes, midi_messages& o,
      const effect_routing& routing) noexcept
  {
    o = lanes;
    sort_messages(o, 1);
    const std::size_t wet = drop_silences(o, o.size(), dry);
    with_changes(routing.any[midi_port::which], dry, false, [](const auto&) {
    }, [&](const libremidi::ump& m, bool on) {
      const bool goes_on
          = (notes.route(m, on) & midi_lane_route::to_dry) || is_silence(m);
      // What was heard until now still ends.
      const note_message n{m};
      const bool ends = n.ends() ? n.held(heard) : is_silence(m);
      if(!goes_on || (!routing.passes_input() && !ends))
        return;
      heard.track(m);
      o.push_back(m);
    });
    sides.merge(o, wet);
  }

  midi_lane_route notes;
  midi_group_tracker heard;
  two_streams sides;
};

/// Values ///
class value_feed final : public feed_ports<value_inlet, value_outlet>
{
public:
  using feed_ports::feed_ports;
  void start() noexcept override
  {
    last.valid = false;
    always = false;
  }

  void run(const token_request&, exec_state_facade) noexcept override
  {
    if(!std::exchange(m_first, false))
      return;
    const auto& changes = lane->gate.changes();
    const bool was_always = std::exchange(always, lane->cut == lane_cut::output);
    bool on = lane->gate.before() || always;
    if(always && !was_always && !lane->gate.before() && last.valid)
      out->write_value(last.value, 0);
    std::size_t next = 0;
    at_each restart{lane->restarts, [&](int64_t) { last.valid = false; }};
    // The lane starts from where the values are.
    const auto apply = [&](const step_gate::change& c, bool same_sample) {
      restart(c.sample);
      if(always || on == c.on)
        return;
      on = c.on;
      if(on && last.valid && !same_sample)
        out->write_value(last.value, c.sample);
    };
    for(auto& v : in[0]->get_data())
    {
      for(; next < changes.size() && changes[next].sample <= v.timestamp; next++)
        apply(changes[next], changes[next].sample == v.timestamp);
      restart(v.timestamp);
      last.set(v.value);
      if(on)
        out->write_value(std::move(v.value), v.timestamp);
    }
    for(; next < changes.size(); next++)
      apply(changes[next], false);
    restart(never);
  }

  last_value last;
  bool always{};
};

//! The value of the lane or the one that comes to it, one at a time: a value
//! does not ring. The same in parallel, where the lowest open lane then wins.
class value_mix final : public effect_node_ports<value_inlet, value_outlet, 2>
{
public:
  explicit value_mix(std::shared_ptr<effect_lane> l)
      : lane{std::move(l)}
  {
  }
  std::string label() const noexcept override { return "effect_mix"; }
  void start() noexcept override
  {
    last[0].valid = false;
    last[1].valid = false;
  }

  void run(const token_request&, exec_state_facade) noexcept override
  {
    if(!std::exchange(m_first, false))
      return;
    const std::array data{&in[0]->get_data(), &in[1]->get_data()};
    std::array<std::size_t, 2> next{};
    std::array<std::size_t, 2> restarted{};
    const auto start_at = [&](int side, int64_t sample) {
      const auto& at = lane->restarts;
      for(auto& i = restarted[side]; i < at.size() && sample >= at[i]; i++)
        last[side].valid = false;
    };
    // What one of the sides has up to a sample; written if it is the one heard.
    const auto advance = [&](int side, int64_t to, bool heard) {
      auto& i = next[side];
      bool any = false;
      for(; i < data[side]->size() && (*data[side])[i].timestamp < to; i++)
      {
        auto& v = (*data[side])[i];
        start_at(side, v.timestamp);
        last[side].set(v.value);
        if(heard)
          out->write_value(std::move(v.value), v.timestamp);
        any = true;
      }
      start_at(side, to);
      return any;
    };

    bool on = lane->gate.before();
    for(const auto& c : lane->gate.changes())
    {
      if(c.on == on)
        continue;
      advance(0, c.sample, !on);
      advance(1, c.sample, on);
      on = c.on;
      const int side = on ? 1 : 0;
      const bool there = next[side] < data[side]->size()
                         && (*data[side])[next[side]].timestamp == c.sample;
      if(!there && last[side].valid)
        out->write_value(last[side].value, c.sample);
    }
    advance(0, never, !on);
    advance(1, never, on);
  }

  std::shared_ptr<effect_lane> lane;
  std::array<last_value, 2> last;
};

struct value_output
{
  void run(value_port& lanes, value_port& o, const effect_routing& routing) noexcept
  {
    auto& values = lanes.get_data();
    if(!routing.passes_input())
      ossia::remove_erase_if(values, [&](const auto& v) {
        return !routing.any[value_port::which].on_at(v.timestamp);
      });
    std::swap(values, o.get_data());
  }
};

/// All of them ///
class effect_output final : public effect_node
{
public:
  effect_output(std::shared_ptr<effect_routing> r, nodes::graphics_forward* g)
      : routing{std::move(r)}
      , graphics{g}
  {
    for(auto side : {&dry, &lanes})
      for(int kind = 0; kind < effect_kinds; kind++)
        m_inlets.push_back(((*side)[kind] = make_inlet(kind)).get());
    for(int kind = 0; kind < effect_kinds; kind++)
      m_outlets.push_back((out[kind] = make_outlet(kind)).get());
  }
  std::string label() const noexcept override { return "effect_output"; }
  void start() noexcept override
  {
    audio.ramp.start();
    midi.notes.clear();
    midi.heard.clear();
    midi.sides.start();
  }
  void prepare(const execution_state& st) noexcept override
  {
    audio.env.resize(st.bufferSize);
    audio.gain.resize(st.bufferSize);
    for(auto v : {&routing->input, &routing->dry_left})
      v->resize(st.bufferSize);
  }

  void run(const token_request& tk, exec_state_facade st) noexcept override
  {
    audio.run(
        port<audio_port>(dry), port<audio_port>(lanes), port<audio_port>(out), *routing,
        tk, st);
    if(!std::exchange(m_first, false))
      return;
    midi.run(
        port<midi_port>(dry).messages, port<midi_port>(lanes).messages,
        port<midi_port>(out).messages, *routing);
    value_output{}.run(port<value_port>(lanes), port<value_port>(out), *routing);
    forward_rendered();
  }

  void run_pass_through(
      const token_request&, bypass_route, exec_state_facade) noexcept override
  {
    forward_rendered();
  }

  const inlet* forwarded_inlet(const outlet& o) const noexcept override
  {
    const int kind = int(o.which());
    return is_rendered(kind) ? lanes[kind].get() : nullptr;
  }

private:
  template <typename T>
  static T& port(const auto& ports) noexcept
  {
    return ports[T::which]->template cast<T>();
  }

  void forward_rendered() noexcept
  {
    if(graphics)
      nodes::forward_addresses(*this, *graphics);
  }

  const std::shared_ptr<effect_routing> routing;
  nodes::graphics_forward* const graphics{};
  std::array<std::unique_ptr<inlet>, effect_kinds> dry, lanes;
  std::array<std::unique_ptr<outlet>, effect_kinds> out;
  audio_output audio;
  midi_output midi;
};
}

uint8_t midi_lane_route::route(const libremidi::ump& m, bool on) noexcept
{
  const note_message n{m};
  switch(n.kind)
  {
    case note_message::other:
      break;
    case note_message::start:
    case note_message::pedal_down:
      stopped.forget(n.key());
      (on ? lane : dry).track(m);
      break;
    case note_message::stop:
    case note_message::pedal_up: {
      const uint8_t to
          = (n.held(lane) ? to_lane : nowhere) | (n.held(dry) ? to_dry : nowhere);
      lane.track(m);
      dry.track(m);
      if(to != nowhere)
        return to;
      if(n.held(stopped))
      {
        stopped.forget(n.key());
        return nowhere;
      }
      break;
    }
  }
  return on ? to_lane : to_dry;
}

void midi_lane_route::cut() noexcept
{
  stopped.merge(lane);
  lane.clear();
}

//! What is rendered is so whether the lane is open or not.
class rendered_feed final : public effect_node
{
public:
  explicit rendered_feed(int kind)
      : in{make_inlet(kind)}
      , out{make_outlet(kind)}
  {
    m_inlets.push_back(in.get());
    m_outlets.push_back(out.get());
  }
  std::string label() const noexcept override { return "effect_feed"; }
  void run(const token_request&, exec_state_facade) noexcept override { }
  const inlet* forwarded_inlet(const outlet& o) const noexcept override
  {
    return &o == out.get() ? in.get() : nullptr;
  }

  const std::unique_ptr<inlet> in;
  const std::unique_ptr<outlet> out;
};

std::shared_ptr<effect_node> make_effect_events(std::shared_ptr<effect_lane> lane)
{
  return std::make_shared<lane_events>(std::move(lane));
}

std::shared_ptr<effect_node> make_effect_level(std::shared_ptr<effect_lane> lane)
{
  return std::make_shared<lane_level>(std::move(lane));
}

std::shared_ptr<effect_node> make_effect_feed(int kind, std::shared_ptr<effect_lane> lane)
{
  switch(kind)
  {
    case audio_port::which:
      return std::make_shared<audio_feed>(std::move(lane));
    case midi_port::which:
      return std::make_shared<midi_feed>(std::move(lane));
    case value_port::which:
      return std::make_shared<value_feed>(std::move(lane));
    case texture_port::which:
    case geometry_port::which:
      return std::make_shared<rendered_feed>(kind);
    default:
      return {};
  }
}

std::shared_ptr<effect_node> make_effect_mix(
    int kind, std::shared_ptr<effect_lane> lane, std::shared_ptr<effect_routing> routing)
{
  switch(kind)
  {
    case audio_port::which:
      return std::make_shared<audio_mix>(std::move(lane), std::move(routing));
    case midi_port::which:
      return std::make_shared<midi_mix>(std::move(lane), std::move(routing));
    case value_port::which:
      return std::make_shared<value_mix>(std::move(lane));
    default:
      return {};
  }
}

std::shared_ptr<effect_node> make_effect_output(
    std::shared_ptr<effect_routing> routing, nodes::graphics_forward* graphics)
{
  return std::make_shared<effect_output>(std::move(routing), graphics);
}

//! Calls f(from, outlet, to, inlet) for each cable, always in the same order; the
//! ports are null for a mere dependency.
template <typename F>
static void for_each_cable(const effect_chain& chain, F&& f)
{
  const auto cable = [&](const node_ptr& from, outlet_ptr out, const node_ptr& to,
                         inlet_ptr in) {
    if(from && out && to && in)
      f(from, out, to, in);
  };

  for(const auto& l : chain.lanes)
  {
    if(!l.event_node)
      continue;
    f(chain.grid, outlet_ptr{}, l.event_node, inlet_ptr{});
    for(int i = 0; i < lane_event_count; i++)
      cable(
          l.event_node, l.event_node->root_outputs()[i], l.events[i].first,
          l.events[i].second);
  }

  for(const auto& l : chain.lanes)
  {
    if(!l.level_node)
      continue;
    f(chain.grid, outlet_ptr{}, l.level_node, inlet_ptr{});
    cable(l.level.first, l.level.second, l.level_node, l.level_node->root_inputs()[0]);
    for(const auto& s : l.signals)
      if(s.mix)
        f(l.level_node, outlet_ptr{}, s.mix, inlet_ptr{});
  }

  for(int kind = 0; kind < effect_kinds; kind++)
  {
    // Each lane adds itself to those before, or takes over from them.
    const bool one_at_a_time = kind == value_port::which || is_rendered(kind);
    const bool summed = chain.parallel && !one_at_a_time;
    const bool one_stream = kind != midi_port::which;
    const std::pair<const node_ptr&, outlet_ptr> input{
        chain.grid, chain.grid->root_outputs()[kind]};
    const auto dry = chain.output->root_inputs()[kind];
    const auto lanes = chain.output->root_inputs()[effect_kinds + kind];

    static const node_ptr none;
    const node_ptr* node = one_stream ? &chain.grid : &none;
    outlet_ptr out = one_stream ? input.second : outlet_ptr{};
    for(const auto& l : chain.lanes)
    {
      const auto& s = l.signals[kind];
      if(s.feed)
      {
        cable(
            chain.parallel && one_stream ? chain.grid : *node,
            chain.parallel && one_stream ? input.second : out, s.feed,
            s.feed->root_inputs()[0]);
        if(!one_stream)
          cable(chain.grid, input.second, s.feed, s.feed->root_inputs()[1]);
        cable(s.feed, s.feed->root_outputs()[0], s.in_node, s.in);
      }
      if(!s.mix)
        continue;
      // In parallel too: the lane needs the dry signal for its own mix.
      cable(
          summed && one_stream ? chain.grid : *node,
          summed && one_stream ? input.second : out, s.mix, s.mix->root_inputs()[0]);
      cable(s.out_node, s.out, s.mix, s.mix->root_inputs()[1]);
      cable(s.more_node, s.more, s.mix, s.mix->root_inputs()[1]);
      if(summed)
      {
        cable(s.mix, s.mix->root_outputs()[0], chain.output, lanes);
      }
      else
      {
        node = &s.mix;
        out = s.mix->root_outputs()[0];
      }
    }

    if(!(chain.outputs >> kind & 1))
      continue;
    if(const auto& end = chain.ends[kind])
    {
      cable(chain.grid, input.second, end, end->root_inputs()[0]);
      cable(*node, out, end, end->root_inputs()[1]);
      node = &end;
      out = end->root_outputs()[0];
    }
    if(!summed)
      cable(*node, out, chain.output, lanes);
    if(!one_at_a_time || chain.direct)
      cable(chain.grid, input.second, chain.output, dry);
  }
}

midi_merge_rooms make_merge_rooms(const effect_chain& chain)
{
  midi_merge_rooms rooms;
  for_each_cable(
      chain, [&](const node_ptr&, outlet_ptr, const node_ptr&, inlet_ptr in) {
    rooms.add_cable(in);
  });
  rooms.make();
  return rooms;
}

void connect(
    graph_interface& g, const effect_chain& chain, std::vector<edge_ptr>& edges,
    std::vector<edge_ptr>& previous)
{
  for(const auto& l : chain.lanes)
  {
    l.state->hears = 0;
    l.state->gives = 0;
    l.state->levelled = bool(l.level_node);
    for(int kind = 0; kind < effect_kinds; kind++)
    {
      l.state->hears |= uint8_t(bool(l.signals[kind].feed)) << kind;
      l.state->gives |= uint8_t(bool(l.signals[kind].mix)) << kind;
    }
  }

  // Those that go away do so first: with them, the new ones could make a loop.
  const std::size_t first = edges.size();
  std::size_t next = 0;
  for_each_cable(chain, [&](const node_ptr& from, outlet_ptr out, const node_ptr& to,
                            inlet_ptr in) {
    // Both are in the same order: it is most often the one after the last one.
    const std::size_t n = previous.size();
    for(std::size_t i = 0; i < n; i++)
    {
      auto& e = previous[(next + i) % n];
      // One whose port or node went away was cleared along with it.
      if(e && e->out_node && e->out_node == from && e->in_node == to && e->out == out
         && e->in == in)
      {
        next = (next + i + 1) % n;
        edges.push_back(std::move(e));
        return;
      }
    }
    edges.emplace_back();
  });
  disconnect(g, previous);

  std::size_t i = first;
  for_each_cable(chain, [&](const node_ptr& from, outlet_ptr out, const node_ptr& to,
                            inlet_ptr in) {
    auto& e = edges[i++];
    if(e)
      return;
    e = g.allocate_edge(
        out ? connection{immediate_glutton_connection{}}
            : connection{dependency_connection{}},
        out, in, from, to);
    g.connect(e);
  });
}

void disconnect(graph_interface& g, std::vector<edge_ptr>& edges)
{
  for(auto& e : edges)
    if(e)
      g.disconnect(e);
  edges.clear();
}
}
