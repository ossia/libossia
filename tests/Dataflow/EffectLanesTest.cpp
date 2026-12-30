// The engine of the effect sequencers: a grid that opens and closes lanes, on
// exact samples, for audio, MIDI and values.

#include "EffectLanesRig.hpp"

#include <random>

#include <ossia/dataflow/step_messages.hpp>

TEST_CASE("effect lanes, audio: all steps off, the output is the input", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  audio_rig r{{pattern({steps("----"), steps("----")})}, 2, parallel};
  r.run_to(8000);
  for(int c = 0; c < 2; c++)
    for(std::size_t i = 0; i < r.heard[c].size(); i++)
      if(r.heard[c][i] != audio_rig::signal(i, c))
        FAIL("channel " << c << " sample " << i);
}

TEST_CASE("effect lanes, audio: no lane at all, the output is the input", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  audio_rig r{{pattern({})}, 0, parallel};
  r.run_to(2000);
  for(std::size_t i = 0; i < r.heard[0].size(); i++)
    REQUIRE(r.heard[0][i] == audio_rig::signal(i, 0));
}

TEST_CASE("effect lanes, audio: a gain of 0 starts and ends on its samples", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  audio_rig r{{pattern({steps("-12-")})}, 1, parallel};
  r.run_to(6000);
  const auto& h = r.heard[0];
  const auto in = [](int64_t i) { return audio_rig::signal(i, 0); };
  for(int64_t i = 0; i < sixteenth; i++)
    REQUIRE(h[i] == in(i));
  // From the very sample of the step, over the declick ramp only.
  for(int64_t i = 0; i < ramp - 1; i++)
  {
    REQUIRE(h[sixteenth + i] < in(sixteenth + i));
    REQUIRE(h[sixteenth + i] > 0.);
  }
  for(int64_t i = sixteenth + ramp; i < 3 * sixteenth; i++)
    REQUIRE(std::abs(h[i]) < 1e-9);
  REQUIRE(h[3 * sixteenth] > 0.);
  for(int64_t i = 3 * sixteenth + ramp; i < 4 * sixteenth; i++)
    REQUIRE(h[i] == in(i));
}

TEST_CASE("effect lanes, audio: series follows the order, parallel adds", "[effects]")
{
  // x -> x + 1, then x -> 2 x
  const auto build = [](audio_rig& r) {
    r.fx[0]->f = [](audio_inlet& in, audio_outlet& out, const token_request&) {
      out->set_channels(2);
      for(int c = 0; c < 2; c++)
      {
        out->channel(c) = in->channel(c);
        for(auto& s : out->channel(c))
          s += 1.;
      }
    };
    audio_rig::gain(*r.fx[1], 2.);
  };
  const std::vector p{pattern({steps("1222"), steps("1222")})};
  const double x = audio_rig::signal(1000, 0);
  SECTION("series")
  {
    audio_rig r{p, 2};
    build(r);
    r.run_to(1500);
    CHECK(std::abs(r.heard[0][1000] - 2. * (x + 1.)) < 1e-9);
  }
  SECTION("series, the other way around")
  {
    audio_rig r{p, 2};
    build(r);
    std::swap(r.chain.lanes[0], r.chain.lanes[1]);
    r.reconnect();
    r.run_to(1500);
    CHECK(std::abs(r.heard[0][1000] - (2. * x + 1.)) < 1e-9);
  }
  SECTION("parallel")
  {
    audio_rig r{p, 2, true};
    build(r);
    r.run_to(1500);
    CHECK(std::abs(r.heard[0][1000] - ((x + 1.) + 2. * x)) < 1e-9);
  }
}

TEST_CASE("effect lanes, audio: the level of the input", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  const float level = GENERATE(0.f, 0.4f, 1.f);
  const double l = level;
  // The second lane hears the whole input while the first one is off.
  audio_rig r{{pattern({steps("-12-"), steps("--12")})}, 2, parallel};
  audio_rig::gain(*r.fx[0], 3.);
  audio_rig::gain(*r.fx[1], 5.);
  r.grid->set_input_level(level);
  const auto x = [](int64_t t) { return audio_rig::signal(t, 0); };
  const auto at = [&](int step) { return r.heard[0][step * sixteenth + 1000]; };
  const auto in = [&](int step) { return x(step * sixteenth + 1000); };

  SECTION("only where no lane is on")
  {
    r.run_to(6000);
    CHECK(std::abs(at(0) - l * in(0)) < 1e-7);
    CHECK(std::abs(at(1) - 3. * in(1)) < 1e-7);
    CHECK(std::abs(at(2) - (parallel ? 8. : 15.) * in(2)) < 1e-7);
    CHECK(std::abs(at(3) - 5. * in(3)) < 1e-7);
  }
  SECTION("a lower step has the whole input for the rest")
  {
    r.lanes[0]->mix = 0.6f;
    r.run_to(3000);
    CHECK(std::abs(at(0) - l * in(0)) < 1e-7);
    CHECK(std::abs(at(1) - (0.6 * 3. + 0.4) * in(1)) < 1e-6);
  }
  SECTION("a lane which only makes sound is added to it")
  {
    auto& s = r.chain.lanes[0].signals[audio_port::which];
    s.feed = {};
    r.reconnect();
    r.fx[0]->f = [&r](auto&, audio_outlet& out, const token_request&) {
      out->set_channels(2);
      for(int c = 0; c < 2; c++)
        out->channel(c).assign(r.frames, 7.);
    };
    r.run_to(3000);
    CHECK(std::abs(at(0) - l * in(0)) < 1e-7);
    CHECK(std::abs(at(1) - (l * in(1) + 7.)) < 1e-7);
  }
}

TEST_CASE("effect lanes, audio: the level of the input at the edges of a step", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  const double level = GENERATE(0., 0.4, 1.);
  // The edges are at 1500 and 3000: inside of a buffer for some sizes, at the start
  // of one for others.
  const int size = GENERATE(1, 64, 500, 512, 4096);
  audio_rig r{{pattern({steps("-1--")})}, 1, parallel, size};
  r.source->f = [&r](auto&, audio_outlet& out, const token_request&) {
    out->set_channels(2);
    for(int c = 0; c < 2; c++)
      out->channel(c).assign(r.frames, 1.);
  };
  audio_rig::gain(*r.fx[0], 3.);
  r.grid->set_input_level(float(level));
  r.run_to(4500);
  const auto& heard = r.heard[0];
  double worst = 0.;
  for(int64_t t = 0; t < 4500; t++)
  {
    // The ramp of the lane: up from the first edge, down from the second one
    const double open
        = std::clamp((t - 1500 + 1.) / ramp, 0., 1.) - std::clamp((t - 3000 + 1.) / ramp, 0., 1.);
    // What the lane hears has a ramp of its own.
    const double lane = 3. * open * open;
    worst = std::max(worst, std::abs(heard[t] - (lane + level * (1. - open))));
  }
  CHECK(worst < 0.05);
  CHECK(std::abs(heard[1499] - level) < 1e-6);
  CHECK(std::abs(heard[2000] - 3.) < 1e-6);
  CHECK(std::abs(heard[2999] - 3.) < 1e-6);
  CHECK(std::abs(heard[3000 + ramp] - level) < 1e-6);
}

TEST_CASE("effect lanes, audio: a lane which takes over from another", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  audio_rig r{{pattern({steps("1-1-"), steps("-1-1")})}, 2, parallel};
  audio_rig::gain(*r.fx[0], 1.);
  audio_rig::gain(*r.fx[1], 1.);
  r.source->f = [&r](auto&, audio_outlet& out, const token_request&) {
    out->set_channels(2);
    for(int c = 0; c < 2; c++)
      out->channel(c).assign(r.frames, 1.);
  };
  r.grid->set_input_level(0.f);
  r.run_to(6000);
  // Nothing of the input, and nothing the other way around
  for(std::size_t i = 200; i < 6000; i++)
    REQUIRE(r.heard[0][i] >= -1e-9);
  CHECK(std::abs(r.heard[0][1000] - 1.) < 1e-9);
  CHECK(std::abs(r.heard[0][2500] - 1.) < 1e-9);
}

TEST_CASE("effect lanes, audio: the level of the input without a lane", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  audio_rig r{{pattern({})}, 0, parallel};
  r.grid->set_input_level(0.f);
  r.run_to(1500);
  for(int i = 0; i < 1500; i++)
    REQUIRE(r.heard[0][i] == 0.);
}

TEST_CASE("effect lanes, audio: the level of the input changes without a click", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  audio_rig r{{pattern({steps("---1")})}, 1, parallel};
  r.source->f = [&r](auto&, audio_outlet& out, const token_request&) {
    out->set_channels(2);
    for(int c = 0; c < 2; c++)
      out->channel(c).assign(r.frames, 1.);
  };
  r.run_to(1024);
  for(const float level : {0.f, 1.f, 0.4f, 0.f})
  {
    r.grid->set_input_level(level);
    r.run_to(r.date + 512);
    CHECK(std::abs(r.heard[0].back() - level) < 1e-6);
  }
  double worst = 0.;
  for(std::size_t i = 200; i < r.heard[0].size(); i++)
    worst = std::max(worst, std::abs(r.heard[0][i] - r.heard[0][i - 1]));
  CHECK(worst > 0.);
  CHECK(worst < 1.1 / ramp);
}

TEST_CASE("effect lanes, audio: mix, volume and pan of a lane", "[effects]")
{
  audio_rig r{{pattern({steps("1222")})}, 1};
  audio_rig::gain(*r.fx[0], 3.);
  r.lanes[0]->mix = 0.25f;
  r.lanes[0]->volume = 0.5f;
  r.lanes[0]->pan = 1.f;
  r.run_to(3000);
  const double l = audio_rig::signal(2500, 0), h = audio_rig::signal(2500, 1);
  CHECK(std::abs(r.heard[0][2500] - 0.75 * l) < 1e-6);
  CHECK(std::abs(r.heard[1][2500] - (0.75 * h + 0.25 * 0.5 * 3. * h)) < 1e-6);
}

