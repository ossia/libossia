#include <ossia/dataflow/audio_stretch_mode.hpp>

#include "include_catch.hpp"

TEST_CASE("Imported stretch modes require their playback backend", "[audio][stretch]")
{
  using mode = ossia::audio_stretch_mode;
  using ossia::effective_stretch_mode;
  CHECK(effective_stretch_mode(mode::None) == mode::None);

  for(auto requested : {mode::RubberBandStandard, mode::RubberBandPercussive,
                        mode::RubberBandStandardHQ, mode::RubberBandPercussiveHQ})
  {
    CAPTURE(static_cast<int>(requested));
#if defined(OSSIA_ENABLE_RUBBERBAND)
    CHECK(effective_stretch_mode(requested) == requested);
#else
    CHECK(effective_stretch_mode(requested) == mode::None);
#endif
  }

  for(auto requested : {mode::Repitch, mode::RepitchMediumQ, mode::RepitchFastestQ})
  {
    CAPTURE(static_cast<int>(requested));
#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
    CHECK(effective_stretch_mode(requested) == requested);
#else
    CHECK(effective_stretch_mode(requested) == mode::None);
#endif
  }
}
