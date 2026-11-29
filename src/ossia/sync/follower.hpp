#pragma once
#include <ossia/sync/endpoint.hpp>
#include <ossia/sync/source.hpp>
#include <ossia/sync/timecode_synchronizer.hpp>

#include <ossia_export.h>

namespace ossia
{
class time_interval;
}

namespace ossia::sync
{

enum class chase_state : uint8_t
{
  waiting,
  locked,
  freewheel,
  stopped,
  //! Another follower drives the interval
  conflict,
  //! The hub was full
  refused
};

struct follow_options
{
  //! Added to the source's position, in its unit
  double offset{};
  //! A source silent for this long is not used
  double stale_after{0.25};
  timecode_synchronizer::options sync;
};

/**
 * Makes an interval follow a clock source through a timecode_synchronizer:
 * the source is read at the tick's host time and given to the synchronizer in
 * real seconds (or in seconds at the interval's own tempo for a musical
 * source); its speed becomes the interval's real rate and its jumps the
 * interval's locates.
 *
 * Audio thread, once per tick, before the interval is ticked.
 */
class OSSIA_EXPORT follower
{
public:
  follow_options options;

  follower();

  void attach(ossia::time_interval& itv) noexcept;
  void detach(ossia::time_interval& itv) noexcept;

  chase_state update(
      ossia::time_interval& itv, const source_sample& src, const tick_info& tick) noexcept;

  [[nodiscard]] double error() const noexcept { return m_sync.error(); }
  [[nodiscard]] double speed() const noexcept { return m_speed; }

private:
  chase_state update_locked(
      ossia::time_interval& itv, const source_sample& src, const tick_info& tick) noexcept;
  double local_position(const ossia::time_interval& itv, bool musical, double tempo) const noexcept;
  void locate(ossia::time_interval& itv, bool musical, double tempo, double position) noexcept;
  void apply_rate(ossia::time_interval& itv, double rate) noexcept;

  timecode_synchronizer m_sync;
  uint64_t m_relocations{};
  double m_prepared_rate{};
  double m_speed{};
};

//! The tempo an interval plays at by itself: its tempo curve, or the one it
//! inherits, without what a follower adds
OSSIA_EXPORT double own_tempo(const ossia::time_interval& itv) noexcept;

}