TEST_CASE("effect lanes, audio: a mix starts with what its lane has when it first plays", "[effects]")
{
  audio_rig r{{pattern({steps("1222")})}, 1};
  audio_rig::gain(*r.fx[0], 1.);
  // As the settings of the lane do before the first buffer of the mix
  r.lanes[0]->volume = 0.f;
  r.run_to(1024);
  for(int i = ramp; i < 1024; i++)
    REQUIRE(r.heard[0][i] == 0.);
}

TEST_CASE("effect lanes, audio: a tail rings, or is cut", "[effects]")
{
  // An echo of 700 samples, without the direct sound.
  const bool tail = GENERATE(true, false);
  audio_rig r{{pattern({steps("1---")})}, 1};
  r.source->f = [](auto&, audio_outlet& out, const token_request& tk) {
    out->set_channels(2);
    for(int c = 0; c < 2; c++)
    {
      out->channel(c).assign(buffer, 0.);
      // One before the end of the step, one after.
      for(int64_t at : {int64_t(1000), int64_t(2000)})
        if(at >= tk.prev_date.impl && at < tk.date.impl)
          out->channel(c)[at - tk.prev_date.impl] = 1.;
    }
  };
  std::vector<double> line(700);
  r.fx[0]->f = [&, pos = 0](audio_inlet& in, audio_outlet& out, const token_request&) mutable {
    out->set_channels(1);
    out->channel(0).resize(buffer);
    for(int i = 0; i < buffer; i++)
    {
      out->channel(0)[i] = line[pos];
      line[pos] = in->channel(0)[i];
      pos = (pos + 1) % 700;
    }
  };
  r.lanes[0]->cut = tail ? lane_cut::input : lane_cut::both;
  r.run_to(5000);
  const auto& h = r.heard[0];
  CHECK(h[1000] == 0.);
  CHECK(h[1700] == (tail ? 1. : 0.));
  CHECK(h[2000] == 1.);
  CHECK(h[2700] == 0.);
}

TEST_CASE("effect lanes, audio: a lane cut at its output keeps hearing", "[effects]")
{
  // An echo of 700 samples: what comes while the lane is off is heard once on.
  const auto cut = GENERATE(lane_cut::both, lane_cut::output);
  audio_rig r{{pattern({steps("-1--")})}, 1};
  r.source->f = [](auto&, audio_outlet& out, const token_request& tk) {
    out->set_channels(1);
    out->channel(0).assign(buffer, 0.);
    for(int64_t at : {int64_t(3), int64_t(1000), int64_t(2500)})
      if(at >= tk.prev_date.impl && at < tk.date.impl)
        out->channel(0)[at - tk.prev_date.impl] = 1.;
  };
  std::vector<double> line(700), given;
  r.fx[0]->f = [&, pos = 0](audio_inlet& in, audio_outlet& out, const token_request&) mutable {
    out->set_channels(1);
    out->channel(0).resize(buffer);
    for(int i = 0; i < buffer; i++)
    {
      given.push_back(in->channel(0)[i]);
      out->channel(0)[i] = line[pos];
      line[pos] = in->channel(0)[i];
      pos = (pos + 1) % 700;
    }
  };
  r.lanes[0]->cut = cut;
  r.sink->f = [&](audio_inlet& in, auto&, const token_request&) {
    r.heard[0].insert(r.heard[0].end(), in->channel(0).begin(), in->channel(0).end());
  };
  r.run_to(5000);
  const auto& h = r.heard[0];
  CHECK(h[1000] == 1.);
  CHECK(h[1700] == (cut == lane_cut::output ? 1. : 0.));
  CHECK(h[2500] == 0.);
  CHECK(h[3200] == 0.);
  // From its very first sample on
  CHECK(given[3] == (cut == lane_cut::output ? 1. : 0.));
  CHECK(given[1000] == (cut == lane_cut::output ? 1. : 0.));

  SECTION("and stops hearing without a click when that changes")
  {
    r.lanes[0]->cut = lane_cut::both;
    r.source->f = [](auto&, audio_outlet& out, const token_request&) {
      out->set_channels(1);
      out->channel(0).assign(buffer, 1.);
    };
    given.clear();
    r.tick();
    if(cut == lane_cut::output)
      CHECK((given[0] > 0.9 && given[ramp / 2] > 0.3 && given[ramp / 2] < 0.7));
    REQUIRE(given.size() > ramp);
    CHECK(given[ramp] < 1e-6);
  }
}

TEST_CASE("effect lanes, audio: muted, a lane lets its input through", "[effects]")
{
  audio_rig r{{pattern({steps("1222")})}, 1};
  r.lanes[0]->enabled = false;
  r.run_to(1024);
  CHECK(r.heard[0][1000] == audio_rig::signal(1000, 0));
  r.lanes[0]->enabled = true;
  r.run_to(2048);
  CHECK(r.heard[0][1023] == audio_rig::signal(1023, 0));
  CHECK(std::abs(r.heard[0][1024 + ramp]) < 1e-9);
}

TEST_CASE("effect lanes, MIDI: all steps off, the output is the input", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  midi_rig r{{pattern({steps("----")})}, 1, parallel};
  r.to_play = {note(false, 50, 3), note(true, 60, 10), cc(64, 127, 11), cc(1, 5, 11),
               note(false, 60, 700)};
  r.run_to(1024);
  CHECK(
      r.heard
      == std::vector<event>{
          {3, "off 50"}, {10, "on 60"}, {11, "cc 64"}, {11, "cc 1"}, {700, "off 60"}});
}

TEST_CASE("effect lanes, MIDI: a panic goes through every lane, once", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  const int silence = GENERATE(120, 123);
  const auto lanes = GENERATE("----", "1111", "-1-1");
  const auto cut = GENERATE(lane_cut::both, lane_cut::input, lane_cut::output);
  CAPTURE(parallel, silence, lanes, int(cut));
  constexpr int count = 4;
  midi_rig r{
      {pattern({steps("----"), steps(lanes), steps("----"), steps(lanes)})}, count,
      parallel};
  std::vector<std::vector<event>> given(count);
  for(int i = 0; i < count; i++)
  {
    r.lanes[i]->cut = cut;
    r.fx[i]->f = [&given, i](midi_inlet& in, midi_outlet& out, const token_request& tk) {
      for(const auto& m : in->messages)
      {
        given[i].emplace_back(m.timestamp + tk.prev_date.impl, text(m));
        out->messages.push_back(m);
      }
    };
  }
  r.to_play = {cc(silence, 0, 200), cc(silence, 0, 2000)};
  r.run_to(3000);
  const auto name = "cc " + std::to_string(silence);
  const std::vector<event> once{{200, name}, {2000, name}};
  CHECK(r.heard == once);
  for(const auto& lane : given)
    CHECK(lane == once);
}

TEST_CASE("effect lanes, MIDI: a note ends where it began", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  SECTION("cut: held across the end of the step, it is released there")
  {
    midi_rig r{{pattern({steps("1---")})}, 1, parallel};
    r.to_play = {note(true, 60, 100), note(false, 60, 2000), note(true, 62, 2100),
                 note(false, 62, 2200)};
    r.run_to(3000);
    CHECK(
        r.heard
        == std::vector<event>{
            {100, "on 72"}, {1500, "off 72"}, {2100, "on 62"}, {2200, "off 62"}});
  }
  SECTION("tail: the effect is told of its end there, and what it still plays is heard")
  {
    const int size = GENERATE(37, 512, 2048);
    midi_rig r{{pattern({steps("1---")})}, 1, parallel, size};
    r.lanes[0]->cut = lane_cut::input;
    std::vector<std::pair<int64_t, libremidi::ump>> late;
    r.fx[0]->f = [&](midi_inlet& in, midi_outlet& out, const token_request& tk) {
      for(auto m : in->messages)
      {
        out->messages.push_back(m);
        late.emplace_back(tk.prev_date.impl + m.timestamp + 700, m);
      }
      for(auto& [at, m] : late)
      {
        if(at < tk.prev_date.impl || at >= tk.date.impl)
          continue;
        m.timestamp = at - tk.prev_date.impl;
        out->messages.push_back(m);
      }
    };
    r.to_play = {note(true, 60, 100), note(false, 60, 2000)};
    r.run_to(3000);
    std::ranges::stable_sort(r.heard);
    CHECK(
        r.heard
        == std::vector<event>{
            {100, "on 60"}, {800, "on 60"}, {1500, "off 60"}, {2200, "off 60"}});
  }
  SECTION("never released by the source, it ends with its group of steps")
  {
    const bool tail = GENERATE(false, true);
    const auto group = GENERATE("12--", "11--");
    midi_rig r{{pattern({steps(group)})}, 1, parallel};
    r.lanes[0]->cut = tail ? lane_cut::input : lane_cut::both;
    r.to_play = {note(true, 60, 100)};
    r.run_to(5000);
    CHECK(r.heard == std::vector<event>{{100, "on 72"}, {3000, "off 72"}});
  }
  SECTION("begun outside of the lane, it ends outside")
  {
    midi_rig r{{pattern({steps("-1--")})}, 1, parallel};
    r.to_play = {note(true, 60, 100), note(false, 60, 2000)};
    r.run_to(3000);
    CHECK(r.heard == std::vector<event>{{100, "on 60"}, {2000, "off 60"}});
  }
}

TEST_CASE("effect lanes, MIDI: a lane cut at its output keeps hearing", "[effects]")
{
  midi_rig r{{pattern({steps("-1--")})}, 1};
  r.lanes[0]->cut = lane_cut::output;
  std::vector<event> given;
  r.fx[0]->f = [&](midi_inlet& in, midi_outlet& out, const token_request& tk) {
    for(auto m : in->messages)
    {
      given.emplace_back(tk.prev_date.impl + m.timestamp, text(m));
      m.data[0] += 12u << 8;
      out->messages.push_back(m);
    }
  };
  r.to_play = {note(true, 60, 100), note(false, 60, 2000), note(true, 62, 2100),
               note(false, 62, 4000), note(true, 64, 4100)};
  r.run_to(4200);
  CHECK(
      given
      == std::vector<event>{
          {100, "on 60"}, {2000, "off 60"}, {2100, "on 62"}, {4000, "off 62"},
          {4100, "on 64"}});
  // What is heard ends with the step, and nothing of what was not heard is
  CHECK(
      r.heard
      == std::vector<event>{
          {100, "on 60"}, {2000, "off 60"}, {2100, "on 74"}, {3000, "off 74"},
          {4100, "on 64"}});

  // Told to hear only on its steps: what it holds ends there
  given.clear();
  r.lanes[0]->cut = lane_cut::both;
  const auto at = r.date;
  r.tick();
  CHECK(given == std::vector<event>{{at, "off 64"}});
}

