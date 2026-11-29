#pragma once
#include <ossia/sync/endpoint.hpp>
#include <ossia/sync/midi_clock.hpp>
#include <ossia/sync/midi_clock_engine.hpp>
#include <ossia/sync/mtc.hpp>

#include <functional>
#include <memory>
#include <mutex>
#include <span>

namespace ossia::net::midi
{
class midi_protocol;
}

namespace ossia::sync
{
struct midi_endpoint_options
{
  bool mtc_in{};
  bool mtc_out{};
  bool clock_in{};
  bool clock_out{};
  bool mmc_in{};
  bool mmc_out{};
  bool msc_in{};
  bool msc_out{};
  //! The MMC / MSC device this endpoint is, and sends to; 0x7F: all
  uint8_t device_id{0x7F};
  //! The MSC command format sent, and accepted besides All-types
  uint8_t msc_command_format{0x7F};
  frame_rate mtc_rate{frame_rate::fps_25};
  //! Added to the timeline's position when sending MTC
  double mtc_offset{};
  //! Without input for this long, the source is not running
  double timeout{0.25};
};

/**
 * MTC, MIDI clock, MMC and MSC through a MIDI device. Receives on the MIDI
 * thread through the protocol's system message listeners.
 */
class OSSIA_EXPORT midi_endpoint final : public endpoint
{
public:
  using sink = std::function<void(std::span<const uint8_t>)>;

  midi_endpoint(ossia::net::midi::midi_protocol& proto, midi_endpoint_options opts);
  //! Without a device: what it sends goes to out.
  midi_endpoint(sink out, midi_endpoint_options opts);
  ~midi_endpoint() override;

  const midi_endpoint_options& options() const noexcept { return m_opts; }

  //! The device's thread: a system message came in.
  void receive(std::span<const uint8_t> bytes, int64_t host_ns) noexcept;

  void send(
      const tick_info& tick, const timeline_state& before,
      const timeline_state& after) noexcept override;
  void transport(
      const tick_info& tick, transport_event ev, const timeline_state& at) noexcept override;
  bool send_command(const addressed_message& m) noexcept override;

private:
  struct listener;
  bool accepts(uint8_t device) const noexcept;
  void write(std::span<const uint8_t> bytes) noexcept;
  void write_mtc_position(const timeline_state& at) noexcept;
  void write_song_position(const timeline_state& at) noexcept;
  void publish_mtc(int64_t host_ns, bool running) noexcept;
  void publish_clock(int64_t host_ns) noexcept;

  midi_endpoint_options m_opts;
  ossia::net::midi::midi_protocol* m_proto{};
  sink m_sink;
  std::shared_ptr<listener> m_listener;
  std::mutex m_write_mutex;

  // Sending: the audio thread. Its time is the timeline's quarters
  midi_clock::timeline_clock m_tx_clock;

  // Receiving: the device's thread only
  mtc_decoder m_mtc;
  midi_clock_decoder m_clock;
  int64_t m_last_qf_ns{};
  //! The speed of the running code, from the positions it completes
  double m_mtc_speed{1.};
  double m_mtc_prev_position{};
  int64_t m_mtc_prev_ns{};
  bool m_mtc_speed_valid{};
};
}
