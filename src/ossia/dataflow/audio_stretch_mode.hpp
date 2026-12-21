#pragma once
#include <ossia/detail/config.hpp>

#include <cstdint>

namespace ossia
{
//! Without it, material has to reach the graph at the graph's own rate.
#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
inline constexpr bool graph_resampling = true;
#else
inline constexpr bool graph_resampling = false;
#endif

enum audio_stretch_mode : int8_t
{
  None,
  RubberBandStandard,
  RubberBandPercussive,
  Repitch,
  RubberBandStandardHQ,
  RubberBandPercussiveHQ,
  RepitchMediumQ,
  RepitchFastestQ,
};

//! Resolve tempo stretching independently of any graph sample-rate conversion.
[[nodiscard]] constexpr audio_stretch_mode
effective_stretch_mode(audio_stretch_mode mode) noexcept
{
  switch(mode)
  {
#if defined(OSSIA_ENABLE_RUBBERBAND)
    case RubberBandStandard:
    case RubberBandPercussive:
    case RubberBandStandardHQ:
    case RubberBandPercussiveHQ:
      return mode;
#endif
#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
    case Repitch:
    case RepitchMediumQ:
    case RepitchFastestQ:
      return mode;
#endif
    default:
      return None;
  }
}
}