TEST_CASE("effect lanes, MIDI: a lane that plays on after a cut leaves nothing", "[effects]")
{
  midi_rig r{{pattern({steps("1---")})}, 1};
  // Starts its note late, and ends it later still.
  r.fx[0]->f = [](midi_inlet&, midi_outlet& out, const token_request& tk) {
    for(auto [on, at] : {std::pair{true, 1400}, {false, 1800}, {true, 1900}})
      if(at >= tk.prev_date.impl && at < tk.date.impl)
        out->messages.push_back(note(on, 40, at - tk.prev_date.impl));
  };
  r.run_to(3000);
  CHECK(r.heard == std::vector<event>{{1400, "on 40"}, {1500, "off 40"}});
}

TEST_CASE("effect lanes, MIDI: lanes in parallel are merged in time order", "[effects]")
{
  midi_rig r{{pattern({steps("1222"), steps("1222")})}, 2, true};
  midi_rig::transpose(*r.fx[1], 24);
  r.to_play = {note(true, 40, 10), note(false, 40, 20)};
  SECTION("without the input")
  {
    r.run_to(512);
    CHECK(
        r.heard
        == std::vector<event>{
            {10, "on 52"}, {10, "on 64"}, {20, "off 52"}, {20, "off 64"}});
  }
}

TEST_CASE("effect lanes, MIDI: the level of the input", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  midi_rig r{{pattern({steps("-1--"), steps("--1-")})}, 2, parallel};
  midi_rig::transpose(*r.fx[1], 24);
  const auto play = [&](int pitch, int step) {
    r.to_play.push_back(note(true, pitch, step * sixteenth + 100));
    r.to_play.push_back(note(false, pitch, step * sixteenth + 200));
  };
  play(40, 0);
  play(41, 1);
  play(42, 2);
  play(43, 3);
  SECTION("any level but 0")
  {
    r.grid->set_input_level(GENERATE(0.01f, 0.4f, 1.f));
    r.run_to(6000);
    CHECK(
        r.heard
        == std::vector<event>{
            {100, "on 40"},
            {200, "off 40"},
            {1600, "on 53"},
            {1700, "off 53"},
            {3100, "on 66"},
            {3200, "off 66"},
            {4600, "on 43"},
            {4700, "off 43"}});
  }
  SECTION("0")
  {
    r.grid->set_input_level(0.f);
    r.run_to(6000);
    CHECK(
        r.heard
        == std::vector<event>{
            {1600, "on 53"}, {1700, "off 53"}, {3100, "on 66"}, {3200, "off 66"}});
  }
  SECTION("a note that is heard when that changes still ends")
  {
    r.to_play
        = {note(true, 40, 100), note(false, 40, 800), note(true, 41, 900),
           note(false, 41, 1000)};
    r.run_to(512);
    r.grid->set_input_level(0.f);
    r.run_to(1500);
    CHECK(r.heard == std::vector<event>{{100, "on 40"}, {800, "off 40"}});
  }
}

TEST_CASE("effect lanes, MIDI: what a lane adds does not end the notes that go on", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  const bool lane_ends_first = GENERATE(false, true);
  const int size = GENERATE(64, 512);
  midi_rig r{{pattern({steps("1222")})}, 1, parallel, size};
  r.chain.lanes[0].signals[midi_port::which].feed = {};
  r.reconnect();
  const std::array lane{100, lane_ends_first ? 200 : 450};
  r.fx[0]->f = [&](midi_inlet&, midi_outlet& out, const token_request& tk) {
    for(int i = 0; i < 2; i++)
      if(const auto at = lane[i] - tk.prev_date.impl; at >= 0 && at < size)
        for(int pitch : {60, 62})
          out->messages.push_back(note(i == 0, pitch, at));
  };
  r.to_play = {note(true, 60, 10), note(false, 60, 400), note(true, 60, 470),
               note(false, 60, 480)};
  r.run_to(512);
  auto expected = std::vector<event>{{10, "on 60"}, {100, "on 60"}, {100, "on 62"}};
  if(lane_ends_first)
    expected.insert(expected.end(), {{200, "off 62"}, {400, "off 60"}});
  else
    expected.insert(expected.end(), {{450, "off 60"}, {450, "off 62"}});
  expected.insert(expected.end(), {{470, "on 60"}, {480, "off 60"}});
  CHECK(r.heard == expected);
}

TEST_CASE("effect lanes, MIDI: nothing starts before the sequencer plays", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  const auto lane = GENERATE("----", "1222");
  midi_rig r{{pattern({steps(lane)})}, 1, parallel};
  midi_rig::transpose(*r.fx[0], 0);
  r.parts = {{100, 200}, {300, 512}};
  r.to_play = {cc(1, 5, 10),        note(true, 60, 20),   note(true, 62, 150),
               note(true, 64, 210), note(false, 62, 220), note(true, 65, 310),
               note(false, 65, 320)};
  r.run_to(512);
  CHECK(
      r.heard
      == std::vector<event>{
          {100, "cc 1"}, {150, "on 62"}, {199, "off 62"}, {310, "on 65"}, {320, "off 65"}});
}

TEST_CASE("effect lanes, MIDI: the same key in two UMP groups ends in both", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  const auto lane = GENERATE("----", "1222", "-1--");
  const bool pedal = GENERATE(false, true);
  midi_rig r{{pattern({steps(lane)})}, 1, parallel};
  if(lane[0] == '1')
    midi_rig::transpose(*r.fx[0], 0);
  const auto in_group = [&](int group, bool on, int64_t at) {
    auto m = pedal ? cc(64, on ? 127 : 0, at) : note(on, 60, at);
    m.data[0] = (m.data[0] & 0xF0FFFFFFu) | uint32_t(group) << 24;
    return m;
  };
  r.to_play = {in_group(0, true, 10), in_group(1, true, 20), in_group(0, false, 1600),
               in_group(1, false, 1700)};
  r.run_to(2048);
  const auto on = pedal ? "cc 64" : "on 60";
  const auto off = pedal ? "cc 64" : "off 60";
  CHECK(r.heard == std::vector<event>{{10, on}, {20, on}, {1600, off}, {1700, off}});
}

TEST_CASE("effect lanes, MIDI: no note starts in a buffer without a sample", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  const auto lane = GENERATE("----", "1222");
  const int at = GENERATE(0, 200, 512);
  midi_rig r{{pattern({steps(lane)})}, 1, parallel};
  midi_rig::transpose(*r.fx[0], 0);
  SECTION("nothing was played")
  {
    r.parts = {{at, at}};
    r.to_play = {note(true, 60, 20), note(true, 62, 250), note(true, 64, 500)};
    r.run_to(512);
    CHECK(r.heard.empty());
  }
  SECTION("what is held still ends")
  {
    r.to_play = {note(true, 60, 20), note(false, 60, 600), note(true, 62, 610)};
    r.run_to(512);
    r.parts = {{at, at}};
    r.run_to(1024);
    CHECK(r.heard == std::vector<event>{{20, "on 60"}, {512, "off 60"}});
  }
}

TEST_CASE("The ends of notes and pedals go through a closed gate", "[effects][step_gate]")
{
  const uint32_t pedal = GENERATE(64, 66, 69);
  const bool midi1 = GENERATE(false, true);
  const auto message = [&](uint32_t status, uint32_t a, uint32_t v, int64_t at) {
    libremidi::ump m;
    m.data[0] = (midi1 ? 0x20000000u : 0x40000000u) | status << 16 | a << 8
                | (midi1 ? v : 0u);
    m.data[1] = midi1 ? 0u : v * 0x02000000u;
    m.timestamp = at;
    return m;
  };
  execution_state e;
  e.bufferSize = 512;
  auto g = ossia::make_graph({});
  auto n = std::make_shared<lambda_node<midi_inlet, midi_outlet>>();
  g->add_node(n);
  n->f = [&](auto&, midi_outlet& out, const token_request&) {
    for(auto& m :
        {message(0xB0, pedal, 127, 10), message(0x90, 60, 100, 20),
         message(0x80, 60, 0, 200), message(0xB0, pedal, 0, 210), message(0xB0, 1, 9, 220),
         message(0xB0, pedal, 127, 230)})
      out->messages.push_back(m);
  };
  step_gate gate;
  gate.begin();
  gate.set(0, true);
  gate.set(100, false);
  {
    request_gate scope{gate};
    n->request(simple_token_request{0_tv, 512_tv});
  }
  g->state(e);
  gate.finish(e);
  e.commit();
  std::vector<int64_t> dates;
  for(auto& m : n->out->messages)
    dates.push_back(m.timestamp);
  CHECK(dates == std::vector<int64_t>{10, 20, 200, 210});
  g->clear();
}

