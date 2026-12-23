#include "endpoint.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace ossia::sync
{
endpoint::~endpoint() = default;

void endpoint::send(const tick_info&, const timeline_state&, const timeline_state&) noexcept
{
}

void endpoint::transport(const tick_info&, transport_event, const timeline_state&) noexcept
{
}

bool endpoint::send_command(const addressed_message&) noexcept
{
  return false;
}

int64_t host_now_ns() noexcept
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
void endpoint::audio_in(const ossia::audio_tick_state&, const tick_info&) noexcept { }

void endpoint::audio_out(const ossia::audio_tick_state&, const tick_info&) noexcept { }

namespace
{
void tell(
    endpoint& ep, const tick_info& tick, transport_event ev, const timeline_state& at) noexcept
{
  if(!ep.take_echo(ev, tick.host_ns))
    ep.transport(tick, ev, at);
}
}

void lead_tick(
    endpoint& ep, lead_state& st, const timeline_state& now, const tick_info& tick,
    double speed) noexcept
{
  const double dt = tick.rate > 0. ? tick.frames / tick.rate : 0.;
  if(!st.started)
  {
    st.started = true;
    tell(ep, tick, transport_event::started, now);
  }
  else
  {
    const double expected = st.last.seconds + dt * speed;
    const bool jumped = std::abs(now.seconds - expected) > std::max(0.05, 2. * dt);
    if(jumped)
      tell(ep, tick, transport_event::located, now);
    else if(now.running != st.last.running)
      tell(ep, tick, now.running ? transport_event::started : transport_event::stopped, now);
    else
      ep.send(tick, st.last, now);
  }
  st.last = now;
}

void lead_stop(endpoint& ep, lead_state& st, const tick_info& tick) noexcept
{
  if(!st.started)
    return;
  auto at = st.last;
  at.running = false;
  tell(ep, tick, transport_event::stopped, at);
  st = {};
}
}
