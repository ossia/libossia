#pragma once
#include <ossia_export.h>

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ossia::sync
{

enum class frame_rate : uint8_t
{
  fps_23_976,
  fps_24,
  fps_25,
  fps_29_97,
  fps_29_97df,
  fps_30,
  fps_48,
  fps_50,
  fps_59_94,
  fps_59_94df,
  fps_60,
};

constexpr int nominal_fps(frame_rate r) noexcept
{
  switch(r)
  {
    case frame_rate::fps_23_976:
    case frame_rate::fps_24:
      return 24;
    case frame_rate::fps_25:
      return 25;
    case frame_rate::fps_29_97:
    case frame_rate::fps_29_97df:
    case frame_rate::fps_30:
      return 30;
    case frame_rate::fps_48:
      return 48;
    case frame_rate::fps_50:
      return 50;
    case frame_rate::fps_59_94:
    case frame_rate::fps_59_94df:
    case frame_rate::fps_60:
      return 60;
  }
  return 30;
}

constexpr bool is_drop_frame(frame_rate r) noexcept
{
  return r == frame_rate::fps_29_97df || r == frame_rate::fps_59_94df;
}

constexpr bool is_pulled_down(frame_rate r) noexcept
{
  return r == frame_rate::fps_23_976 || r == frame_rate::fps_29_97
         || r == frame_rate::fps_29_97df || r == frame_rate::fps_59_94
         || r == frame_rate::fps_59_94df;
}

constexpr double exact_fps(frame_rate r) noexcept
{
  return is_pulled_down(r) ? nominal_fps(r) * 1000. / 1001. : double(nominal_fps(r));
}

//! Frame numbers dropped at the start of each minute that is not a tenth one
constexpr int dropped_frames(frame_rate r) noexcept
{
  return is_drop_frame(r) ? nominal_fps(r) / 15 : 0;
}

struct smpte_time
{
  int hours{};
  int minutes{};
  int seconds{};
  int frames{};
  int subframes{}; //!< 1/100 of a frame
  frame_rate rate{frame_rate::fps_30};

  auto operator<=>(const smpte_time&) const = default;
};

//! Frames elapsed since 00:00:00:00, drop-frame aware.
OSSIA_EXPORT int64_t to_frame_count(const smpte_time& t) noexcept;

//! The timecode of a frame count, wrapping at 24 hours.
OSSIA_EXPORT smpte_time from_frame_count(int64_t frames, frame_rate r) noexcept;

OSSIA_EXPORT double to_seconds(const smpte_time& t) noexcept;
OSSIA_EXPORT smpte_time from_seconds(double seconds, frame_rate r) noexcept;

//! A frame number that a drop-frame rate skips moves to the next valid one.
OSSIA_EXPORT smpte_time normalized(smpte_time t) noexcept;

//! "hh:mm:ss:ff", or "hh:mm:ss;ff" for a drop-frame rate.
OSSIA_EXPORT std::string to_string(const smpte_time& t);
//! "hh:mm:ss:ff" into `buf`, ';' before the frames when drop-frame; returns its length
OSSIA_EXPORT int to_chars(const smpte_time& t, char (&buf)[32]) noexcept;
OSSIA_EXPORT std::optional<smpte_time> parse_smpte(std::string_view str, frame_rate r);
//! "23.976", "24", "25", "29.97", "29.97df", "30", ...
OSSIA_EXPORT std::string_view rate_name(frame_rate r) noexcept;

//! The 2-bit rate code of MTC, of the MIDI Show Control standard time and of
//! ArtTimeCode. Only 24, 25, 29.97 drop-frame and 30 exist there.
//! The SMPTE 12M time address that LTC, VITC and RP188 carry, as two words:
//! frames and seconds in `lo`, minutes and hours in `hi`, in BCD, and the
//! drop-frame flag in bit 10 of `lo`. Above 30 frames a second the frame field
//! counts pairs of frames.
struct smpte12m_words
{
  uint32_t lo{};
  uint32_t hi{};
};
OSSIA_EXPORT smpte12m_words to_smpte12m(const smpte_time& t) noexcept;
//! The non-drop rate closest to `fps` frames a second
OSSIA_EXPORT frame_rate nearest_frame_rate(double fps) noexcept;
//! `video` is the rate of what carries it; drop-frame if it says so
OSSIA_EXPORT smpte_time from_smpte12m(smpte12m_words w, frame_rate video) noexcept;

OSSIA_EXPORT std::optional<int> mtc_rate_code(frame_rate r) noexcept;
OSSIA_EXPORT frame_rate rate_from_mtc_code(int code) noexcept;

}
