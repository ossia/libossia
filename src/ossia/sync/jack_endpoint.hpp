#pragma once
#include <ossia/detail/config.hpp>

#if defined(OSSIA_ENABLE_JACK) && __has_include(<jack/jack.h>) && !defined(__EMSCRIPTEN__)
#define OSSIA_SYNC_JACK 1
#include <ossia/sync/endpoint.hpp>

#include <memory>

namespace ossia
{
struct jack_client;
}

namespace ossia::sync
{
/**
 * The JACK transport: followed as a clock, or led by a timeline (score
 * starts, stops and locates it).
 */
class OSSIA_EXPORT jack_endpoint final : public endpoint
{
public:
  jack_endpoint(std::shared_ptr<ossia::jack_client> client, bool receive, bool send);
  ~jack_endpoint() override;

  bool uses_audio() const noexcept override { return m_receive; }
  void audio_in(const ossia::audio_tick_state& st, const tick_info& tick) noexcept override;
  void
  transport(const tick_info& tick, transport_event ev, const timeline_state& at) noexcept override;

private:
  std::shared_ptr<ossia::jack_client> m_client;
  bool m_receive{};
  bool m_send{};
};
}
#endif
