#pragma once
#include <ossia/sync/smpte.hpp>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace ossia::sync
{
enum class time_domain : uint8_t
{
  seconds,
  quarters
};

//! The speed of a clock that only sends where it is, from its last positions
struct speed_estimator
{
  double speed{1.};
  bool valid{};
  double last_position{};
  int64_t last_ns{};

  //! A position of the running clock at host_ns; the speed, or `fallback`
  //! until it is measured. A jump keeps the speed measured before it.
  double update(double position, int64_t host_ns, double fallback = 1.) noexcept
  {
    if(last_ns != 0)
    {
      const double dt = double(host_ns - last_ns) * 1e-9;
      const double dp = position - last_position;
      if(dt > 0. && dt < 0.5 && dp != 0. && dp > -1. && dp < 1.)
      {
        const double inst = dp / dt;
        if(valid && inst * speed < 0.)
          valid = false;
        speed = valid ? speed + 0.25 * (inst - speed) : inst;
        valid = true;
      }
    }
    last_position = position;
    last_ns = host_ns;
    return valid ? speed : fallback;
  }
  //! The next position starts a new measure; the speed is kept
  void restart() noexcept { last_ns = 0; }
  void reset() noexcept
  {
    valid = false;
    last_ns = 0;
  }
};

//! Where an external clock was at a moment of the host clock.
struct source_sample
{
  bool valid{};
  bool running{};
  time_domain domain{time_domain::seconds};
  frame_rate rate{frame_rate::fps_30};
  //! Seconds or quarter notes, at host_ns
  double position{};
  //! Quarter notes per minute, for musical sources
  double tempo{120.};
  //! Seconds of position per second while running; negative in reverse
  double speed{1.};
  //! steady_clock nanoseconds
  int64_t host_ns{};
  //! When positions this far apart are the same: a Link quantum. A follower
  //! then matches the phase, not the position.
  double wrap{};
  //! Its clock is the audio engine's (JACK): it is not chased, only located,
  //! to the sample
  bool engine_locked{};
  //! Its tempo or speed is exact, not estimated (Link): a change of it is
  //! followed at once, not smoothed
  bool exact_speed{};

  //! The position at another moment, if it keeps running at its rate.
  double position_at(int64_t ns) const noexcept
  {
    if(!running)
      return position;
    const double dt = double(ns - host_ns) * 1e-9;
    return domain == time_domain::seconds ? position + dt * speed
                                          : position + dt * tempo / 60.;
  }
};

/**
 * One writer, any number of readers, none of which waits: the writer fills the
 * slot readers are not on, then publishes it; a reader reads the last
 * published slot, and only retries if the writer published twice meanwhile.
 */
template <typename T>
class seqlock
{
  static_assert(std::is_trivially_copyable_v<T>);

public:
  void store(const T& v) noexcept
  {
    const auto i = 1u - m_latest.load(std::memory_order_relaxed);
    auto& sl = m_slots[i];
    const auto s = sl.seq.load(std::memory_order_relaxed);
    sl.seq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(sl.data, &v, sizeof(T));
    std::atomic_thread_fence(std::memory_order_release);
    sl.seq.store(s + 2, std::memory_order_relaxed);
    m_latest.store(i, std::memory_order_release);
  }

  T load() const noexcept
  {
    T res;
    for(int attempt = 0; attempt < max_attempts; attempt++)
    {
      const auto& sl = m_slots[m_latest.load(std::memory_order_acquire)];
      const auto s0 = sl.seq.load(std::memory_order_acquire);
      if(s0 & 1)
        continue;
      std::memcpy(&res, sl.data, sizeof(T));
      std::atomic_thread_fence(std::memory_order_acquire);
      if(sl.seq.load(std::memory_order_relaxed) == s0)
        return res;
    }
    return res;
  }

private:
  static constexpr int max_attempts = 16;
  struct slot
  {
    std::atomic<uint32_t> seq{};
    alignas(T) unsigned char data[sizeof(T)]{};
  };
  slot m_slots[2];
  std::atomic<uint32_t> m_latest{};
};
}
