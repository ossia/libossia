#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/nodes/timed_messages.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/editor/state/detail/state_flatten_visitor.hpp>
#include <ossia/editor/state/message.hpp>
#include <ossia/editor/state/state.hpp>
#include <ossia/network/value/value_conversion.hpp>

#include <algorithm>
#include <cmath>

namespace ossia
{
timed_message_list::timed_message_list() = default;
timed_message_list::~timed_message_list() = default;

timed_message_list::timed_message_list(
    std::vector<target> targets, std::vector<event> events,
    std::shared_ptr<const ossia::execution_state> st,
    std::shared_ptr<shown_targets> shown)
    : m_targets{std::move(targets)}
    , m_state{std::move(st)}
    , m_shown{std::move(shown)}
    , m_has_direct{ossia::any_of(m_targets, [](const target& t) { return t.direct(); })}
    , m_has_unmuted{ossia::any_of(m_targets, [](const target& t) { return t.unmuted; })}
{
  const std::size_t target_count = m_targets.size();
  ossia::remove_erase_if(events, [=](const event& e) {
    return e.target >= target_count || !e.value.valid();
  });
  std::stable_sort(
      events.begin(), events.end(),
      [](const event& a, const event& b) { return a.date.impl < b.date.impl; });

  const std::size_t count = events.size();
  m_dates.reserve(count);
  m_target.reserve(count);
  m_previous.reserve(count);
  m_values.reserve(count);

  std::vector<uint32_t> last(target_count, none);
  m_of_target_start.assign(target_count + 1, 0);
  for(uint32_t i = 0; i < count; i++)
  {
    event& e = events[i];
    m_dates.push_back(e.date.impl);
    m_target.push_back(e.target);
    m_values.push_back(std::move(e.value));
    m_previous.push_back(last[e.target]);
    if(is_impulse(i))
      continue;
    last[e.target] = i;
    m_of_target_start[e.target + 1]++;
  }

  for(std::size_t t = 0; t < target_count; t++)
    m_of_target_start[t + 1] += m_of_target_start[t];
  std::vector<uint32_t> next(m_of_target_start.begin(), m_of_target_start.end() - 1);
  m_of_target.resize(m_of_target_start.back());
  for(uint32_t i = 0; i < count; i++)
    if(!is_impulse(i))
      m_of_target[next[m_target[i]]++] = i;

  m_chased.reserve(target_count);

  m_held.resize(target_count);
  for(uint32_t i = 0; i < count; i++)
  {
    const target& t = m_targets[m_target[i]];
    if(!t.scenes || t.kind != message_kind::state)
      continue;
    auto& asked = m_asked.emplace_back();
    asked.event = i;
    asked.request.kind = t.request;
    asked.request.source = ossia::scene_source::state;
    if(t.request == ossia::scene_request::launch)
      asked.request.scene = ossia::convert<int>(m_values[i]);
  }
}

uint32_t timed_message_list::first_at(ossia::time_value date) const noexcept
{
  return std::lower_bound(m_dates.begin(), m_dates.end(), date.impl) - m_dates.begin();
}

std::optional<uint32_t>
timed_message_list::last_before(uint32_t target, ossia::time_value date) const noexcept
{
  const auto begin = m_of_target.begin() + m_of_target_start[target];
  const auto end = m_of_target.begin() + m_of_target_start[target + 1];
  const auto next = std::lower_bound(begin, end, first_at(date));
  if(next == begin)
    return std::nullopt;
  return *(next - 1);
}

void timed_message_list::send(uint32_t event) const
{
  try
  {
    ossia::push_message(m_targets[m_target[event]].destination, m_values[event]);
  }
  catch(const std::exception& e)
  {
    ossia::logger().error("A message could not be sent: {}", e.what());
  }
  note(event);
}

//! f(event to send, event at whose date it is sent)
template <typename F>
void timed_message_list::walk(ossia::time_value from, ossia::time_value to, F f) const
{
  if(from.impl <= to.impl)
  {
    const uint32_t end = first_at(to);
    for(uint32_t i = first_at(from); i < end; i++)
      f(i, i);
    return;
  }

  const uint32_t begin = first_at(to);
  for(uint32_t i = first_at(from); i-- > begin;)
  {
    if(m_targets[m_target[i]].kind == message_kind::event || is_impulse(i))
      f(i, i);
    else if(const uint32_t before = m_previous[i]; before != none && before < begin)
      f(before, i);
  }
}

void timed_message_list::play(ossia::time_value from, ossia::time_value to) const
{
  walk(from, to, [this](uint32_t event, uint32_t) {
    if(!m_targets[m_target[event]].direct())
      send(event);
  });
}

void timed_message_list::write(
    const target& t, const ossia::value& v, int32_t sample) const noexcept
{
  if(t.scenes)
  {
    ossia::scene_request r;
    r.kind = t.request;
    r.source = ossia::scene_source::state;
    r.sample = sample;
    if(r.kind == ossia::scene_request::launch)
      r.scene = ossia::convert<int>(v);
    t.scenes->request(r);
  }
  else if(t.other)
  {
    t.other->write(v, sample);
  }
  else if(m_state && t.inlet.write(v, sample, *m_state) && m_shown)
  {
    const auto i = &t - m_targets.data();
    if(ossia::valid_index(i, m_shown->targets))
      m_shown->targets[i].store(true, std::memory_order_release);
    show();
  }
}

void timed_message_list::show() const noexcept
{
  if(m_shown->notify && !m_shown->waiting.exchange(true, std::memory_order_acq_rel))
    m_shown->notify();
}

void timed_message_list::note(uint32_t event) const noexcept
{
  if(!m_shown)
    return;
  if(const uint32_t t = m_target[event]; ossia::valid_index(t, m_shown->sent))
    m_shown->sent[t].store(event + 1, std::memory_order_release);
  show();
}

void timed_message_list::play_direct(
    const ossia::token_request& req, bool seek, std::optional<loop_range> loop,
    bool sought)
{
  const int32_t start = std::max(req.start_sample, 0);
  if(seek)
  {
    find_chased(req.prev_date, req.date, loop, sought);
    for(const uint32_t i : m_chased)
      if(const auto& t = m_targets[m_target[i]]; t.inlet.inlet)
      {
        write(t, m_values[i], start);
        note(i);
      }
  }

  const double span = (req.date - req.prev_date).impl;
  const double ratio
      = span != 0. && req.length_sample > 0 ? req.length_sample / span : 0.;
  walk(req.prev_date, req.date, [&](uint32_t event, uint32_t at) {
    if(const auto& t = m_targets[m_target[event]]; t.direct())
    {
      write(
          t, m_values[event],
          start + int32_t(std::llround((m_dates[at] - req.prev_date.impl) * ratio)));
      note(event);
    }
  });
}

void timed_message_list::send_unmuted(
    const ossia::token_request& req, std::optional<loop_range> loop)
{
  if(!std::exchange(m_has_unmuted, false))
    return;
  find_chased(req.prev_date, req.date, loop, false, true);
  for(const uint32_t i : m_chased)
  {
    const target& t = m_targets[m_target[i]];
    if(!t.direct())
    {
      send(i);
    }
    else if(t.inlet.inlet)
    {
      write(t, m_values[i], std::max(req.start_sample, 0));
      note(i);
    }
  }
}

void timed_message_list::send_held(
    const ossia::seek_value& v, int32_t sample, ossia::state* into)
{
  const auto& self = *static_cast<const timed_message_list*>(v.owner);
  const auto& value = *static_cast<const ossia::value*>(v.item);
  const uint32_t event = &value - self.m_values.data();
  const target& t = self.m_targets[self.m_target[event]];
  if(t.inlet.inlet)
    self.write(t, value, sample);
  else if(into)
    merge_flatten_and_filter(
        *into, ossia::message{t.destination, value, t.destination.unit});
  else
    return self.send(event);
  self.note(event);
}

void timed_message_list::begin_seek() noexcept
{
  for(auto& v : m_held)
    if(v.status != ossia::seek_value::listed)
      v.status = ossia::seek_value::unused;
}

void timed_message_list::send_held_before_tick()
{
  m_chased.clear();
  for(std::size_t i = 0; i < m_held.size(); i++)
  {
    auto& v = m_held[i];
    if(m_targets[i].direct() || v.status != ossia::seek_value::kept || !v.by_owner
       || !v.before_tick)
      continue;
    v.status = ossia::seek_value::dropped;
    m_chased.push_back(static_cast<const ossia::value*>(v.item) - m_values.data());
  }
  std::sort(m_chased.begin(), m_chased.end(), [this](uint32_t a, uint32_t b) {
    return m_held[m_target[a]].when < m_held[m_target[b]].when;
  });
  for(const uint32_t event : m_chased)
    send(event);
}

void timed_message_list::held(
    const ossia::seek_frame& pass, ossia::time_value from, uint64_t node,
    bool by_node) noexcept
{
  const auto order = [&](uint32_t event) {
    auto when = pass.order_of(std::max(ossia::time_value{m_dates[event]}, from));
    when.node = node;
    when.by_node |= by_node;
    when.at_end = pass.ended && !pass.running && m_dates[event] == pass.date.impl;
    when.index = event;
    return when;
  };

  for(uint32_t i = 0; i < m_targets.size(); i++)
  {
    const target& t = m_targets[i];
    if(t.kind != message_kind::state || t.scenes || t.other)
      continue;
    // What is at the position itself is about to be played
    auto event = pass.running || pass.ended ? last_before(i, pass.date + 1_tv)
                                            : std::nullopt;
    if(!event || m_dates[*event] < pass.date.impl)
      event = last_before(i, pass.date);
    if(event && pass.wrapped && m_dates[*event] < from.impl)
      event.reset();
    auto& v = m_held[i];
    if(!event)
    {
      if(v.status != ossia::seek_value::listed)
        v.status = ossia::seek_value::unused;
      continue;
    }

    if(!ossia::seek_scope::add(v, order(*event)))
      continue;
    v.target = t.seek_target();
    v.part = &t.destination;
    v.partial = !t.inlet.inlet && !t.destination.index.empty();
    v.owner = this;
    v.item = &m_values[*event];
    v.send = send_held;
    v.by_owner = pass.by_owner;
  }

  for(auto& asked : m_asked)
  {
    if(m_dates[asked.event] >= pass.date.impl + pass.ended)
      break;
    asked.seek.clock = m_targets[m_target[asked.event]].scenes.get();
    asked.seek.request = &asked.request;
    ossia::seek_scope::add(asked.seek, order(asked.event));
  }
}

void timed_message_list::find_chased(
    ossia::time_value date, ossia::time_value to,
    std::optional<loop_range> loop, bool sought, bool only_unmuted)
{
  const uint32_t bound = first_at(date);
  const bool plays_date = to.impl > date.impl;

  m_chased.clear();
  for(std::size_t t = 0; t < m_targets.size(); t++)
  {
    if(m_targets[t].kind != message_kind::state
       || (only_unmuted && !m_targets[t].unmuted))
      continue;
    const auto& held = m_held[t];
    const bool kept = sought && held.status == ossia::seek_value::kept;
    if(sought && (held.status == ossia::seek_value::dropped || (kept && !held.by_owner)))
      continue;
    const auto begin = m_of_target.begin() + m_of_target_start[t];
    const auto end = m_of_target.begin() + m_of_target_start[t + 1];
    const auto next = std::lower_bound(begin, end, bound);
    // What is before the loop is older than what an earlier pass set
    const bool in_pass
        = next != begin && (!loop || m_dates[*(next - 1)] >= loop->begin.impl);
    if(!in_pass && !loop && !kept)
      continue;
    if(plays_date && next != end && m_dates[*next] == date.impl)
      continue;
    if(kept)
      m_chased.push_back(static_cast<const ossia::value*>(held.item) - m_values.data());
    else if(in_pass)
      m_chased.push_back(*(next - 1));
    else if(const auto e = last_before(t, loop->end))
      m_chased.push_back(*e);
  }

  std::sort(m_chased.begin(), m_chased.end());
  // Those of the previous pass, at `date` or after it, came first
  std::rotate(
      m_chased.begin(), std::lower_bound(m_chased.begin(), m_chased.end(), bound),
      m_chased.end());
}

void timed_message_list::chase(
    ossia::time_value date, ossia::time_value to,
    std::optional<loop_range> loop, bool sought)
{
  find_chased(date, to, loop, sought);
  for(const uint32_t i : m_chased)
    if(!m_targets[m_target[i]].direct())
      send(i);
}

namespace nodes
{
timed_messages::timed_messages() = default;
timed_messages::~timed_messages() = default;

std::string timed_messages::label() const noexcept
{
  return "messages";
}

bool timed_messages::request(
    const ossia::token_request& req, bool seek,
    std::optional<timed_message_list::loop_range> loop, bool sought) noexcept
{
  if(requested_tokens.empty())
  {
    m_loop.reset();
    m_sought.reset();
  }
  ossia::token_request tk = req;
  tk.discontinuity
      = seek
        && (requested_tokens.empty() || requested_tokens.back().date != req.prev_date);
  if(tk.discontinuity && loop)
    m_loop = loop;
  if(tk.discontinuity && sought)
    m_sought = tk.prev_date;
  graph_node::request(tk);
  return tk.discontinuity;
}

void timed_messages::run(const ossia::token_request& t, ossia::exec_state_facade) noexcept
{
  if(!m_messages)
    return;
  if(t.discontinuity)
    m_messages->chase(
        t.prev_date, t.date, std::exchange(m_loop, std::nullopt),
        m_sought == t.prev_date);
  m_messages->play(t.prev_date, t.date);
}
}

timed_messages_process::timed_messages_process(std::shared_ptr<nodes::timed_messages> n)
{
  node = std::move(n);
}

timed_messages_process::~timed_messages_process() = default;

void timed_messages_process::state(const ossia::token_request& tok)
{
  if(auto* list = messages();
     list && unmuted() && !bypassed() && m_sends == seek_sends::nothing)
  {
    auto at = tok;
    at.prev_date = m_start_offset
                   + (m_loops && m_loop_duration > 0_tv
                          ? time_value{tok.prev_date.impl % m_loop_duration.impl}
                          : tok.prev_date);
    at.date = at.prev_date + (tok.date - tok.prev_date);
    list->send_unmuted(at, loop_before(tok.prev_date));
  }
  else if(list && m_sends != seek_sends::nothing)
  {
    list->forget_unmuted();
  }
  if(m_sends != seek_sends::nothing)
    m_loop = loop_before(tok.prev_date);
  looping_process::state(tok);
}

std::optional<timed_message_list::loop_range>
timed_messages_process::loop_before(ossia::time_value date) const noexcept
{
  if(!m_loops || m_loop_duration <= 0_tv || date < m_loop_duration)
    return std::nullopt;
  return timed_message_list::loop_range{
      m_start_offset, m_start_offset + m_loop_duration};
}

void timed_messages_process::state_impl(const ossia::token_request& req)
{
  const auto sends = std::exchange(m_sends, seek_sends::nothing);
  const bool sought = sends == seek_sends::kept;
  const auto loop = std::exchange(m_loop, std::nullopt);
  // Else what it was asked before in this tick comes first
  const bool first = node->requested_tokens.empty();
  const bool jumps = static_cast<nodes::timed_messages&>(*node).request(
      req, sends != seek_sends::nothing, loop, sought);
  auto* const list = messages();
  if(!list || node->state() != node_state::active)
    return;
  if(jumps && sought && first)
    list->send_held_before_tick();
  if(list->has_direct())
    list->play_direct(req, jumps, loop, sought);
}

void timed_messages_process::jump(ossia::time_value date, bool by_offset)
{
  if(!unmuted() || bypassed())
    return;
  m_sends = seek_scope::sends(date, by_offset);
  if(!seek_scope::collects())
    return;
  if(auto* list = messages())
    list->begin_seek();
  held(seek_scope::at(date));
}

void timed_messages_process::offset_impl(ossia::time_value date)
{
  jump(date, true);
}

void timed_messages_process::transport_impl(ossia::time_value date)
{
  jump(date, false);
}

void timed_messages_process::end_reached(
    const ossia::token_request& at, ossia::time_value end)
{
  if(m_loops)
    return;
  if(m_sends != seek_sends::nothing && end != at.date)
    state(at);
  auto req = at;
  req.prev_date = m_start_offset + end;
  req.date = req.prev_date + 1_tv;
  state_impl(req);
}

void timed_messages_process::held(const ossia::seek_frame& f)
{
  // It played when the pass it is in started: it sent what this one starts with,
  // also what is from an earlier pass of its own loop.
  const bool played
      = f.running || f.age < f.limit || (f.only_values && f.age == f.limit);
  if(auto* list = messages())
    for_each_pass(
        {this, node->graph_order}, f, m_loops, m_start_offset, m_loop_duration,
        [&](const seek_frame& pass, time_value from) {
      list->held(pass, from, node->graph_order, played);
    });
}

void timed_messages_process::start()
{
  m_sends = seek_sends::latest;
}

void timed_messages_process::mute_impl(bool muted)
{
  if(std::exchange(m_was_muted, muted) && !muted)
    m_sends = seek_sends::latest;
}

void timed_messages_process::bypass_impl(bool bypassed)
{
  if(std::exchange(m_was_bypassed, bypassed) && !bypassed)
    m_sends = seek_sends::latest;
}
}
