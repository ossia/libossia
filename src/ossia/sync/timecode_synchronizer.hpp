#pragma once
#include <ossia/detail/config.hpp>

#include <cstdint>
#include <optional>
#include <vector>

#include <ossia_export.h>

namespace ossia::sync
{

/**
 * Turns a timecode and a speed, or either, into a smooth speed with as few
 * position jumps as possible: small differences are corrected through the
 * speed, large ones by a jump. Without a usable input it can keep the last
 * speed for a while, stop at once, or keep it for good.
 *
 * The algorithm of score's Timecode Synchronizer process, which is a shell
 * over this class. Real-time safe once prepare() has been called.
 */
class OSSIA_EXPORT timecode_synchronizer
{
public:
  enum class sync_mode : uint8_t
  {
    both,
    speed,
    timecode
  };

  enum class no_sync : uint8_t
  {
    stall,
    zero,
    keep_speed
  };

  struct options
  {
    sync_mode mode{sync_mode::both};
    no_sync if_no_sync{no_sync::stall};
    double jump_threshold{1.0};
    double max_speed_correction{0.1};
    double correction_time_constant{1.0};
    double smoothing{0.95};
    double dead_reckoning_timeout{2.0};
    double estimation_window{0.1};
    double filter_strength{0.8};
    //! Once locked, correct only by jumps: the speed is the input's
    bool jam_sync{false};
    //! The input is a transport: it starts and stops at once, without the
    //! smoothing
    bool immediate_transport{false};
  };

  struct input
  {
    //! Seconds, or quarter notes for a musical source
    double timecode{};
    double speed{1.0};
    //! The Validity input
    bool valid{};
    //! In the Both mode, without a valid timecode, whether the speed alone is
    bool speed_valid{};
    //! The speed is exact: its changes apply at once, only corrections are
    //! smoothed
    bool exact_speed{};
  };

  struct output
  {
    double speed{1.0};
    //! Set when the position jumps: where to
    std::optional<double> timecode;
    double estimated_speed{1.0};
  };

  options opts;

  //! Sizes the timecode history for ticks of at least `min_frames` at `rate`
  void prepare(double rate, int min_frames = 16);

  output update(double delta_time, const input& in) noexcept;

  void reset() noexcept;

  //! Someone else moved the timeline: continue from there
  void resync(double position) noexcept;

  [[nodiscard]] double position() const noexcept { return m_current_position; }
  [[nodiscard]] bool initialized() const noexcept { return m_initialized; }
  [[nodiscard]] bool dead_reckoning() const noexcept { return m_in_dead_reckoning; }
  [[nodiscard]] double error() const noexcept { return m_position_error; }

private:
  struct entry
  {
    double timecode;
    double time;
  };

  void initialize(const input& in, output& out) noexcept;
  bool process_speed_only(const input& in) noexcept;
  bool process_timecode_only(const input& in, output& out) noexcept;
  bool process_timecode_and_speed(const input& in, output& out) noexcept;
  void process_invalid_input(double delta_time) noexcept;
  double estimate_speed_from_history() const noexcept;

  void history_push(entry e) noexcept;
  void history_pop_front() noexcept;
  [[nodiscard]] const entry& history_front() const noexcept { return m_history[m_head]; }
  [[nodiscard]] bool history_empty() const noexcept { return m_size == 0; }

  double m_current_position = 0.0;
  double m_current_speed = 1.0;
  double m_base_speed = 1.0;
  double m_target_speed = 1.0;
  double m_last_valid_input_time = 0.0;
  double m_position_error = 0.0;

  bool m_initialized = false;
  bool m_in_dead_reckoning = false;

  double m_system_time = 0.0;

  std::vector<entry> m_history;
  std::size_t m_head{};
  std::size_t m_size{};
  double m_last_timecode_value = 0.0;
  double m_last_timecode_time = 0.0;
  bool m_has_last_timecode = false;
  double m_derived_speed = 1.0;
};

}
