#pragma once
#include <ossia/sync/endpoint.hpp>

#include <atomic>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace ossia
{
class audio_bridge;
}

namespace ossia::sync
{
//! An audio channel a peer of the Link session announces
struct link_channel
{
  //! Stable for the life of the channel
  std::string id;
  std::string name;
  std::string peer;
};

/**
 * The Ableton Link session of this process: there is one per process, as a
 * process is one peer.
 */
class OSSIA_EXPORT link_session
{
public:
  //! The session, enabled while someone holds it
  static std::shared_ptr<link_session> instance();
  ~link_session();

  // Any thread but the audio one
  double tempo() const noexcept;
  void set_tempo(double bpm) noexcept;
  bool playing() const noexcept;
  //! At `at_host_ns` (steady_clock), or now
  void set_playing(bool, int64_t at_host_ns = 0) noexcept;
  std::size_t peers() const noexcept;
  double beat(double quantum) const noexcept;
  double phase(double quantum) const noexcept;
  void set_start_stop_sync(bool) noexcept;

  //! Link resets a session it just joined: what is committed before is lost
  bool settled() const noexcept;

  void enable_audio(bool) noexcept;
  //! The channels of the other peers
  std::vector<link_channel> channels() const;
  //! Any thread: whether the channels changed since the last call
  bool take_channels_changed() noexcept;

  struct impl;
  std::unique_ptr<impl> m_impl;

private:
  link_session();
};

struct link_options
{
  bool receive{};
  bool send{};
  double quantum{4.};
  //! What the audio interface adds, that the driver does not report
  double latency_ms{};
};

/**
 * Link as a musical clock: its beats and tempo are followed in phase (within
 * a quantum); a leading timeline sets its tempo and its phase, and starts and
 * stops it when start/stop sync is on.
 */
class OSSIA_EXPORT link_endpoint final : public endpoint
{
public:
  link_endpoint(std::shared_ptr<link_session> session, const link_options& opts);
  ~link_endpoint() override;

  bool uses_audio() const noexcept override { return true; }
  void audio_in(const ossia::audio_tick_state& st, const tick_info& tick) noexcept override;

  void send(
      const tick_info& tick, const timeline_state& before,
      const timeline_state& after) noexcept override;
  void transport(
      const tick_info& tick, transport_event ev, const timeline_state& at) noexcept override;

  int64_t take_scheduled_start() noexcept override;
  bool carries_transport() const noexcept override;
  void share_tempo(const tick_info& tick, double bpm) noexcept override;
  void share_running(const tick_info& tick, bool running) noexcept override;

  const std::shared_ptr<link_session>& session() const noexcept { return m_session; }

private:
  std::shared_ptr<link_session> m_session;
  link_options m_opts;
  // Audio thread
  bool m_was_playing{};
  int64_t m_link_offset_us{};
  int64_t m_last_tempo_ns{};
  bool m_resend{};
  std::atomic<int64_t> m_scheduled{};
};

/**
 * A peer's Link Audio channel into the engine: the Link thread writes it in a
 * bridge, at the peer's rate, that the engine reads at its own.
 */
class OSSIA_EXPORT link_audio_receiver
{
public:
  //! `beat_delay_ms` > 0: each buffer is heard that long after its beat time
  //! in this session, rather than as soon as it arrives
  link_audio_receiver(
      std::shared_ptr<link_session> session, const std::string& channel_id,
      double engine_rate, int engine_max_block, double beat_delay_ms = 0.,
      double quantum = 4.);
  ~link_audio_receiver();

  //! Null when the channel does not exist
  const std::shared_ptr<audio_bridge>& bridge() const noexcept;
  //! Buffers that never came
  uint64_t lost() const noexcept;

  struct impl;
  std::unique_ptr<impl> m_impl;
};

/**
 * Engine audio to a Link Audio channel of this peer.
 */
class OSSIA_EXPORT link_audio_sender
{
public:
  link_audio_sender(
      std::shared_ptr<link_session> session, const std::string& name, int channels,
      int max_frames);
  ~link_audio_sender();

  //! Audio thread: the frames the engine just played; 1 or 2 channels
  //! `latency`: how long from now the first frame is heard
  void send(
      std::span<float* const> channels, int frames, double rate, double quantum,
      double latency = 0.) noexcept;

  struct impl;
  std::unique_ptr<impl> m_impl;
};
}