TEST_CASE("effect lanes, values: the last value is sent again at a change", "[effects]")
{
  using list = std::vector<std::pair<int64_t, float>>;
  SECTION("off")
  {
    value_rig r{{pattern({steps("----")})}, 1};
    r.to_play = {{0, 1.f}, {700, 2.f}};
    r.run_to(3000);
    CHECK(r.heard == r.to_play);
  }
  SECTION("on, then off")
  {
    value_rig r{{pattern({steps("-1--")})}, 1};
    r.to_play = {{100, 1.f}, {2000, 2.f}, {4000, 3.f}};
    r.run_to(5000);
    CHECK(
        r.heard
        == list{{100, 1.f}, {1500, 101.f}, {2000, 102.f}, {3000, 2.f}, {4000, 3.f}});
  }
  SECTION("a value at the sample of the change is not doubled")
  {
    value_rig r{{pattern({steps("-1--")})}, 1};
    r.to_play = {{100, 1.f}, {1500, 2.f}, {3000, 3.f}};
    r.run_to(4000);
    CHECK(r.heard == list{{100, 1.f}, {1500, 102.f}, {3000, 3.f}});
  }
  SECTION("cut at its output, the lane has made its value by the time it is on")
  {
    value_rig r{{pattern({steps("-1--")})}, 1};
    r.lanes[0]->cut = lane_cut::output;
    std::vector<int64_t> given;
    r.fx[0]->f = [&](value_inlet& in, value_outlet& out, const token_request& tk) {
      for(auto& v : in->get_data())
      {
        given.push_back(tk.prev_date.impl + v.timestamp);
        out->write_value(ossia::convert<float>(v.value) + 100.f, v.timestamp);
      }
    };
    r.to_play = {{100, 1.f}, {2000, 2.f}, {4000, 3.f}};
    r.run_to(5000);
    CHECK(given == std::vector<int64_t>{100, 2000, 4000});
    CHECK(
        r.heard
        == list{{100, 1.f}, {1500, 101.f}, {2000, 102.f}, {3000, 2.f}, {4000, 3.f}});
  }
  SECTION("in series, one lane after the other")
  {
    value_rig r{{pattern({steps("1222"), steps("1222")})}, 2};
    r.to_play = {{100, 1.f}};
    r.run_to(512);
    CHECK(r.heard == list{{100, 301.f}});
  }
  SECTION("not without a lane, at a level of 0")
  {
    const bool parallel = GENERATE(false, true);
    value_rig r{{pattern({steps("-1--")})}, 1, parallel};
    r.grid->set_input_level(0.f);
    r.to_play = {{100, 1.f}, {2000, 2.f}, {4000, 3.f}};
    r.run_to(5000);
    CHECK(r.heard == list{{1500, 101.f}, {2000, 102.f}});
  }
  SECTION("in parallel, the lowest open lane wins")
  {
    value_rig r{{pattern({steps("1222"), steps("-1--")})}, 2, true};
    r.to_play = {{100, 1.f}, {2000, 2.f}};
    r.run_to(4000);
    CHECK(
        r.heard == list{{100, 101.f}, {1500, 201.f}, {2000, 202.f}, {3000, 102.f}});
  }
}

TEST_CASE("effect lanes: the pattern changes at the sample of its value", "[effects]")
{
  value_rig r{{pattern({steps("----")}), pattern({steps("1222")}, 4)}, 1};
  r.grid->switch_rate = 16.;
  r.to_play = {{100, 1.f}};
  auto select = std::make_shared<lambda_node<value_inlet, value_outlet>>();
  select->f = [](auto&, value_outlet& out, const token_request& tk) {
    if(tk.prev_date.impl == 1024)
      out->write_value(1, 100);
  };
  r.add(select);
  r.g->connect(r.g->allocate_edge(
      immediate_glutton_connection{}, &select->out, &r.grid->pattern_select, select,
      r.grid));
  while(r.date < 4000)
  {
    select->request(r.token());
    r.tick();
  }
  CHECK(r.heard == std::vector<std::pair<int64_t, float>>{{100, 1.f}, {1500, 101.f}});
}

TEST_CASE("effect lanes: patterns asked in each part of a buffer", "[effects]")
{
  value_rig r{
      {pattern({steps("----")}), pattern({steps("1222")}), pattern({steps("----")})}, 1};
  r.grid->switch_rate = 0.;
  r.parts = {{0, 200}, {200, 200}, {200, 256}, {256, 512}};
  r.to_play = {{0, 1.f}};
  std::vector<std::pair<int, int64_t>> asked;
  auto select = std::make_shared<lambda_node<value_inlet, value_outlet>>();
  select->f = [&](auto&, value_outlet& out, const token_request&) {
    for(auto [p, at] : asked)
      out->write_value(p, at);
    asked.clear();
  };
  r.add(select);
  r.cable(select, &select->out, r.grid, &r.grid->pattern_select);
  const auto tick = [&] {
    select->request(r.token());
    r.tick();
  };
  using list = std::vector<std::pair<int64_t, float>>;
  tick();
  tick();
  r.heard.clear();
  // The next step is at 1500, 476 samples in this buffer.
  SECTION("in the last one")
  {
    asked = {{1, 300}};
    tick();
    CHECK(r.heard == list{{1500, 101.f}});
    CHECK(r.grid->current_pattern == 1);
  }
  SECTION("in several")
  {
    asked = {{1, 100}, {2, 150}, {1, 300}, {2, 490}};
    tick();
    CHECK(r.heard == list{{1500, 101.f}, {1514, 1.f}});
    CHECK(r.grid->current_pattern == 2);
  }
  SECTION("in the first one: once")
  {
    asked = {{1, 100}};
    tick();
    CHECK(r.heard == list{{1500, 101.f}});
    tick();
    CHECK(r.heard.size() == 1);
  }
  SECTION("after all of them: at the start of the next buffer")
  {
    r.parts = {{0, 256}};
    asked = {{1, 300}};
    tick();
    CHECK(r.grid->current_pattern == 0);
    tick();
    CHECK(r.grid->current_pattern == 1);
  }
}

TEST_CASE("effect lanes: swing, ties and conditions move the gates", "[effects]")
{
  value_rig r{{pattern({steps("112-")})}, 1};
  r.to_play = {{0, 0.f}};
  SECTION("an odd step ends the block later")
  {
    r.grid->swing = 1.f;
    // Off at step 3, half a step late, and on again at step 0.
    r.run_to(6100);
    CHECK(
        r.heard
        == std::vector<std::pair<int64_t, float>>{
            {0, 100.f}, {4500 + 750, 0.f}, {6000, 100.f}});
  }
  SECTION("a tie does what the start of its block does")
  {
    auto p = pattern({steps("-12-")});
    p.lanes[0].steps[1].condition = step_condition::NotFirst;
    std::vector patterns{p};
    auto lanes = r.lanes;
    r.grid->replace(lanes, patterns);
    r.run_to(10600);
    CHECK(
        r.heard
        == std::vector<std::pair<int64_t, float>>{
            {0, 0.f}, {7500, 100.f}, {10500, 0.f}});
  }
}

TEST_CASE("effect lanes: a lane without steps yet is where the others are", "[effects]")
{
  // The steps drawn while it plays are those heard from the start.
  const auto heard = [](bool late) {
    const auto first = pattern({steps("1-1-")});
    auto both = pattern({steps("1-1-"), steps("1---")});
    auto empty = both;
    empty.lanes[1].steps.clear();
    value_rig r{{late ? first : both}, 2};
    r.to_play = {{0, 0.f}};
    const auto edit = [&](effect_pattern p, std::size_t lanes) {
      std::vector patterns{std::move(p)};
      std::vector list(r.lanes.begin(), r.lanes.begin() + lanes);
      r.grid->replace(list, patterns);
    };
    if(late)
    {
      std::vector patterns{first};
      std::vector list{r.lanes[0]};
      r.grid->replace(list, patterns);
    }
    r.run_to(1600);
    if(late)
      edit(empty, 2);
    r.run_to(3 * sixteenth + 200);
    if(late)
    {
      edit(both, 2);
      r.tick();
      CHECK(r.grid->shown.steps[1] == r.grid->shown.steps[0]);
    }
    r.run_to(6 * 6000);
    std::erase_if(r.heard, [](auto& v) { return v.first < 6000; });
    return r.heard;
  };
  const auto all = heard(false);
  CHECK(all.size() > 8);
  CHECK(heard(true) == all);
}

TEST_CASE("effect lanes: the graph of a lane is told when its steps start and end", "[effects]")
{
  using list = std::vector<std::pair<int64_t, std::string>>;
  value_inlet more[2];
  audio_rig r{{pattern({steps("112-")})}, 1};
  auto listener = std::make_shared<lambda_node<value_inlet, value_outlet>>();
  for(auto& p : more)
    listener->root_inputs().push_back(&p);
  list heard;
  listener->f = [&](auto&, auto&, const token_request& tk) {
    for(int i = 0; i < 3; i++)
      for(auto& v : listener->root_inputs()[i]->cast<value_port>().get_data())
        heard.emplace_back(
            tk.prev_date.impl + v.timestamp,
            i == 0   ? "start"
            : i == 1 ? "end"
            : v.value.get<bool>() ? "on"
                                  : "off");
  };
  r.fx.clear();
  r.add(listener);
  for(int i = 0; i < 3; i++)
    r.listen(0, lane_event(i), listener, listener->root_inputs()[i]);
  r.reconnect();
  CHECK(r.edges.size() <= effect_chain::max_edges(1));
  const auto run_to = [&](int64_t to) {
    while(r.date < to)
    {
      listener->request(r.token());
      r.tick();
    }
    std::stable_sort(heard.begin(), heard.end(), [](auto& a, auto& b) {
      return a.first < b.first;
    });
  };
  // The two blocks touch: the gate of the lane stays open, the second one is
  // told all the same.
  run_to(6100);
  CHECK(
      heard
      == list{
          {0, "start"}, {0, "on"},
          {1500, "start"}, {1500, "end"}, {1500, "off"}, {1500, "on"},
          {4500, "end"}, {4500, "off"},
          {6000, "start"}, {6000, "on"}});

  // Put aside, its steps do not start anything
  heard.clear();
  r.lanes[0]->enabled = false;
  run_to(12000);
  CHECK(heard == list{{6144, "end"}, {6144, "off"}});
}

using value_list = std::vector<std::pair<int64_t, float>>;

