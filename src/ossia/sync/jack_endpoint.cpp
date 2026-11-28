#include "jack_endpoint.hpp"

#if defined(OSSIA_SYNC_JACK)
#include <ossia/audio/jack_protocol.hpp>

#include <cmath>

namespace ossia::sync
{
jack_endpoint::jack_endpoint(
    std::shared_ptr<ossia::jack_client> client, bool receive, bool send)
    : m_client{std::move(client)}
    , m_receive{receive}
    , m_send{send}
{
}

jack_endpoint::~jack_endpoint() = default;

void jack_endpoint::audio_in(const ossia::audio_tick_state&, const tick_info& tick) noexcept
{
  if(!m_receive || !m_client || !m_client->client)
    return;
  jack_position_t pos{};
  const auto state = jack_transport_query(m_client->client, &pos);
  if(pos.frame_rate == 0)
    return;
  source_sample s;
  s.valid = true;
  s.running = state == JackTransportRolling;
  s.domain = time_domain::seconds;
  s.position = double(pos.frame) / double(pos.frame_rate);
  s.host_ns = tick.host_ns;
  s.engine_locked = true;
  if(pos.valid & JackPositionBBT)
    s.tempo = pos.beats_per_minute;
  publish(s);
}

void jack_endpoint::transport(
    const tick_info&, transport_event ev, const timeline_state& at) noexcept
{
  if(!m_send || !m_client || !m_client->client)
    return;
  auto c = m_client->client;
  const double rate = jack_get_sample_rate(c);
  const auto frame = jack_nframes_t(std::max(0., std::round(at.seconds * rate)));
  switch(ev)
  {
    case transport_event::started:
      jack_transport_locate(c, frame);
      jack_transport_start(c);
      break;
    case transport_event::located:
      jack_transport_locate(c, frame);
      break;
    case transport_event::stopped:
      jack_transport_stop(c);
      break;
  }
}
}
#endif
