#include <ossia/detail/config.hpp>

#include <ossia/audio/dummy_protocol.hpp>

#include <catch2/catch_test_macros.hpp>

TEST_CASE("The dummy engine reports its rate and buffer size", "[audio][engine]")
{
  ossia::dummy_engine dummy{48000, 256};
  const ossia::audio_engine& engine = dummy;
  CHECK(engine.effective_sample_rate == 48000);
  CHECK(engine.effective_buffer_size == 256);
}