TEST_CASE("effect lanes: the hits of a ratchet open and close the lane", "[effects]")
{
  auto p = pattern({steps("1---")});
  auto& step = p.lanes[0].steps[0];
  step.ratchet = 2;
  step.gate = 0.5f;
  value_list expected{{0, 100.f}, {375, 0.f}, {750, 100.f}, {1125, 0.f}};
  bool edited = false;
  float ratchet = 1.f, pace = 0.f;
  vec2f repeat{0.f, 0.f};
  SECTION("evenly") { }
  SECTION("the same when it is edited meanwhile")
  {
    edited = true;
  }
  SECTION("tighter and tighter")
  {
    step.pace = 0.5f;
    // 1500 * sqrt(1 / 2), and half of what is left
    expected = {{0, 100.f}, {530, 0.f}, {1060, 100.f}, {1280, 0.f}};
  }
  SECTION("the pace input adds to it")
  {
    step.pace = 0.25f;
    pace = 0.25f;
    expected = {{0, 100.f}, {530, 0.f}, {1060, 100.f}, {1280, 0.f}};
  }
  SECTION("the ratchet input multiplies them")
  {
    ratchet = 2.f;
    expected = {{0, 100.f}, {187, 0.f}, {375, 100.f}, {562, 0.f},
                {750, 100.f}, {937, 0.f}, {1125, 100.f}, {1312, 0.f}};
  }
  SECTION("at an interval of its own")
  {
    // 1 / 40 of a whole note
    repeat = {1.f / 40.f, 1.f};
    expected = {{0, 100.f}, {300, 0.f}, {600, 100.f}, {900, 0.f}, {1200, 100.f}, {1350, 0.f}};
  }
  value_rig r{{p}, 1};
  r.grid->set_ratchet_scale(ratchet);
  r.grid->set_pace_offset(pace);
  r.grid->set_repeat_time(repeat);
  r.to_play = {{0, 0.f}};
  while(r.date < 5000)
  {
    r.tick();
    if(edited)
    {
      std::vector patterns{p};
      auto lanes = r.lanes;
      r.grid->replace(lanes, patterns);
    }
  }
  CHECK(r.heard == expected);
}

TEST_CASE("effect lanes: a step plays early, late, or for a part of itself", "[effects]")
{
  auto p = pattern({steps("-1--")});
  auto& step = p.lanes[0].steps[1];
  value_list expected;
  SECTION("late")
  {
    step.offset = 0.25f;
    expected = {{0, 0.f}, {1875, 100.f}, {3000, 0.f}};
  }
  SECTION("early")
  {
    step.offset = -0.25f;
    expected = {{0, 0.f}, {1125, 100.f}, {3000, 0.f}};
  }
  SECTION("its first half")
  {
    step.gate = 0.5f;
    expected = {{0, 0.f}, {1500, 100.f}, {2250, 0.f}};
  }
  SECTION("so late that the next one starts before its end")
  {
    step.offset = 0.5f;
    step.gate = 0.9f;
    p.lanes[0].steps[2].state = effect_step::on;
    expected = {{0, 0.f}, {2250, 100.f}, {4500, 0.f}};
  }
  value_rig r{{p}, 1};
  r.to_play = {{0, 0.f}};
  r.run_to(5000);
  CHECK(r.heard == expected);
}

TEST_CASE("effect lanes: a first step that is early starts before its pattern does", "[effects]")
{
  auto p = pattern({steps("1---")});
  p.lanes[0].steps[0].offset = -0.5f;
  value_rig r{{p}, 1};
  r.to_play = {{0, 0.f}};
  r.run_to(8000);
  CHECK(r.heard == value_list{{0, 100.f}, {1500, 0.f}, {5250, 100.f}, {7500, 0.f}});
}

TEST_CASE("effect lanes: a random timing moves whole steps around their point", "[effects]")
{
  auto p = pattern({steps("-1--")});
  p.lanes[0].steps[1].offset_random = 0.5f;
  value_rig r{{p}, 1};
  r.to_play = {{0, 0.f}};
  r.run_to(20 * 6000);
  int early = 0, late = 0, count = 0;
  for(auto [at, v] : r.heard)
  {
    if(v != 100.f)
      continue;
    const int64_t d = at % 6000 - sixteenth;
    REQUIRE(std::abs(d) <= sixteenth / 2);
    count++;
    early += d < -20;
    late += d > 20;
  }
  CHECK(count == 20);
  CHECK(early > 3);
  CHECK(late > 3);
}

TEST_CASE("effect lanes: a lane has its own steps and any rate", "[effects]")
{
  // Two steps of a fifth of a whole note
  auto p = pattern({steps("1-")});
  p.lanes[0].length = 2;
  p.lanes[0].division = 5;
  value_rig r{{p}, 1};
  r.to_play = {{0, 0.f}};
  r.run_to(18000);
  CHECK(r.heard == value_list{{0, 100.f}, {4800, 0.f}, {9600, 100.f}, {14400, 0.f}});
}

TEST_CASE("effect lanes, audio: a step is heard as much as its velocity", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  auto p = pattern({steps("12-1")});
  p.lanes[0].steps[0].velocity = 0.5f;
  const int size = GENERATE(37, 512, 2048);
  audio_rig r{{p}, 1, parallel, size};
  audio_rig::gain(*r.fx[0], 3.);
  r.lanes[0]->mix = 0.5f;
  r.run_to(6000);
  const auto in = [](int64_t i) { return audio_rig::signal(i, 0); };
  const auto at = [&](int64_t i) { return r.heard[0][i] / in(i); };
  const double soft = parallel ? 0.5 * 0.5 + 0.25 * 3. : 0.75 + 0.25 * 3.;
  // The mix fades in over the first buffer
  if(size <= 1000)
    CHECK(std::abs(at(1000) - soft) < 1e-6);
  // The rest of the block goes on as loud
  CHECK(std::abs(at(2500) - soft) < 1e-6);
  CHECK(std::abs(at(4000) - 1.) < 1e-6);
  CHECK(std::abs(at(5500) - 2.) < 1e-6);

  r.grid->set_velocity_scale(0.5f);
  r.run_to(12000);
  CHECK(std::abs(at(11500) - (parallel ? 1. : 1.5)) < 1e-6);
}

namespace
{
//! Between the intensity of the steps of a lane and its level: any graph
struct level_cable
{
  std::shared_ptr<lambda_node<value_inlet, value_outlet>> graph
      = std::make_shared<lambda_node<value_inlet, value_outlet>>();
  std::vector<token_request> asked;

  template <typename Rig>
  level_cable(Rig& r, bool cabled, std::function<float(float)> f)
  {
    graph->f = [f](value_inlet& in, value_outlet& out, const token_request&) {
      for(auto& v : in->get_data())
        out->write_value(f(ossia::convert<float>(v.value)), v.timestamp);
    };
    r.add(graph);
    auto level = make_effect_level(r.lanes[0]);
    r.nodes.push_back(level);
    r.add(level);
    auto& l = r.chain.lanes[0];
    l.level_node = level;
    if(cabled)
    {
      r.listen(0, lane_event::velocity, graph, &graph->in);
      l.level = {graph, &graph->out};
    }
    r.reconnect();
  }
  template <typename Rig>
  void run_to(Rig& r, int64_t to)
  {
    while(r.date < to)
    {
      graph->request(r.token());
      r.tick();
    }
  }
};
}

TEST_CASE("effect lanes, audio: a cable gives the level of a lane", "[effects][level]")
{
  const bool parallel = GENERATE(false, true);
  const int size = GENERATE(37, 512, 2048);
  auto p = pattern({steps("1211")});
  p.lanes[0].steps[0].velocity = 0.5f;
  p.lanes[0].steps[2].velocity = 0.25f;
  const auto make = [&] {
    auto r = std::make_unique<audio_rig>(std::vector{p}, 1, parallel, size);
    audio_rig::gain(*r->fx[0], 3.);
    r->lanes[0]->mix = 0.5f;
    return r;
  };
  const auto plain = make();
  plain->run_to(12000);

  SECTION("straight from the steps: as they say, on their samples")
  {
    const auto r = make();
    level_cable c{*r, true, [](float v) { return v; }};
    c.run_to(*r, 12000);
    for(int c = 0; c < 2; c++)
    {
      REQUIRE(r->heard[c].size() == plain->heard[c].size());
      const auto [a, b] = std::ranges::mismatch(r->heard[c], plain->heard[c]);
      if(a != r->heard[c].end())
        FAIL_CHECK("at " << a - r->heard[c].begin() << ": " << *a << ", not " << *b);
    }
  }
  SECTION("through something else")
  {
    const auto r = make();
    level_cable c{*r, true, [](float v) { return 1.f - v; }};
    c.run_to(*r, 12000);
    const auto at = [&](int64_t i) { return r->heard[0][i] / audio_rig::signal(i, 0); };
    const auto level = [&](double l) {
      const double m = 0.5 * l;
      return parallel ? l * 0.5 + m * 3. : 1. - m + m * 3.;
    };
    CHECK(std::abs(at(2500) - level(0.5)) < 1e-6);
    CHECK(std::abs(at(4000) - level(0.75)) < 1e-6);
    CHECK(std::abs(at(8000) - level(0.5)) < 1e-6);
    CHECK(std::abs(at(11500) - level(0.)) < 1e-6);
  }
  SECTION("cut, the lane is heard in full")
  {
    const auto r = make();
    level_cable c{*r, false, {}};
    c.run_to(*r, 12000);
    for(auto i : {2500, 8000, 11500})
      CHECK(std::abs(r->heard[0][i] / audio_rig::signal(i, 0) - 2.) < 1e-6);
  }
}

TEST_CASE("effect lanes: the graph of a lane is told how strong its steps are", "[effects]")
{
  auto p = pattern({steps("1-1-")});
  p.lanes[0].steps[0].ratchet = 2;
  p.lanes[0].steps[0].velocity = 0.25f;
  midi_rig r{{p}, 1};
  auto listener = std::make_shared<lambda_node<value_inlet, value_outlet>>();
  value_list heard;
  listener->f = [&](value_inlet& in, auto&, const token_request& tk) {
    for(auto& v : in->get_data())
      heard.emplace_back(tk.prev_date.impl + v.timestamp, ossia::convert<float>(v.value));
  };
  r.add(listener);
  r.listen(0, lane_event::velocity, listener, &listener->in);
  r.reconnect();
  while(r.date < 5000)
  {
    listener->request(r.token());
    r.tick();
  }
  CHECK(heard == value_list{{0, 0.25f}, {750, 0.25f}, {3000, 1.f}});
}

