#include "hub.hpp"

#include <ossia/detail/flicks.hpp>
#include <ossia/editor/scenario/time_interval.hpp>

#include <cmath>

namespace ossia::sync
{
timeline_state read_timeline(const ossia::time_interval& itv) noexcept
{
  const auto info = itv.current_transport_info();
  timeline_state s;
  s.running = itv.get_internal_speed() * itv.drive_speed() != 0.;
  s.seconds = itv.physical_seconds(itv.get_date());
  s.quarters = info.musical_end_position;
  s.tempo = info.current_tempo > 0. ? info.current_tempo : 120.;
  s.signature = info.signature;
  return s;
}

hub::hub()
{
  m_bindings.reserve(max_bindings);
}

hub::~hub() = default;

void hub::add(std::shared_ptr<binding> b) noexcept
{
  if(!b || !b->interval || !b->ep)
    return;
  if(m_bindings.size() >= max_bindings)
  {
    b->status->state.store(chase_state::refused, std::memory_order_relaxed);
    return;
  }
  b->following = false;
  b->lead = {};
  b->shared_tempo = 0.;
  b->shared_start = false;
  m_bindings.push_back(std::move(b));
}

void hub::finish(binding& b) noexcept
{
  if(b.following)
  {
    b.follow.detach(*b.interval);
    b.following = false;
  }
  switch(b.role)
  {
    case binding_role::follow:
      break;
    case binding_role::lead:
      lead_stop(*b.ep, b.lead, tick_info{host_now_ns()});
      break;
    case binding_role::peer:
      if(b.shared_start)
        b.ep->share_running(tick_info{host_now_ns()}, false);
      break;
  }
}

void hub::remove(const binding* b) noexcept
{
  for(auto it = m_bindings.begin(); it != m_bindings.end(); ++it)
  {
    if(it->get() == b)
    {
      finish(**it);
      m_bindings.erase(it);
      return;
    }
  }
}

void hub::clear() noexcept
{
  for(auto& b : m_bindings)
    finish(*b);
  m_bindings.clear();
}

bool hub::driven_by_other(const binding& b) const noexcept
{
  for(const auto& other : m_bindings)
    if(other.get() != &b && other->following && other->interval == b.interval)
      return true;
  return false;
}

void hub::start_tick(const tick_info& tick) noexcept
{
  for(auto& bp : m_bindings)
  {
    auto& b = *bp;
    auto& itv = *b.interval;
    if(b.role == binding_role::lead)
    {
      if(b.following)
      {
        b.follow.detach(itv);
        b.following = false;
      }
      continue;
    }
    if(!b.following)
    {
      if(driven_by_other(b))
      {
        itv.note_drive_conflict();
        b.status->state.store(chase_state::conflict, std::memory_order_relaxed);
        continue;
      }
      b.follow.attach(itv);
      b.following = true;
    }
    b.follow.options = b.options;
    const auto state = b.follow.update(itv, b.ep->source(), tick);
    b.status->state.store(state, std::memory_order_relaxed);
    b.status->error.store(float(b.follow.error()), std::memory_order_relaxed);
    b.status->speed.store(float(b.follow.speed()), std::memory_order_relaxed);
  }
}

void hub::end_tick(const tick_info& tick) noexcept
{
  for(auto& bp : m_bindings)
  {
    auto& b = *bp;
    if(b.role == binding_role::peer)
    {
      const double own = own_tempo(*b.interval);
      if(!b.shared_start)
      {
        b.shared_start = true;
        b.shared_tempo = own;
        b.ep->share_running(tick, true);
      }
      else if(std::abs(own - b.shared_tempo) > 0.01)
      {
        b.shared_tempo = own;
        b.ep->share_tempo(tick, own);
      }
      continue;
    }
    if(b.role != binding_role::lead)
      continue;
    lead_tick(
        *b.ep, b.lead, read_timeline(*b.interval), tick,
        b.interval->get_internal_speed() * b.interval->drive_speed());
    b.status->state.store(chase_state::locked, std::memory_order_relaxed);
  }
}
}
