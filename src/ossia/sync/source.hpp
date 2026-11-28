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
 * One writer, any number of readers, none of which waits: readers retry while
 * the writer is in the middle of an update.
 */
template <typename T>
class seqlock
{
  static_assert(std::is_trivially_copyable_v<T>);

public:
  void store(const T& v) noexcept
  {
    const auto s = m_seq.load(std::memory_order_relaxed);
    m_seq.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(m_data, &v, sizeof(T));
    std::atomic_thread_fence(std::memory_order_release);
    m_seq.store(s + 2, std::memory_order_relaxed);
  }

  T load() const noexcept
  {
    T res;
    for(;;)
    {
      const auto s0 = m_seq.load(std::memory_order_acquire);
      if(s0 & 1)
        continue;
      std::memcpy(&res, m_data, sizeof(T));
      std::atomic_thread_fence(std::memory_order_acquire);
      if(m_seq.load(std::memory_order_relaxed) == s0)
        return res;
    }
  }

private:
  std::atomic<uint32_t> m_seq{};
  alignas(T) unsigned char m_data[sizeof(T)]{};
};
}