TEST_CASE("effect lanes: the hits of a tied step are as loud as its block", "[effects]")
{
  auto p = pattern({steps("122-")});
  auto& lane = p.lanes[0];
  lane.steps[0].velocity = 0.25f;
  lane.steps[2].ratchet = 3;
  lane.steps[2].gate = 0.5f;
  // Those of a tied step are not shown
  lane.steps[2].velocity_random = 0.5f;
  const bool spread = GENERATE(false, true);
  const bool per_hit = GENERATE(false, true);
  if(spread)
    lane.steps[0].velocity_random = 0.125f;
  if(per_hit)
    lane.random_per_hit = effect_pattern::lane::velocity_per_hit;

  midi_rig r{{p}, 1};
  auto listener = std::make_shared<lambda_node<value_inlet, value_outlet>>();
  value_list heard;
  listener->f = [&](value_inlet& in, auto&, const token_request& tk) {
    for(auto& v : in->get_data())
      heard.emplace_back(tk.prev_date.impl + v.timestamp, ossia::convert<float>(v.value));
  };
  r.add(listener);
  r.listen(0, lane_event::velocity, listener, &listener->in);
  r.reconnect();
  while(r.date < 5000)
  {
    listener->request(r.token());
    r.tick();
  }
  REQUIRE(heard.size() == 3);
  CHECK(heard[0].first == 0);
  CHECK(heard[1].first == 3500);
  CHECK(heard[2].first == 4000);
  for(auto& [at, v] : heard)
    CHECK(std::abs(v - 0.25f) <= (spread ? 0.125f : 0.f));
  if(!per_hit)
  {
    CHECK(heard[1].second == heard[0].second);
    CHECK(heard[2].second == heard[0].second);
  }
}

TEST_CASE("effect lanes: a jump into a block opens its lane", "[effects]")
{
  value_rig r{{pattern({steps("-122")})}, 1};
  r.to_play = {{0, 0.f}, {6000 + 2 * 1500 + 200, 1.f}};
  r.tick();
  r.date = 6000 + 2 * 1500 + 100;
  r.grid->transport();
  r.tick();
  CHECK(r.heard.back() == std::pair<int64_t, float>{9200, 101.f});
  CHECK(r.heard[1] == std::pair<int64_t, float>{9100, 100.f});
}

TEST_CASE("effect lanes: a run that starts in a buffer starts on its sample", "[effects]")
{
  // Three steps from the first bar: in the second one, the first step is that
  // of a run which starts there.
  value_rig r{{pattern({steps("1--")}, 3)}, 1};
  r.to_play = {{0, 0.f}};
  constexpr int64_t bar = 16 * sixteenth;
  r.run_to(bar);

  // Off until 200, where the pattern starts again; and again at 400.
  const int64_t t = r.date;
  const auto whole = r.token();
  auto play = [&](int64_t from, int64_t to, bool restarts) {
    token_request tk = whole;
    tk.offset = ossia::time_value{from};
    tk.start_sample = int32_t(from);
    tk.length_sample = int32_t(to - from);
    // The dates of a run are from where it starts.
    tk.prev_date = restarts ? 0_tv : ossia::time_value{t + from};
    tk.date = tk.prev_date + ossia::time_value{to - from};
    const double q = 4 * sixteenth;
    tk.musical_start_position = (t + from) / q;
    tk.musical_end_position = (t + to) / q;
    const auto request = [&](graph_node& n) {
      if(restarts)
        n.request_restart();
      n.request(tk);
    };
    request(*r.grid);
    for(auto& n : r.nodes)
      request(*n);
    request(*r.output);
    request_gate scope{r.lanes[0]->gate};
    r.fx[0]->request(tk);
  };
  r.fx[0]->f = [](value_inlet& in, value_outlet& out, const token_request& tk) {
    for(auto& v : in->get_data())
      if(v.timestamp >= tk.start_sample
         && v.timestamp < tk.start_sample + tk.length_sample)
        out->write_value(ossia::convert<float>(v.value) + 100.f, v.timestamp);
  };
  r.source->f = [](auto&, value_outlet& out, const token_request&) {
    for(int i : {100, 250, 450})
      out->write_value(float(i), i);
  };
  r.heard.clear();
  r.source->request(whole);
  r.sink->request(whole);
  r.grid->begin_gates();
  play(0, 200, false);
  play(200, 400, true);
  play(400, 512, true);
  r.g->state(r.e);
  r.e.commit();
  for(auto [at, v] : r.heard)
    UNSCOPED_INFO(at - t << " " << v);
  CHECK(
      r.heard
      == std::vector<std::pair<int64_t, float>>{
          {t + 100, 100.f}, {t + 250, 350.f}, {t + 450, 550.f}});
}

TEST_CASE("effect lanes: a lane that is off writes to no address", "[effects]")
{
  ossia::net::generic_device dev{
      std::make_unique<ossia::net::multiplex_protocol>(), "dev"};
  auto& node = ossia::net::create_node(dev, "/x");
  auto& param = *node.create_parameter(ossia::val_type::FLOAT);
  std::vector<float> got;
  param.add_callback(
      [&](const ossia::value& v) { got.push_back(ossia::convert<float>(v)); });

  value_rig r{{pattern({steps("-1--")})}, 1};
  r.e.register_device(&dev);
  r.e.apply_device_changes();

  // Not on the way of the signal: it may run before the grid.
  auto lfo = std::make_shared<lambda_node<value_inlet, value_outlet>>();
  lfo->out.address = &param;
  lfo->f = [](auto&, value_outlet& out, const token_request& tk) {
    for(int64_t t = 0; t < buffer; t += 100)
      out->write_value(float(tk.prev_date.impl + t), t);
  };
  r.add(lfo);
  while(r.date < 4500)
  {
    {
      request_gate scope{r.lanes[0]->gate};
      lfo->request(r.token());
    }
    r.tick();
  }
  REQUIRE(!got.empty());
  CHECK(got.front() >= 1500.f);
  CHECK(got.back() < 3000.f);
}

TEST_CASE("effect lanes: a node writes through the gate of its last request", "[effects]")
{
  step_gate outer, inner;
  lambda_node<value_inlet, value_outlet> n;
  token_request tk;
  tk.date = ossia::time_value{buffer};

  n.request(tk);
  CHECK(n.address_gate == nullptr);
  {
    request_gate a{outer};
    n.request(tk);
    CHECK(n.address_gate == &outer);
    {
      request_gate b{inner};
      n.request(tk);
      CHECK(n.address_gate == &inner);
    }
    n.request_restart();
    n.request(tk);
    CHECK(n.address_gate == &outer);
    CHECK(n.requested_tokens.back().restarts);
    n.request(tk);
    CHECK(!n.requested_tokens.back().restarts);
  }
  CHECK(!request_gate::any());
  n.request(tk);
  CHECK(n.address_gate == nullptr);
  CHECK(!n.requested_tokens.back().restarts);
  n.request_restart();
  n.request(tk);
  CHECK(n.address_gate == nullptr);
  CHECK(n.requested_tokens.back().restarts);
  CHECK(n.requested_tokens.size() == 7);
}

TEST_CASE("effect lanes: textures and geometries are only forwarded", "[effects]")
{
  const int kind = GENERATE(int(texture_port::which), int(geometry_port::which));
  effect_grid_node grid{std::make_shared<effect_routing>()};
  REQUIRE(int(grid.out[kind]->which()) == kind);
  CHECK(grid.forwarded_inlet(*grid.out[kind]) == grid.in[kind].get());
  // Audio is in the port.
  CHECK(!grid.forwarded_inlet(*grid.out[audio_port::which]));

  auto feed = make_effect_feed(kind, std::make_shared<effect_lane>(1));
  REQUIRE(feed);
  CHECK(feed->forwarded_inlet(*feed->root_outputs()[0]) == feed->root_inputs()[0]);

  auto output = make_effect_output(std::make_shared<effect_routing>());
  CHECK(
      output->forwarded_inlet(*output->root_outputs()[kind])
      == output->root_inputs()[effect_kinds + kind]);
}

//! A lane that hears notes and makes sound, along with what comes from outside.
struct synth_rig : midi_rig
{
  using synth_t = lambda_node<midi_inlet, audio_outlet>;
  struct player
  {
    std::shared_ptr<synth_t> node = std::make_shared<synth_t>();
    std::vector<event> given;
    std::vector<int> velocities;
    int sounding{};
  };
  std::vector<std::shared_ptr<player>> players;
  std::shared_ptr<lambda_node<audio_inlet, audio_outlet>> speaker
      = std::make_shared<lambda_node<audio_inlet, audio_outlet>>();
  std::shared_ptr<lambda_node<audio_inlet, audio_outlet>> line
      = std::make_shared<lambda_node<audio_inlet, audio_outlet>>();
  std::vector<double> sound;
  double dry{};

  synth_rig(std::vector<effect_pattern> p, int count, bool parallel = false)
      : midi_rig{std::move(p), count, parallel}
  {
    constexpr int audio = audio_port::which, midi = midi_port::which;
    fx.clear();
    chain.outputs |= 1 << audio;
    for(int i = 0; i < count; i++)
    {
      auto pl = std::make_shared<player>();
      players.push_back(pl);
      // As many ones as there are notes
      pl->node->f = [pl = pl.get()](
                        midi_inlet& in, audio_outlet& out, const token_request& tk) {
        out->set_channels(1);
        auto& c = out->channel(0);
        c.resize(buffer);
        std::size_t next = 0;
        for(int s = 0; s < buffer; s++)
        {
          for(; next < in->messages.size() && in->messages[next].timestamp <= s; next++)
          {
            const auto& m = in->messages[next];
            const auto t = text(m);
            pl->given.emplace_back(tk.prev_date.impl + m.timestamp, t);
            if(t.starts_with("on"))
              pl->velocities.push_back(m.data[0] & 0x7F);
            pl->sounding += t.starts_with("on") ? 1 : t.starts_with("off") ? -1 : 0;
          }
          c[s] = pl->sounding;
        }
      };
      add(pl->node);
      auto mix = make_effect_mix(audio, lanes[i], routing);
      nodes.push_back(mix);
      add(mix);
      auto& l = chain.lanes[i];
      l.signals[midi].mix = {};
      l.signals[midi].in_node = pl->node;
      l.signals[midi].in = &pl->node->in;
      l.signals[audio].mix = mix;
      l.signals[audio].out_node = pl->node;
      l.signals[audio].out = &pl->node->out;
      lanes[i]->cut = lane_cut::input;
    }
    line->f = [this](auto&, audio_outlet& out, const token_request&) {
      out->set_channels(1);
      out->channel(0).assign(buffer, dry);
    };
    speaker->f = [this](audio_inlet& in, auto&, const token_request&) {
      const auto at = sound.size();
      sound.resize(at + buffer);
      if(in->channels() > 0)
        std::copy_n(in->channel(0).begin(), buffer, sound.begin() + at);
    };
    add(speaker);
    add(line);
    cable(line, &line->out, grid, grid->in[audio].get());
    cable(output, output->root_outputs()[audio], speaker, &speaker->in);
    reconnect();
  }

