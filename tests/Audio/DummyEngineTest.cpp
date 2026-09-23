#include <ossia/detail/config.hpp>

#include <ossia/audio/dummy_protocol.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

TEST_CASE("The dummy engine reports its rate and buffer size", "[audio][engine]")
{
  ossia::dummy_engine dummy{48000, 256};
  const ossia::audio_engine& engine = dummy;
  CHECK(engine.effective_sample_rate == 48000);
  CHECK(engine.effective_buffer_size == 256);
}

TEST_CASE("The dummy engine has silent inputs and separate outputs", "[audio][engine]")
{
  static constexpr int inputs = 40, outputs = 12, frames = 64;
  struct
  {
    std::atomic_int ticks{}, not_silent{}, overwritten{}, wrong_layout{};
  } seen;

  ossia::dummy_engine engine{48000, frames, inputs, outputs};
  engine.set_tick([&seen](const ossia::audio_tick_state& st) {
    if(st.n_in != inputs || st.n_out != outputs || st.frames > frames)
    {
      seen.wrong_layout++;
      return;
    }
    // Every sample of every output, then what each channel holds
    for(int c = 0; c < outputs; c++)
      std::fill_n(st.outputs[c], frames, float(c + 1));
    for(int c = 0; c < outputs; c++)
      for(int i = 0; i < frames; i++)
        seen.overwritten += st.outputs[c][i] != float(c + 1);
    for(int c = 0; c < inputs; c++)
      for(int i = 0; i < frames; i++)
        seen.not_silent += st.inputs[c][i] != 0.f;
    seen.ticks++;
  });

  for(int i = 0; i < 1000 && seen.ticks < 5; i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  engine.stop();

  CHECK(seen.ticks >= 5);
  CHECK(seen.wrong_layout == 0);
  CHECK(seen.not_silent == 0);
  CHECK(seen.overwritten == 0);
}

TEST_CASE("The dummy engine starts without channels or buffer size", "[audio][engine]")
{
  ossia::dummy_engine engine{48000, 0, -1, -1};
  CHECK(engine.effective_inputs == 0);
  CHECK(engine.effective_outputs == 0);
}
