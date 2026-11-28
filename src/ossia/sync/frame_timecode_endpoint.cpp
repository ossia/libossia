#include "frame_timecode_endpoint.hpp"

#include <cmath>

namespace ossia::sync
{
void frame_timecode_endpoint::received(const smpte_time& t, int64_t host_ns) noexcept
{
  const int64_t frame = to_frame_count(t);
  const bool running = m_last_frame >= 0 && frame == m_last_frame + 1;
  m_last_frame = frame;

  source_sample s;
  s.valid = true;
  s.running = running;
  s.domain = time_domain::seconds;
  s.rate = t.rate;
  s.position = to_seconds(t) + 1. / exact_fps(t.rate);
  s.host_ns = host_ns;
  publish(s);
}

std::optional<smpte_time>
frame_timecode_endpoint::label_at(int64_t host_ns, frame_rate rate) const noexcept
{
  const auto p = m_lead.load();
  if(!p.running)
    return std::nullopt;
  const double seconds = p.seconds + double(host_ns - p.host_ns) * 1e-9
                         + m_offset.load(std::memory_order_relaxed);
  const double fps = exact_fps(rate);
  const auto frames = int64_t(std::floor(std::max(seconds, 0.) * fps + 1e-6));
  return from_frame_count(frames, rate);
}

void frame_timecode_endpoint::lead(const tick_info& tick, const timeline_state& s) noexcept
{
  const int64_t end
      = tick.host_ns + (tick.rate > 0. ? int64_t(tick.frames / tick.rate * 1e9) : 0);
  m_lead.store({s.running, s.seconds, end});
}

void frame_timecode_endpoint::send(
    const tick_info& tick, const timeline_state&, const timeline_state& after) noexcept
{
  lead(tick, after);
}

void frame_timecode_endpoint::transport(
    const tick_info& tick, transport_event ev, const timeline_state& at) noexcept
{
  auto s = at;
  if(ev == transport_event::stopped)
    s.running = false;
  lead(tick, s);
}
}