  void run_to(int64_t to)
  {
    while(date < to)
    {
      const auto tk = token();
      line->request(tk);
      speaker->request(tk);
      for(auto& p : players)
        p->node->request(tk);
      tick();
    }
  }
};

TEST_CASE("effect lanes, notes to sound: a held chord is played by each step", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  synth_rig r{{pattern({steps("-1-1")})}, 1, parallel};
  auto loud = note(true, 64, 200);
  loud.data[0] = cmidi2_ump_midi1_note_on(0, 0, 64, 33);
  r.to_play = {note(true, 60, 100), loud, note(false, 60, 5000), note(false, 64, 7000)};
  r.dry = 0.25;
  r.run_to(12000);
  CHECK(
      r.players[0]->given
      == std::vector<event>{
          {1500, "on 60"}, {1500, "on 64"}, {3000, "off 60"}, {3000, "off 64"},
          {4500, "on 60"}, {4500, "on 64"}, {5000, "off 60"}, {6000, "off 64"}});
  CHECK(r.players[0]->velocities == std::vector<int>{100, 33, 100, 33});
  CHECK(r.players[0]->sounding == 0);
  // The notes go on after the lane
  CHECK(
      r.heard
      == std::vector<event>{
          {100, "on 60"}, {200, "on 64"}, {5000, "off 60"}, {7000, "off 64"}});
  // The sound is added to the one that comes in, which is left as it was
  CHECK(r.sound[1000] == 0.25);
  CHECK(std::abs(r.sound[2000] - 2.25) < 1e-9);
  CHECK(std::abs(r.sound[3500] - 0.25) < 1e-9);
  CHECK(std::abs(r.sound[5500] - 1.25) < 1e-9);
}

TEST_CASE("effect lanes, notes to sound: each hit of a ratchet plays the chord", "[effects]")
{
  auto p = pattern({steps("1---")});
  p.lanes[0].steps[0].ratchet = 2;
  synth_rig r{{p}, 1};
  r.to_play = {note(true, 60, 6000 - 100)};
  r.run_to(6000 + 3000);
  CHECK(
      r.players[0]->given
      == std::vector<event>{
          {6000, "on 60"}, {6750, "off 60"}, {6750, "on 60"}, {7500, "off 60"}});
}

TEST_CASE("effect lanes, notes to sound: what is played on the edges of a step", "[effects]")
{
  synth_rig r{{pattern({steps("-1--")})}, 1};
  SECTION("on its first sample, once")
  {
    r.to_play = {note(true, 60, 1500), note(false, 60, 2000)};
    r.run_to(4000);
    CHECK(r.players[0]->given == std::vector<event>{{1500, "on 60"}, {2000, "off 60"}});
  }
  SECTION("released on its first sample, not at all")
  {
    r.to_play = {note(true, 60, 100), note(false, 60, 1500)};
    r.run_to(4000);
    CHECK(r.players[0]->given.empty());
  }
  SECTION("played again on its first sample, once")
  {
    r.to_play = {note(true, 60, 100), note(false, 60, 1500), note(true, 60, 1500)};
    r.run_to(4000);
    CHECK(r.players[0]->given == std::vector<event>{{1500, "on 60"}, {3000, "off 60"}});
  }
  SECTION("on its last sample, not at all")
  {
    r.to_play = {note(true, 60, 3000)};
    r.run_to(4000);
    CHECK(r.players[0]->given.empty());
  }
}

TEST_CASE("effect lanes, notes to sound: a channel told to be silent is not played again", "[effects]")
{
  const int silence = GENERATE(120, 123);
  synth_rig r{{pattern({steps("-1-1")})}, 1};
  auto other = note(true, 64, 100);
  other.data[0] |= 1 << 16;
  const auto of_first = [&] {
    auto res = r.players[0]->given;
    std::erase_if(res, [](const event& e) { return e.second.ends_with("64"); });
    return res;
  };
  SECTION("while the lane is closed")
  {
    r.to_play = {note(true, 60, 100), other, cc(silence, 0, 200)};
    r.run_to(6000);
    CHECK(
        of_first()
        == std::vector<event>{{200, "cc " + std::to_string(silence)}});
    std::erase_if(r.players[0]->given, [](auto& e) { return e.second.starts_with("cc"); });
    CHECK(
        r.players[0]->given
        == std::vector<event>{
            {1500, "on 64"}, {3000, "off 64"}, {4500, "on 64"}, {6000, "off 64"}});
  }
  SECTION("on the first sample of a step")
  {
    r.to_play = {note(true, 60, 100), cc(silence, 0, 1500)};
    r.run_to(6000);
    std::erase_if(r.players[0]->given, [](auto& e) { return e.second.starts_with("cc"); });
    CHECK(of_first().empty());
  }
  SECTION("while it is open: what the lane got still ends, once")
  {
    r.to_play = {note(true, 60, 100), cc(silence, 0, 2000), note(true, 62, 2500)};
    r.run_to(6500);
    std::erase_if(r.players[0]->given, [](auto& e) { return e.second.starts_with("cc"); });
    CHECK(
        of_first()
        == std::vector<event>{
            {1500, "on 60"},
            {2500, "on 62"},
            {3000, "off 60"},
            {3000, "off 62"},
            {4500, "on 62"},
            {6000, "off 62"}});
  }
}

TEST_CASE("effect lanes, notes to sound: nothing stays when a step is cut short", "[effects]")
{
  synth_rig r{{pattern({steps("1222")}), pattern({steps("----")})}, 1};
  r.to_play = {note(true, 60, 100), note(true, 64, 100)};
  r.run_to(1000);
  REQUIRE(r.players[0]->sounding == 2);
  SECTION("muted")
  {
    r.lanes[0]->enabled = false;
  }
  SECTION("another pattern")
  {
    r.grid->switch_rate = 0.f;
    r.grid->select_pattern(1);
  }
  SECTION("its steps taken away")
  {
    std::vector patterns{pattern({steps("----")})};
    auto lanes = r.lanes;
    r.grid->replace(lanes, patterns);
  }
  r.run_to(r.date + 7000);
  CHECK(r.players[0]->sounding == 0);
}

TEST_CASE("effect lanes, notes to sound: without held notes, only new ones", "[effects]")
{
  synth_rig r{{pattern({steps("-1--")})}, 1};
  r.lanes[0]->held_notes = false;
  r.to_play = {note(true, 60, 100), note(true, 64, 2000)};
  r.run_to(4000);
  CHECK(r.players[0]->given == std::vector<event>{{2000, "on 64"}, {3000, "off 64"}});
}

TEST_CASE("effect lanes, notes to sound: two sources in one step are both heard", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  synth_rig r{{pattern({steps("1---"), steps("1---")})}, 2, parallel};
  r.lanes[1]->volume = 0.5f;
  r.dry = 0.25;
  r.to_play = {note(true, 60, 10)};
  r.run_to(3000);
  CHECK(std::abs(r.sound[1000] - 1.75) < 1e-6);
  CHECK(std::abs(r.sound[2000] - 0.25) < 1e-6);
}

TEST_CASE("effect lanes, MIDI: what a lane plays is added to what goes on", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  midi_rig r{{pattern({steps("1---")})}, 1, parallel};
  r.fx[0]->f = [](midi_inlet&, midi_outlet& out, const token_request& tk) {
    if(tk.prev_date.impl == 0)
      out->messages.push_back(note(true, 72, 200));
  };
  r.chain.lanes[0].signals[midi_port::which].feed = {};
  r.chain.lanes[0].signals[midi_port::which].in_node = {};
  r.chain.lanes[0].signals[midi_port::which].in = {};
  r.reconnect();
  r.to_play = {note(true, 60, 100), note(false, 60, 1000), note(true, 62, 2000)};
  r.run_to(3000);
  CHECK(
      r.heard
      == std::vector<event>{
          {100, "on 60"},
          {200, "on 72"},
          {1000, "off 60"},
          {1500, "off 72"},
          {2000, "on 62"}});
}

TEST_CASE("effect lanes, notes to sound: an effect in parallel leaves sources alone", "[effects]")
{
  // The first lane replaces the sound by nothing, the second one adds to it.
  synth_rig r{{pattern({steps("1---"), steps("-1--")})}, 2, true};
  auto fx = std::make_shared<lambda_node<audio_inlet, audio_outlet>>();
  fx->f = [](auto&, auto&, auto&) { };
  r.add(fx);
  constexpr int audio = audio_port::which;
  auto feed = make_effect_feed(audio, r.lanes[0]);
  r.nodes.push_back(feed);
  r.add(feed);
  r.chain.lanes[0].signals[audio].feed = feed;
  r.chain.lanes[0].signals[audio].in_node = fx;
  r.chain.lanes[0].signals[audio].in = &fx->in;
  r.chain.lanes[0].signals[audio].out_node = fx;
  r.chain.lanes[0].signals[audio].out = &fx->out;
  r.reconnect();
  r.dry = 0.25;
  r.run_to(4000);
  CHECK(std::abs(r.sound[1000]) < 1e-9);
  CHECK(std::abs(r.sound[2000] - 0.25) < 1e-9);
}

