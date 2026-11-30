#pragma once
#include <ossia/audio/audio_ring.hpp>
#include <ossia/audio/audio_tap.hpp>

#include <ossia_export.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>

namespace ossia
{

enum class audio_bridge_mode : uint8_t
{
  //! Adaptive resampling to a latency learned from the stream
  automatic,
  //! Adaptive resampling to a fixed latency
  fixed,
  //! Shared clocks: static rate conversion, resync on excursions
  locked,
  //! The writer waits for room; static rate conversion, no latency target
  back_pressure
};

enum class audio_bridge_quality : uint8_t
{
  linear,
  fastest,
  medium,
  best
};

struct audio_bridge_config
{
  audio_bridge_mode mode{audio_bridge_mode::automatic};
  double latency_ms{20.};
  double max_latency_ms{250.};
  audio_bridge_quality quality{audio_bridge_quality::fastest};
};

struct audio_bridge_stats
{
  std::atomic<float> latency_ms{};
  std::atomic<float> target_ms{};
  std::atomic<float> ratio_ppm{};
  std::atomic<uint32_t> underruns{};
  std::atomic<uint32_t> overruns{};
  std::atomic<uint32_t> resyncs{};
  std::atomic<bool> running{};
};

/**
 * Moves audio between two threads clocked independently.
 *
 * The writer pushes blocks of any size at its rate; the reader pulls exactly
 * the frames its clock asks for, at its rate. The reader resamples: the ratio
 * follows the rate difference and, in the adaptive modes, keeps the buffered
 * latency at its target, which cancels the drift between the two clocks.
 */
class OSSIA_EXPORT audio_bridge
{
public:
  audio_bridge();
  ~audio_bridge();
  audio_bridge(const audio_bridge&) = delete;
  audio_bridge& operator=(const audio_bridge&) = delete;

  //! Not real-time safe; neither side may be running.
  void prepare(
      int channels, double writer_rate, double reader_rate, int max_writer_block,
      int max_reader_block, const audio_bridge_config& conf);

  int channels() const noexcept { return m_ring.channels(); }
  double writer_rate() const noexcept
  {
    return m_writer_rate.load(std::memory_order_relaxed);
  }

  //! Any thread: the writer's stream changed rate. The reader follows from its
  //! next read.
  void set_writer_rate(double rate) noexcept
  {
    if(rate > 0.)
      m_writer_rate.store(rate, std::memory_order_relaxed);
  }
  double reader_rate() const noexcept { return m_reader_rate; }
  const audio_bridge_config& config() const noexcept { return m_conf; }
  const audio_bridge_stats& stats() const noexcept { return m_stats; }

  // Writer side. Returns the frames accepted.
  int write(std::span<const float* const> channels, int frames, int64_t host_ns = 0);
  int write(
      std::span<const double* const> channels, int frames, double gain,
      int64_t host_ns = 0);
  int write_interleaved(
      const float* data, int frames, int data_channels, int64_t host_ns = 0);
  int write_interleaved(
      const int16_t* data, int frames, int data_channels, int64_t host_ns = 0);

  //! Writer side: frames that can be written without dropping.
  int writable_frames() const noexcept;

  //! Reader side: frames written and not read yet.
  int readable_frames() const noexcept { return int(m_ring.available()); }

  //! Reader side: the reader's clock changed rate.
  void set_reader_rate(double rate) noexcept;

  //! Reader side: fills frames of every channel, silence if nothing is there.
  void read(std::span<float* const> out, int frames);
  //! Reader side, while nothing reads the bridge (the engine stopped): reads
  //! a block for the tap only
  void pump(int frames) noexcept;

  //! Reader side: drops what is buffered and waits for the target again.
  void reset();

  //! Reader side: current resampling ratio correction, for tests.
  double correction() const noexcept { return m_u; }
  double target_seconds() const noexcept { return m_target; }

  //! Any thread: the latency to hold from the next read on, within what the
  //! bridge was prepared for. Fixed and automatic modes.
  void request_target(double seconds) noexcept
  {
    m_requested_target.store(seconds, std::memory_order_relaxed);
  }
  double filtered_latency() const noexcept { return m_fill_avg; }

  //! Reader side: how long what is buffered lasts.
  double buffered_seconds() const noexcept;

  //! What reads the frames the engine reads from this bridge, or adds to
  //! those it writes. Engine thread for tap(), any thread for set_tap().
  audio_tap* tap() const noexcept { return m_tap.load(std::memory_order_acquire); }
  void set_tap(audio_tap* t) noexcept { m_tap.store(t, std::memory_order_release); }

private:
  struct resampler;

  void start_prefill() noexcept;
  void update_controller(double dt) noexcept;
  int produce(std::span<float* const> out, int frames) noexcept;
  void read_block(std::span<float* const> out, int frames);
  bool can_bypass() const noexcept;
  void note_writer_block(int frames) noexcept;
  void update_floor() noexcept;

  audio_ring m_ring;
  std::unique_ptr<resampler> m_src;
  audio_bridge_config m_conf;
  audio_bridge_stats m_stats;
  std::atomic<audio_tap*> m_tap{};

  std::atomic<double> m_writer_rate{48000.};
  double m_reader_writer_rate{48000.};
  double m_reader_rate{48000.};
  double m_nominal{1.};
  int m_max_reader_block{};
  std::vector<std::vector<float>> m_pump;
  std::atomic<int> m_max_writer_block{};

  // Reader state
  bool m_prefilling{true};
  bool m_fade_in{false};
  bool m_bypass{false};
  double m_target{};
  std::atomic<double> m_requested_target{-1.};
  //! The least latency the blocks seen on both sides need
  double m_floor{};
  int m_seen_reader_block{};
  int m_floor_writer_block{};
  int m_floor_reader_block{};
  double m_fill_avg{};
  bool m_fill_init{};
  double m_u{};
  double m_integral{};
  double m_since_event{};
  double m_window{};
  double m_window_min{};
};

}
