#pragma once
#include <ossia/network/base/parameter_data.hpp>
#include <ossia/network/value/value.hpp>
#include <ossia/sync/endpoint.hpp>
#include <ossia/sync/osc_commands.hpp>
#include <ossia/sync/smpte.hpp>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace ossia::net
{
class device_base;
class parameter_base;
}

namespace ossia::sync
{
struct osc_endpoint_options
{
  bool receive{};
  bool send{};

  //! Cues and transport, in a namespace
  bool commands{};
  std::shared_ptr<const osc_commands> command_map;

  //! Where the timeline is: <prefix>/position, /smpte, /playing, /tempo
  bool position{};
  std::string prefix{"/score"};
  //! Messages a second
  double position_rate{30.};
  frame_rate rate{frame_rate::fps_25};
  //! Seconds added to the position sent
  double offset{};
};

/**
 * Sync over an OSC device: cues and transport in a namespace, or the position
 * of a timeline. What it receives comes from the device's messages; what it
 * sends goes out as the device's own messages.
 */
class OSSIA_EXPORT osc_endpoint final : public endpoint
{
public:
  osc_endpoint(ossia::net::device_base& dev, osc_endpoint_options opts);
  ~osc_endpoint() override;

  void detach() noexcept override;

  void send(
      const tick_info& tick, const timeline_state& before,
      const timeline_state& after) noexcept override;
  void
  transport(const tick_info& tick, transport_event ev, const timeline_state& at) noexcept override;
  bool send_command(const addressed_message& m) noexcept override;

  //! The device's thread: a message it received
  void receive(std::string_view address, const ossia::value& v, int64_t host_ns) noexcept;

private:
  void on_unhandled(std::string address, const ossia::value& v);
  void on_message(const ossia::net::parameter_base& p);
  void push(ossia::net::full_parameter_data&& d) noexcept;
  void send_position(const timeline_state& at) noexcept;

  std::atomic<ossia::net::device_base*> m_dev{};
  osc_endpoint_options m_opts;
  std::mutex m_receive_mutex;
  bool m_playing{};
  int64_t m_last_position_ns{};
};
}
