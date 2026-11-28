#pragma once
#include <ossia/detail/config.hpp>
#if defined(OSSIA_PROTOCOL_ARTNET)
#include <ossia/network/common/raw_listener.hpp>
#include <ossia/network/sockets/udp_socket.hpp>

#include <mutex>
#include <span>
#include <ossia/protocols/artnet/dmx_protocol_base.hpp>

using artnet_node = void*;

namespace ossia::net
{
struct dmx_config;
class OSSIA_EXPORT artnet_protocol final : public dmx_output_protocol_base
{
public:
  artnet_protocol(
      ossia::net::network_context_ptr, const dmx_config& conf,
      const ossia::net::outbound_socket_configuration& socket);
  ~artnet_protocol();

  void set_device(ossia::net::device_base& dev) override;

  //! Sends a whole Art-Net packet (timecode, trigger). Real-time safe: when the
  //! DMX timer is writing, the packet is dropped instead of waited for.
  bool try_send_raw(std::span<const uint8_t> packet) noexcept;

private:
  void update_function();

  ossia::net::udp_send_socket m_socket;
  std::mutex m_send_mutex;
};

class OSSIA_EXPORT artnet_input_protocol final : public dmx_input_protocol_base
{
public:
  artnet_input_protocol(
      ossia::net::network_context_ptr, const dmx_config& conf,
      const ossia::net::inbound_socket_configuration& socket);
  ~artnet_input_protocol();

  void set_device(ossia::net::device_base& dev) override;

  //! The packets that are not ArtDmx, on the socket's thread
  ossia::net::raw_listener_set listeners;

private:
  void stop() override;
  void apply_channel_map(const channel_map& map) override;

  ossia::net::udp_receive_socket m_socket;
};
}

#endif
