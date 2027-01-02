// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/editor/scenario/time_process.hpp>

namespace ossia
{
time_process::~time_process() = default;

// The process is about to play from somewhere else: what its node holds from
// where it was is not going to be stopped by what comes next.
static void release_notes_on_jump(time_process& p)
{
#if defined(OSSIA_SCENARIO_DATAFLOW)
  if(p.node)
    p.node->request_note_release();
#endif
}

void time_process::offset(time_value date)
{
  m_reached = time_value{};
  // TODO looping
  offset_impl(date);
  release_notes_on_jump(*this);
}

void time_process::offset(time_value date, const tick_transport_info& info)
{
  m_reached = time_value{};
  offset_impl(date, info);
  release_notes_on_jump(*this);
}

void time_process::loop_to(time_value date)
{
  transport(date);
}

void time_process::transport(time_value date)
{
  m_reached = time_value{};
  transport_impl(date, ossia::tick_transport_info{});
  release_notes_on_jump(*this);
}

void time_process::transport(time_value date, const tick_transport_info& info)
{
  m_reached = time_value{};
  transport_impl(date, info);
  release_notes_on_jump(*this);
}

std::optional<token_request>
time_process::held_at_loop_end(const token_request& tok) noexcept
{
  if(tok.date != tok.prev_date)
  {
    m_reached = tok.date > tok.prev_date ? tok.date : time_value{};
    return {};
  }
  if(!m_loops || m_loop_duration <= 0_tv || tok.date <= 0_tv || tok.date != m_reached
     || tok.date.impl % m_loop_duration.impl != 0)
    return {};

  token_request held = tok;
  held.date = m_start_offset + m_loop_duration - 1_tv;
  held.prev_date = held.date;
  return held;
}

void time_process::start() { }

void time_process::stop() { }

void time_process::pause() { }

void time_process::resume() { }

void time_process::mute(bool m)
{
  m_self_muted = m;
  const bool muted = m_self_muted || m_parent_muted;
  m_unmuted = !muted;
#if defined(OSSIA_SCENARIO_DATAFLOW)
  if(node)
    node->set_mute(muted);
#endif
  mute_impl(muted);
}

void time_process::mute_from_parent(bool m)
{
  m_parent_muted = m;
  mute(m_self_muted);
}

bool time_process::unmuted() const
{
  return m_unmuted;
}

void time_process::enable(bool m)
{
  m_enabled = m;
}

bool time_process::enabled() const
{
  return m_enabled;
}

void time_process::set_loops(bool b)
{
  m_loops = b;
}

void time_process::set_start_offset(time_value v)
{
  m_start_offset = v;
}

void time_process::set_loop_duration(time_value v)
{
  m_loop_duration = v;
}

void time_process::mute_impl(bool) { }

#if defined(OSSIA_SCENARIO_DATAFLOW)
void time_process::bypass(bool b, bypass_route route)
{
  m_self_bypassed = b;
  m_bypass_route = route;
  apply_bypass();
}

void time_process::bypass_from_parent(bool b)
{
  if(b == m_parent_bypassed)
    return;
  m_parent_bypassed = b;
  apply_bypass();
}

void time_process::apply_bypass()
{
  if(node)
    apply_bypass_to(*node);
  bypass_impl(bypassed());
}

void time_process::apply_state(ossia::graph_node& n) const noexcept
{
  n.set_mute(!m_unmuted);
  apply_bypass_to(n);
}

void time_process::apply_bypass_to(ossia::graph_node& n) const noexcept
{
  if(m_parent_bypassed)
    n.set_bypass(true);
  else
    n.set_bypass(m_self_bypassed && !m_node_forwards, m_bypass_route);
}

void time_process::bypass_impl(bool) { }
#endif
}
