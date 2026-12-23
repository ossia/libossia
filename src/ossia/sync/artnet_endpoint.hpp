#pragma once
#include <ossia/sync/artnet_sync.hpp>
#include <ossia/sync/endpoint.hpp>

#include <functional>
#include <memory>
#include <span>

namespace ossia::net
{
class artnet_protocol;
class artnet_input_protocol;
}

namespace ossia::sync
{
struct artnet_endpoint_options
{
  bool timecode_in{};
  bool timecode_out{};
  bool trigger_in{};
  bool trigger_out{};
  frame_rate rate{frame_rate::fps_25};
  //! Added to the timeline's position when sending
  double offset{};
  uint8_t stream_id{};
  uint16_t oem{artnet_oem_generic};
};

//! ArtTimeCode and ArtTrigger through an Art-Net device.
class OSSIA_EXPORT artnet_endpoint final : public endpoint
{
public:
  using sink = std::function<void(std::span<const uint8_t>)>;

  artnet_endpoint(
      ossia::net::artnet_input_protocol* in, ossia::net::artnet_protocol* out,
      artnet_endpoint_options opts);
  artnet_endpoint(sink out, artnet_endpoint_options opts);
  ~artnet_endpoint() override;

  //! The socket's thread: an Art-Net packet that is not ArtDmx came in.
  void receive(std::span<const uint8_t> packet, int64_t host_ns) noexcept;

  void send(
      const tick_info& tick, const timeline_state& before,
      const timeline_state& after) noexcept override;
  void transport(
      const tick_info& tick, transport_event ev, const timeline_state& at) noexcept override;
  bool send_command(const addressed_message& m) noexcept override;

private:
  struct listener;
  void write(std::span<const uint8_t> packet) noexcept;
  void write_frame(double seconds) noexcept;

  artnet_endpoint_options m_opts;
  ossia::net::artnet_input_protocol* m_in{};
  ossia::net::artnet_protocol* m_out{};
  sink m_sink;
  std::shared_ptr<listener> m_listener;

  // Receiving: the socket's thread only
  int64_t m_last_frame{-1};
  speed_estimator m_speed;
};
}