TEST_CASE("effect lanes: what a lane is cabled to changes while it plays", "[effects]")
{
  constexpr int midi = midi_port::which;
  synth_rig r{{pattern({steps("1222")})}, 1};
  r.to_play = {note(true, 60, 100), note(false, 60, 2000)};
  r.run_to(1000);
  REQUIRE(r.players[0]->sounding == 1);
  // It gives notes as well from here on: they are no longer started again.
  r.chain.lanes[0].signals[midi].mix = r.nodes[1];
  r.chain.lanes[0].signals[midi].out_node = {};
  r.chain.lanes[0].signals[midi].out = {};
  r.reconnect();
  CHECK(r.lanes[0]->replaces(midi));
  r.run_to(3000);
  CHECK(r.players[0]->given == std::vector<event>{{100, "on 60"}, {2000, "off 60"}});
  CHECK(r.players[0]->sounding == 0);
}

TEST_CASE("effect lanes: what else a graph makes is added to its output", "[effects]")
{
  audio_rig r{{pattern({steps("1222")})}, 1};
  auto more = std::make_shared<lambda_node<audio_inlet, audio_outlet>>();
  more->f = [](auto&, audio_outlet& out, const token_request&) {
    out->set_channels(2);
    for(int c = 0; c < 2; c++)
      out->channel(c).assign(buffer, 0.25);
  };
  r.add(more);
  auto& s = r.chain.lanes[0].signals[audio_port::which];
  s.more_node = more;
  s.more = &more->out;
  SECTION("along with it") { }
  SECTION("alone")
  {
    s.out_node = {};
    s.out = {};
  }
  r.reconnect();
  const auto run_to = [&](int64_t to) {
    while(r.date < to)
    {
      more->request(r.token());
      r.tick();
    }
    return r.heard[0].back();
  };
  CHECK(std::abs(run_to(2000) - 0.25) < 1e-9);
  s.more_node = {};
  s.more = {};
  r.reconnect();
  CHECK(std::abs(run_to(4000)) < 1e-9);
}

TEST_CASE("effect lanes: a lane that is cabled to nothing changes nothing", "[effects]")
{
  const bool parallel = GENERATE(false, true);
  audio_rig r{{pattern({steps("1222")})}, 1, parallel};
  r.chain.lanes[0].signals = {};
  r.reconnect();
  r.run_to(3000);
  for(std::size_t i = 0; i < r.heard[0].size(); i++)
    REQUIRE(r.heard[0][i] == audio_rig::signal(i, 0));
}

TEST_CASE("effect lanes, values: only what opens or closes sends them again", "[effects]")
{
  auto p = pattern({steps("11--")});
  p.lanes[0].steps[0].velocity = 0.5f;
  value_rig r{{p}, 1};
  r.to_play = {{100, 1.f}};
  r.run_to(4000);
  CHECK(r.heard == value_list{{100, 101.f}, {3000, 1.f}});
}

TEST_CASE("effect lanes: the notes held of a stream are given back as they were", "[effects]")
{
  step_detail::held_notes held;
  step_detail::midi_messages out;
  libremidi::ump m;
  cmidi2_reverse(cmidi2_ump_midi2_note_on(3, 5, 70, 0, 0x1234, 0), m.data);
  held.track(m);
  held.track(note(true, 20, 0));
  held.play(out, 42);
  REQUIRE(out.size() == 2);
  CHECK(out[0].data[0] == note(true, 20, 0).data[0]);
  CHECK(out[1].data[0] == m.data[0]);
  CHECK(out[1].data[1] == m.data[1]);
  CHECK(out[1].timestamp == 42);
}

TEST_CASE("effect lanes: the same at every buffer size", "[effects][buffers]")
{
  constexpr int64_t end = 21000;
  const int size = GENERATE(1, 17, 37, 64, 480, 2048, 4096);
  const int seed = GENERATE(range(0, 8));
  INFO("buffers of " << size << ", seed " << seed);
  std::mt19937 random(seed);
  const auto pick = [&](int n) { return int(random() % n); };

  auto p = pattern({}, 4 + pick(13));
  for(int l = 0; l < 2; l++)
  {
    std::string s = "1";
    while(int(s.size()) < p.length)
      s += pick(3) == 0 ? '-' : pick(2) == 0 || s.back() == '-' ? '1' : '2';
    auto& lane = p.lanes.emplace_back(steps(s));
    for(auto& st : lane.steps)
    {
      if(seed & 1 && pick(3) == 0)
      {
        st.ratchet = 1 + pick(4);
        st.gate = 0.25f * (1 + pick(4));
      }
      if(seed & 2 && pick(3) == 0)
        st.offset = 0.125f * (pick(7) - 3);
    }
  }
  const float swing = seed & 4 ? 0.1f * (1 + pick(6)) : 0.f;
  const bool parallel = pick(2);
  const float level = std::array{0.f, 0.4f, 1.f}[pick(3)];

  std::vector<std::pair<int64_t, float>> values;
  for(int64_t t = 5; t < end; t += 200 + pick(3000))
    values.push_back({t, float(values.size() + 1)});
  std::vector<libremidi::ump> notes;
  for(int64_t t = 5; t < end; t += 200 + pick(3000))
  {
    const int pitch = 40 + pick(40);
    notes.push_back(note(true, pitch, t));
    notes.push_back(note(false, pitch, t + 100 + pick(2500)));
  }
  std::ranges::stable_sort(notes, {}, [](auto& m) { return m.timestamp; });

  const auto play = [&](auto& r) {
    r.grid->set_input_level(level);
    r.grid->set_swing(swing);
    r.run_to(end);
  };
  const auto sorted = [&](auto heard) {
    std::erase_if(heard, [&](auto& e) { return e.first >= end; });
    std::ranges::stable_sort(heard);
    return heard;
  };
  const auto play_values = [&](int frames) {
    value_rig r{{p}, 2, parallel, frames};
    r.to_play = values;
    play(r);
    return sorted(r.heard);
  };
  const auto play_notes = [&](int frames) {
    midi_rig r{{p}, 2, parallel, frames};
    r.to_play = notes;
    play(r);
    return sorted(r.heard);
  };
  const auto play_sound = [&](int frames) {
    audio_rig r{{p}, 2, parallel, frames};
    audio_rig::gain(*r.fx[1], 3.);
    play(r);
    r.heard[0].resize(end);
    return r.heard[0];
  };
  CHECK(play_values(size) == play_values(buffer));
  CHECK(play_notes(size) == play_notes(buffer));
  const auto sound = play_sound(size), expected = play_sound(buffer);
  double worst = 0.;
  for(int64_t i = 0; i < end; i++)
    worst = std::max(worst, std::abs(sound[i] - expected[i]));
  CHECK(worst < 1e-6);
}

TEST_CASE("effect lanes: one that always plays is open whatever its steps", "[effects]")
{
  audio_rig r{{pattern({steps("1---")})}, 1};
  r.lanes[0]->plays = lane_plays::always;
  std::vector<std::pair<int64_t, bool>> told;
  int64_t closed = 0;
  while(r.date < 7 * sixteenth)
  {
    const auto at = r.date;
    r.tick();
    for(const auto& b : r.lanes[0]->blocks)
      told.emplace_back(at + b.sample, b.start);
    closed += !r.lanes[0]->gate.on();
  }
  CHECK(closed == 0);
  CHECK(
      told
      == std::vector<std::pair<int64_t, bool>>{
          {0, true}, {sixteenth, false}, {4 * sixteenth, true}, {5 * sixteenth, false}});
  CHECK(std::abs(r.heard[0][3 * sixteenth]) < 1e-9);
  r.lanes[0]->enabled = false;
  r.run_to(r.date + 2048);
  CHECK(!r.lanes[0]->gate.on());
}

TEST_CASE("effect lanes: what opens in a buffer is asked to run in it", "[effects]")
{
  const unsigned seed = GENERATE(range(0, 60));
  std::minstd_rand rng{seed + 1};
  const auto pick = [&](int n) { return int(rng() % n); };
  auto p = pattern({steps("1-------1-------"), steps("----------------")});
  for(auto& s : p.lanes[0].steps)
  {
    s.offset = seed % 3 == 0 ? 0.f : 0.125f * (pick(7) - 3);
    s.offset_random = seed % 3 == 2 ? 0.1f * pick(5) : 0.f;
    if(pick(6) == 0)
      s.state = effect_step::on;
    s.ratchet = uint8_t(1 + pick(3));
    s.gate = 0.25f * (1 + pick(4));
    s.chance = pick(4) ? 1.f : 0.5f;
  }
  p.lanes[0].length = seed % 5 == 4 ? 7 : 0;
  audio_rig r{{p, pattern({steps("----1---"), steps("1")}, 8)}, 2, false, seed % 2 ? 64 : buffer};
  r.grid->swing = seed % 4 == 1 ? 1.f : 0.f;
  for(auto& l : r.lanes)
    l->plays = lane_plays::steps;

  int asked = 0, buffers = 0;
  while(r.date < 64 * sixteenth)
  {
    if(r.date > 40 * sixteenth && r.grid->current_pattern == 0)
      r.grid->select_pattern(1);
    const auto tk = r.token();
    r.grid->begin_gates();
    const bool needed[]{r.grid->needs(*r.lanes[0], tk), r.grid->needs(*r.lanes[1], tk)};
    asked += needed[0];
    buffers++;
    r.tick();
    for(int i = 0; i < 2; i++)
    {
      const auto& g = r.lanes[i]->gate;
      const bool opened = g.on() || ossia::any_of(g.changes(), [](auto& c) { return c.on; });
      CAPTURE(seed, r.date, i);
      CHECK((needed[i] || !opened));
    }
  }
  CHECK(asked < buffers);

  r.lanes[0]->enabled = false;
  r.run_to(r.date + 4 * r.frames);
  r.grid->begin_gates();
  CHECK_FALSE(r.grid->needs(*r.lanes[0], r.token()));
}
