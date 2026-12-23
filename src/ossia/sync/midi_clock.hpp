#pragma once
#include <ossia_export.h>

#include <array>
#include <cmath>
#include <cstdint>

namespace ossia::sync
{
inline constexpr uint8_t midi_clock_tick = 0xF8;
inline constexpr uint8_t midi_start = 0xFA;
inline constexpr uint8_t midi_continue = 0xFB;
inline constexpr uint8_t midi_stop = 0xFC;
inline constexpr uint8_t midi_song_position = 0xF2;
inline constexpr int midi_clock_ppq = 24;

//! F2 lsb msb, the position in sixteenths, rounded down.
OSSIA_EXPORT std::array<uint8_t, 3> song_position_pointer(double quarters) noexcept;

//! The quarter position a Song Position Pointer's two data bytes give.
inline double song_position_quarters(uint8_t lsb, uint8_t msb) noexcept
{
  return ((int(msb & 0x7F) << 7) | (lsb & 0x7F)) / 4.;
}

/**
 * Follows a MIDI clock: tempo from the tick intervals, position from Song
 * Position Pointer and the ticks counted since, transport from Start, Stop and
 * Continue. Times are in seconds, from any monotonic clock.
 */
class OSSIA_EXPORT midi_clock_decoder
{
public:
  void tick(double seconds) noexcept;
  void start() noexcept;
  void stop() noexcept;
  void resume() noexcept;
  void song_position(double quarters) noexcept;

  //! Feeds any real-time or SPP message. True if it was one of them.
  bool message(const uint8_t* bytes, int size, double seconds) noexcept;

  double tempo() const noexcept { return m_tempo; }
  double quarters() const noexcept { return m_quarters + m_ticks / double(midi_clock_ppq); }
  bool playing() const noexcept { return m_playing; }
  //! Enough ticks came for the tempo to mean something
  bool locked() const noexcept { return m_intervals >= midi_clock_ppq; }
  double last_tick() const noexcept { return m_last_tick; }

  //! The tempo until ticks give one
  void set_tempo(double bpm) noexcept { m_tempo = bpm; }

  //! The low-pass applied to the tempo, 0 (frozen) to 1 (raw).
  double smoothing{0.1};
  //! The tempo is that of the mean of the last `window` tick intervals, 1 to
  //! max_window
  int window{1};
  //! The first interval after a gap gives the tempo at once, unfiltered
  bool snap_first{true};

  static constexpr int max_window = midi_clock_ppq;

private:
  double m_tempo{120.};
  std::array<double, max_window> m_window{};
  int m_window_size{};
  int m_window_head{};
  double m_quarters{};
  int64_t m_ticks{};
  double m_last_tick{-1.};
  int m_intervals{};
  bool m_playing{};
  bool m_skip_first{};
};

}
