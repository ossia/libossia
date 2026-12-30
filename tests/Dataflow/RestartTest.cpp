// A clip sent back to its start inside a buffer, several times: what each run
// plays is compared, sample by sample, with a clip of its own that plays only
// that run, and with runs rendered in buffers of their own.
#define DR_WAV_IMPLEMENTATION 1
#include "ClipSession.hpp"

#include <ossia/dataflow/nodes/automation.hpp>
#include <ossia/dataflow/nodes/gradient.hpp>
#include <ossia/editor/curve/curve_segment/linear.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>

#include <algorithm>
#include <functional>

using namespace clip_session;

namespace
{
//! One clip started at each date, and as many clips that each play one run:
//! what both put out, in order.
template <typename Process, typename Make>
void check_value_runs(Make make, const std::function<void(int)>& before_run = {})
{
  const auto played = std::make_unique<session>();
  auto& s = *played;
  auto& itv = s.add_interval(rate);
  const auto restarted = s.add_values<Process>(itv, make());
  time_interval* runs[3];
  std::shared_ptr<value_sink> sinks[3];
  for(int i = 0; i < 3; i++)
  {
    runs[i] = &s.add_interval(rate);
    sinks[i] = s.add_values<Process>(*runs[i], make());
  }
  s.start();
  const int64_t dates[]{100, 6 * frames + 300, 6 * frames + 401};
  if(before_run)
    before_run(0);
  s.launch(itv, dates[0]);
  s.launch(*runs[0], dates[0]);
  s.tick_to(6 * frames);
  if(before_run)
    before_run(1);
  for(int i : {1, 2})
  {
    s.launch(itv, dates[i]);
    s.stop(*runs[i - 1], dates[i]);
    s.launch(*runs[i], dates[i]);
  }
  s.tick_to(9 * frames);

  std::vector<std::pair<int64_t, ossia::value>> expected;
  for(auto& sink : sinks)
    expected.insert(expected.end(), sink->out.begin(), sink->out.end());
  std::stable_sort(expected.begin(), expected.end(), [](auto& a, auto& b) {
    return a.first < b.first;
  });
  REQUIRE(restarted->out.size() == expected.size());
  CHECK(restarted->out == expected);
  // Each run gives a value at its own sample.
  for(auto date : dates)
    CHECK(ossia::any_of(
        restarted->out, [=](const auto& v) { return v.first == date; }));
  s.sc->stop();
}
}

TEST_CASE("Two restarts of a playing sound in one buffer", "[dataflow][restart][sound]")
{
  const auto sound = make_sound(4 * rate);
  for(const auto& [name, mode, tempo] : sound_modes)
  {
    INFO(name);
    const auto played = std::make_unique<session>();
    auto& s = *played;
    auto restarted = s.add_clip(make_sound_node(sound, mode, tempo));
    session::clip runs[3];
    for(auto& r : runs)
      r = s.add_clip(make_sound_node(sound, mode, tempo));
    s.start();
    s.launch(*restarted.itv, 100);
    s.launch(*runs[0].itv, 100);
    s.tick_to(10 * frames);

    const int64_t first = 10 * frames + 300, second = 10 * frames + 401;
    s.launch(*restarted.itv, first);
    s.launch(*restarted.itv, second);
    s.stop(*runs[0].itv, first);
    s.launch(*runs[1].itv, first);
    s.stop(*runs[1].itv, second);
    s.launch(*runs[2].itv, second);
    s.tick_to(30 * frames);

    std::vector<double> expected(std::size_t(30 * frames));
    for(auto& r : runs)
      for(std::size_t i = 0; i < expected.size(); i++)
        expected[i] += r.sink->out[i];
    if(mode == audio_stretch_mode::RubberBandStandardHQ)
    {
      // R3Stretcher::reset() keeps some of its analysis of what it played: a
      // stretcher used before starts at the same sample as a new one, and
      // differs from it by a residue.
      double error = 0., energy = 0.;
      for(std::size_t i = first; i < expected.size(); i++)
      {
        error += std::pow(expected[i] - restarted.sink->out[i], 2);
        energy += expected[i] * expected[i];
      }
      const double residue = 10. * std::log10(error / energy);
      INFO("residue: " << residue << " dB");
      CHECK(residue < -30.);
    }
    else
    {
      CHECK(first_difference(restarted.sink->out, expected) == -1);
    }

    // Each run is heard where it should be.
    CHECK(runs[1].sink->out[first - 1] == 0.);
    CHECK(runs[2].sink->out[second - 1] == 0.);
    CHECK(runs[2].sink->out[second + 2000] != 0.);
    if(mode == audio_stretch_mode::None)
    {
      CHECK(restarted.sink->out[first - 301] == sound[0][first - 301 - 100]);
      CHECK(restarted.sink->out[first] == sound[0][0]);
      CHECK(restarted.sink->out[second] == sound[0][0]);
      CHECK(restarted.sink->out[second + 1000] == sound[0][1000]);
    }
    s.sc->stop();
  }
}

TEST_CASE("A clip that loops, plays faster or is nested restarts at its sample",
          "[dataflow][restart][sound]")
{
  const auto sound = make_sound(4 * rate);
  const bool nested = GENERATE(false, true);
  const bool loops = GENERATE(false, true);
  const double speed = GENERATE(1., 1.5);
  const auto mode = GENERATE(audio_stretch_mode::None, audio_stretch_mode::Repitch);
  INFO("nested " << nested << " loops " << loops << " speed " << speed << " mode "
                 << int(mode));
  if(nested && loops)
    return;

  const auto played = std::make_unique<session>();
  auto& s = *played;
  session::clip clips[4];
  for(auto& c : clips)
  {
    auto node = make_sound_node(sound, mode, 120.);
    c = nested ? s.add_nested_clip(node) : s.add_clip(node);
    c.itv->set_speed(speed);
    if(loops)
    {
      auto& process = *c.itv->get_time_processes()[0];
      process.set_loops(true);
      process.set_loop_duration(samples(90));
      process.set_start_offset(samples(30));
    }
  }
  s.start();
  const int64_t dates[]{100, 5 * frames + 211, 5 * frames + 401};
  for(auto d : dates)
    s.launch(*clips[0].itv, d);
  for(int i = 0; i < 3; i++)
  {
    s.launch(*clips[1 + i].itv, dates[i]);
    if(i < 2)
      s.stop(*clips[1 + i].itv, dates[i + 1]);
  }
  s.tick_to(12 * frames);

  std::vector<double> expected(std::size_t(12 * frames));
  for(int k = 1; k < 4; k++)
    for(std::size_t i = 0; i < expected.size(); i++)
      expected[i] += clips[k].sink->out[i];
  CHECK(first_difference(clips[0].sink->out, expected) == -1);
  CHECK(clips[3].sink->out[dates[2] - 1] == 0.);
  CHECK(clips[3].sink->out[dates[2] + 60] != 0.);
  if(mode == audio_stretch_mode::None && speed == 1.)
  {
    const int64_t from = loops ? 30 : 0;
    CHECK(clips[0].sink->out[dates[2]] == sound[0][from]);
    CHECK(clips[0].sink->out[dates[2] + 50] == sound[0][from + 50]);
  }
  s.sc->stop();
}

TEST_CASE(
    "Runs in one buffer are those rendered in buffers of their own",
    "[dataflow][restart][sound]")
{
  const auto sound = make_sound(4 * rate);
  for(const auto& [name, mode, tempo] : sound_modes)
  {
    INFO(name);
    const auto run = [&](nodes::sound_ref& n, execution_state& e, int64_t from, int start,
                         int length, bool jump, int buffer) {
      e.bufferSize = buffer;
      token_request tk{};
      tk.prev_date = samples(from);
      tk.date = samples(from + length);
      tk.offset = samples(start);
      tk.speed = 1.;
      tk.tempo = 120.;
      tk.start_sample = start;
      tk.length_sample = length;
      tk.discontinuity = jump;
      n.run(tk, exec_state_facade{&e});
    };
    const auto played = std::make_unique<session>();
    auto& s = *played;
    auto together = make_sound_node(sound, mode, tempo);
    auto apart = make_sound_node(sound, mode, tempo);
    struct piece
    {
      int64_t from;
      int length;
      bool jump;
    };
    std::vector<std::vector<piece>> buffers{
        {{0, 512, true}},
        {{512, 200, false}, {0, 100, true}, {7000, 212, true}},
        {{7212, 512, false}},
        {{7724, 512, false}}};
    std::vector<double> a, b;
    for(auto& buffer : buffers)
    {
      together->audio_out->get().clear();
      int start = 0;
      for(auto& p : buffer)
      {
        run(*together, s.e, p.from, start, p.length, p.jump, frames);
        start += p.length;

        apart->audio_out->get().clear();
        run(*apart, s.e, p.from, 0, p.length, p.jump, p.length);
        auto& c = apart->audio_out->channel(0);
        b.insert(b.end(), c.begin(), c.begin() + p.length);
      }
      auto& c = together->audio_out->channel(0);
      a.insert(a.end(), c.begin(), c.begin() + frames);
    }
    CHECK(first_difference(a, b) == -1);
  }
}

TEST_CASE("Two restarts of a playing MIDI clip in one buffer", "[dataflow][restart][midi]")
{
  const auto played = std::make_unique<session>();
  auto& s = *played;
  auto midi = std::make_shared<nodes::midi>(16);
  nodes::midi::note_set notes;
  notes.insert({samples(0), samples(rate), 60, 100});
  notes.insert({samples(50), samples(20), 62, 100});
  midi->set_notes(std::move(notes));
  auto& itv = s.add_interval();
  auto sink = s.add_midi(itv, midi);
  s.start();
  s.launch(itv, 0);
  s.tick_to(4 * frames);

  const int64_t a = 4 * frames + 300, b = 4 * frames + 400;
  s.launch(itv, a);
  s.launch(itv, b);
  s.tick_to(8 * frames);
  const int64_t end = 8 * frames + 33;
  s.stop(itv, end);
  s.tick_to(10 * frames);

  using ev = midi_sink::event;
  const std::vector<ev> expected{
      {0, true, 60},      {50, true, 62},     {70, false, 62},
      {a, false, 60},     {a, true, 60},      {a + 50, true, 62},
      {a + 70, false, 62}, {b, false, 60},     {b, true, 60},
      {b + 50, true, 62}, {b + 70, false, 62}, {end - 1, false, 60}};
  REQUIRE(sink->out.size() == expected.size());
  for(std::size_t i = 0; i < expected.size(); i++)
  {
    INFO(i);
    CHECK(sink->out[i].date == expected[i].date);
    CHECK(sink->out[i].on == expected[i].on);
    CHECK(sink->out[i].note == expected[i].note);
  }
  s.sc->stop();
}

TEST_CASE(
    "A MIDI clip restarted while it is silent plays from there afterwards",
    "[dataflow][restart][midi][bypass]")
{
  for(bool bypass : {false, true})
  {
    INFO((bypass ? "bypassed" : "muted"));
    const auto played = std::make_unique<session>();
    auto& s = *played;
    auto midi = std::make_shared<nodes::midi>(16);
    nodes::midi::note_set notes;
    notes.insert({samples(0), samples(100), 60, 100});
    notes.insert({samples(5000), samples(100), 62, 100});
    notes.insert({samples(9000), samples(100), 64, 100});
    midi->set_notes(std::move(notes));
    auto& itv = s.add_interval();
    auto sink = s.add_midi(itv, midi);
    const auto silence = [&](bool b) { bypass ? midi->set_bypass(b) : midi->set_mute(b); };
    s.start();
    s.launch(itv, 0);
    s.tick_to(12 * frames);
    CHECK(sink->out.size() == 4);
    sink->out.clear();

    silence(true);
    s.tick_to(13 * frames);
    const int64_t at = 13 * frames + 100;
    s.launch(itv, at);
    s.tick_to(15 * frames);
    CHECK(sink->out.empty());

    silence(false);
    s.tick_to(40 * frames);
    using ev = midi_sink::event;
    const std::vector<ev> expected{
        {at + 5000, true, 62},
        {at + 5100, false, 62},
        {at + 9000, true, 64},
        {at + 9100, false, 64}};
    CHECK(sink->out == expected);
    s.sc->stop();
  }
}

TEST_CASE(
    "A bypass switched in the buffer of a restart", "[dataflow][restart][midi][bypass]")
{
  const auto played = std::make_unique<session>();
  auto& s = *played;
  auto midi = std::make_shared<nodes::midi>(16);
  nodes::midi::note_set notes;
  notes.insert({samples(0), samples(3 * rate), 60, 100});
  midi->set_notes(std::move(notes));
  auto& itv = s.add_interval();
  auto sink = s.add_midi(itv, midi);
  s.start();
  s.launch(itv, 0);
  s.tick_to(4 * frames);
  using ev = midi_sink::event;
  CHECK(sink->out == std::vector<ev>{{0, true, 60}});
  sink->out.clear();

  midi->set_bypass(true);
  s.launch(itv, 4 * frames + 300);
  s.tick_to(6 * frames);
  CHECK(sink->out == std::vector<ev>{{4 * frames, false, 60}});
  sink->out.clear();

  // Heard again from its last restart on, once, and stopped once
  midi->set_bypass(false);
  const int64_t at = 6 * frames + 300;
  s.launch(itv, at);
  s.tick_to(8 * frames);
  const auto starts = [&](int64_t date) {
    return std::count(sink->out.begin(), sink->out.end(), ev{date, true, 60});
  };
  int sounding = 0;
  for(const auto& e : sink->out)
  {
    sounding = e.on ? sounding + 1 : 0;
    CHECK(sounding <= 1);
  }
  CHECK(sounding == 1);
  CHECK(starts(at) == 1);
  sink->out.clear();
  s.stop(itv, 8 * frames + 10);
  s.tick_to(10 * frames);
  CHECK(sink->out == std::vector<ev>{{8 * frames + 9, false, 60}});
  s.sc->stop();
}

TEST_CASE(
    "A sound that was silent is heard where the timeline is",
    "[dataflow][restart][sound][bypass]")
{
  const auto sound = make_sound(2 * rate);
  const auto wav = make_wav(sound);
  const bool bypass = GENERATE(false, true);
  const bool mapped = GENERATE(false, true);
  INFO((bypass ? "bypassed" : "muted") << (mapped ? ", mapped" : ""));
  const auto played = std::make_unique<session>();
  auto& s = *played;
  std::shared_ptr<graph_node> snd;
  session::clip clip;
  if(mapped)
  {
    auto n = make_mapped_node(wav, audio_stretch_mode::None, 120.);
    clip = s.add_clip(n);
    snd = n;
  }
  else
  {
    auto n = make_sound_node(sound, audio_stretch_mode::None, 120.);
    clip = s.add_clip(n);
    snd = n;
  }
  const auto silence = [&](bool b) { bypass ? snd->set_bypass(b) : snd->set_mute(b); };
  s.start();
  const int64_t at = 100;
  s.launch(*clip.itv, at);
  s.tick_to(4 * frames);
  silence(true);
  s.tick_to(14 * frames);
  silence(false);
  s.tick_to(20 * frames);

  const auto& out = clip.sink->out;
  CHECK(out[12 * frames] == 0.);
  // Past the fade in
  for(int64_t i = 16 * frames; i < 20 * frames; i++)
    REQUIRE(out[i] == double(sound[0][i - at]));
  s.sc->stop();
}

TEST_CASE(
    "A sound is heard at its place when the tempo changed while it was silent",
    "[dataflow][restart][sound][bypass]")
{
  struct kind
  {
    const char* name;
    audio_stretch_mode mode;
    int material_rate;
    double tolerance;
  };
  const auto k = GENERATE(
      kind{"as is", audio_stretch_mode::None, rate, 0.},
      kind{"another rate", audio_stretch_mode::None, 44100, 0.05},
      kind{"follows the tempo", audio_stretch_mode::Repitch, rate, 0.});
  const bool bypass = GENERATE(false, true);
  const bool seeks = GENERATE(false, true);
  INFO(k.name << (bypass ? ", bypassed" : ", muted") << (seeks ? ", moved" : ""));

  // Aperiodic, and close to itself a fraction of a frame away
  audio_array sound;
  sound.resize(1);
  sound[0].resize(2 * rate);
  for(int64_t i = 0; i < 2 * rate; i++)
    sound[0][i] = float(0.5 * std::sin(0.02 * i + 2e-7 * i * i));

  const auto played = std::make_unique<session>();
  auto& s = *played;
  std::shared_ptr<nodes::sound_ref> nodes[2];
  session::clip clips[2];
  for(int i = 0; i < 2; i++)
  {
    auto& n = nodes[i] = make_sound_node(sound, k.mode, 100.);
    n->m_sampler.m_dataSampleRate = k.material_rate;
    n->m_resampler.reset(0, k.mode, 1, k.material_rate, rate);
    clips[i] = s.add_clip(n);
    ossia::curve<int64_t, double> tempo;
    tempo.set_x0(0);
    tempo.set_y0(120.);
    for(auto [frame, bpm] :
        {std::pair{8, 120.}, {9, 90.}, {14, 90.}, {15, 150.}, {4000, 150.}})
      tempo.add_point(
          ossia::curve_segment_linear<double>{}, samples(frame * frames).impl, bpm);
    clips[i].itv->set_tempo_curve(std::move(tempo));
  }
  const auto silence
      = [&](bool b) { bypass ? nodes[0]->set_bypass(b) : nodes[0]->set_mute(b); };
  s.start();
  for(auto& c : clips)
    s.launch(*c.itv, 100);
  s.tick_to(4 * frames);
  silence(true);
  s.tick_to(12 * frames);
  if(seeks)
  {
    for(auto& c : clips)
      c.itv->transport(samples(3 * frames));
  }
  s.tick_to(24 * frames);
  silence(false);
  s.tick_to(34 * frames);

  const auto& out = clips[0].sink->out;
  const auto& expected = clips[1].sink->out;
  CHECK(out[22 * frames] == 0.);
  // A converter goes from one ratio to the next over a buffer: what has played
  // through the changes is not exactly where they put it.
  const auto read = [](auto& n) { return n->m_resampler.next_sample_to_read(); };
  const auto apart = std::abs(read(nodes[0]) - read(nodes[1]));
  INFO(apart << " frames apart");
  if(k.mode == audio_stretch_mode::Repitch)
  {
    CHECK(apart < 100);
    s.sc->stop();
    return;
  }
  // Past the fade in, and what a converter needs to start
  double loudest = 0.;
  for(int64_t i = 28 * frames; i < 34 * frames; i++)
  {
    REQUIRE(std::abs(out[i] - expected[i]) <= k.tolerance);
    loudest = std::max(loudest, std::abs(out[i]));
  }
  CHECK(loudest > 0.3);
  s.sc->stop();
}

TEST_CASE("A long note is taken up again after a mute", "[dataflow][restart][midi]")
{
  const auto played = std::make_unique<session>();
  auto& s = *played;
  auto midi = std::make_shared<nodes::midi>(16);
  nodes::midi::note_set notes;
  notes.insert({samples(0), samples(3 * rate), 60, 100});
  midi->set_notes(std::move(notes));
  auto& itv = s.add_interval();
  auto sink = s.add_midi(itv, midi);
  s.start();
  s.launch(itv, 0);
  s.tick_to(4 * frames);
  midi->set_mute(true);
  s.tick_to(8 * frames);
  sink->out.clear();
  midi->set_mute(false);
  s.tick_to(12 * frames);
  REQUIRE(!sink->out.empty());
  CHECK(sink->out.back() == midi_sink::event{8 * frames, true, 60});
  s.sc->stop();
}

TEST_CASE("Two restarts of a mapped file in one buffer", "[dataflow][restart][sound]")
{
  const auto sound = make_sound(4 * rate);
  const auto wav = make_wav(sound);
  for(const auto& [name, mode, tempo] : sound_modes)
  {
    INFO(name);
    if(mode == audio_stretch_mode::RubberBandStandardHQ)
      continue;
    const auto played = std::make_unique<session>();
    auto& s = *played;
    const auto mapped = s.add_clip(make_mapped_node(wav, mode, tempo));
    const auto in_memory = s.add_clip(make_sound_node(sound, mode, tempo));
    s.start();
    const int64_t second = 10 * frames + 401;
    for(auto* itv : {mapped.itv, in_memory.itv})
      s.launch(*itv, 100);
    s.tick_to(10 * frames);
    for(auto* itv : {mapped.itv, in_memory.itv})
    {
      s.launch(*itv, 10 * frames + 300);
      s.launch(*itv, second);
    }
    s.tick_to(30 * frames);
    CHECK(first_difference(mapped.sink->out, in_memory.sink->out) == -1);
    if(mode == audio_stretch_mode::None)
    {
      CHECK(mapped.sink->out[10 * frames + 300] == sound[0][0]);
      CHECK(mapped.sink->out[second] == sound[0][0]);
      CHECK(mapped.sink->out[second + 1000] == sound[0][1000]);
    }
    s.sc->stop();
  }
}

TEST_CASE("Two restarts of an automation in one buffer", "[dataflow][restart][values]")
{
  check_value_runs<nodes::automation_process>([] {
    auto n = std::make_shared<nodes::automation>();
    auto c = std::make_shared<curve<double, float>>();
    c->set_x0(0.);
    c->set_y0(0.25f);
    c->add_point(curve_segment_linear<float>{}, 1., 1.f);
    n->set_behavior(c);
    return n;
  });
}

TEST_CASE(
    "A curve that starts from the current value reads it again at a restart",
    "[dataflow][restart][values]")
{
  net::generic_device device{"test"};
  auto* p = device.create_child("p")->create_parameter(val_type::FLOAT);
  check_value_runs<nodes::automation_process>(
      [&] {
    auto n = std::make_shared<nodes::float_automation>();
    curve<double, float> c;
    c.set_x0(0.);
    c.set_y0_destination(destination{*p});
    c.add_point(curve_segment_linear<float>{}, 1., 1.f);
    n->set_behavior(std::move(c));
    return n;
  },
      [&](int run) { p->set_value(run == 0 ? 0.75f : 0.125f); });
}

TEST_CASE("Two restarts of a gradient in one buffer", "[dataflow][restart][values]")
{
  net::generic_device device{"test"};
  auto* p = device.create_child("p")->create_parameter(val_type::VEC4F);
  for(bool tween : {false, true})
  {
    INFO("tween " << tween);
    check_value_runs<nodes::gradient_process>(
        [&] {
      auto n = std::make_shared<nodes::gradient>();
      nodes::gradient::grad_type colors;
      colors.insert({tween ? 0.5 : 0., hunter_lab{argb{1.f, 0.f, 1.f, 0.f}}});
      colors.insert({1., hunter_lab{argb{1.f, 1.f, 0.f, 0.f}}});
      n->set_gradient(std::move(colors));
      n->process_dur = samples(rate);
      n->mustTween = tween;
      if(tween)
        n->root_outputs()[0]->address = p;
      return n;
    },
        [&](int run) {
      p->set_value(run == 0 ? make_vec(1.f, 0.f, 0.f, 1.f) : make_vec(1.f, 1.f, 1.f, 1.f));
    });
  }
}

TEST_CASE("An effect after a restarted sound keeps ringing", "[dataflow][restart][fx]")
{
  const auto sound = make_sound(4 * rate);
  const auto played = std::make_unique<session>();
  auto& s = *played;
  auto fx = std::make_shared<delay_node>();
  auto wet = s.add_clip(make_sound_node(sound, audio_stretch_mode::None, 120.), fx);
  auto dry = s.add_clip(make_sound_node(sound, audio_stretch_mode::None, 120.));
  s.start();
  for(auto itv : {wet.itv, dry.itv})
    s.launch(*itv, 0);
  s.tick_to(5 * frames);
  for(auto itv : {wet.itv, dry.itv})
  {
    s.launch(*itv, 5 * frames + 100);
    s.launch(*itv, 5 * frames + 222);
  }
  s.tick_to(12 * frames);

  delay_node reference;
  std::vector<double> expected;
  for(double x : dry.sink->out)
    expected.push_back(reference.process(x));
  CHECK(first_difference(wet.sink->out, expected) == -1);
  s.sc->stop();
}

TEST_CASE("Down, up and down again in one buffer", "[dataflow][restart][scenario]")
{
  const auto sound = make_sound(4 * rate);
  const auto played = std::make_unique<session>();
  auto& s = *played;
  auto c = s.add_clip(make_sound_node(sound, audio_stretch_mode::None, 120.));
  s.start();
  s.tick_to(2 * frames);
  const int64_t t = 2 * frames;
  s.launch(*c.itv, t + 60);
  s.stop(*c.itv, t + 200);
  s.launch(*c.itv, t + 300);
  s.stop(*c.itv, t + 420);
  s.launch(*c.itv, t + 450);
  s.tick_to(4 * frames);

  const auto silent = [&](int64_t from, int64_t to) {
    for(int64_t i = from; i < to; i++)
      if(c.sink->out[t + i] != 0.)
        return false;
    return true;
  };
  const auto plays = [&](int64_t from, const std::vector<double>& what) {
    for(std::size_t i = 0; i < what.size(); i++)
      if(c.sink->out[t + from + i] != what[i])
        return false;
    return true;
  };
  CHECK(silent(0, 60));
  CHECK(plays(60, cut(sound, 140)));
  CHECK(silent(200, 300));
  CHECK(plays(300, cut(sound, 120)));
  CHECK(silent(420, 450));
  CHECK(plays(450, {sound[0].begin(), sound[0].begin() + 500}));
  CHECK(c.itv->running());
  CHECK_FALSE(s.sc->start_pending(*c.itv));
  CHECK_FALSE(s.sc->stop_pending(*c.itv));
  s.sc->stop();
}

TEST_CASE("Which requests of an interval are kept", "[dataflow][restart][scenario]")
{
  const auto played = std::make_unique<session>();
  auto& s = *played;
  auto& itv = s.add_interval();
  s.sc->set_record_events(true);
  s.start();
  s.tick_to(2 * frames);
  const int64_t t = 2 * frames;

  using event = scenario_execution_event;
  const auto happened = [&] {
    std::vector<std::pair<bool, int64_t>> res;
    for(const auto& e : s.sc->execution_events())
      res.emplace_back(e.kind == event::started, e.into.impl / sample);
    s.sc->clear_execution_events();
    return res;
  };
  using events = std::vector<std::pair<bool, int64_t>>;

  SECTION("a launch at once, its release and another launch")
  {
    s.sc->request_start_interval(itv, 0.);
    s.stop(itv, t + 50);
    s.launch(itv, t + 200);
    s.tick();
    CHECK(happened() == events{{true, 0}, {false, 50}, {true, 200}});
  }
  SECTION("a release is carried out with a launch waiting for the grid")
  {
    s.launch(itv, t);
    s.tick();
    happened();
    s.stop(itv, t + frames + 100);
    s.sc->request_start_interval(itv, 1.);
    s.tick();
    CHECK(happened() == events{{false, 100}});
    CHECK(s.sc->start_pending(itv));
    s.tick_to(2 * rate);
    s.tick();
    CHECK(itv.running());
  }
  SECTION("a release before the grid point drops the launch that waits for it")
  {
    s.sc->request_start_interval(itv, 1.);
    s.stop(itv, t + 100);
    s.tick();
    CHECK(happened().empty());
    CHECK_FALSE(s.sc->start_pending(itv));
    CHECK_FALSE(s.sc->stop_pending(itv));
  }
  SECTION("a release after the grid point ends the launch")
  {
    s.sc->request_start_interval(itv, 1.);
    s.stop(itv, 2 * rate + 1000);
    s.tick_to(2 * rate + 2 * frames);
    CHECK_FALSE(itv.running());
    CHECK(happened().size() == 2);
    CHECK_FALSE(s.sc->stop_pending(itv));
  }
  SECTION("a launch takes the place of those asked for later")
  {
    s.launch(itv, t + 300);
    s.stop(itv, t + 400);
    s.launch(itv, t + 200);
    s.tick();
    CHECK(happened() == events{{true, 200}});
    CHECK(itv.running());
    CHECK_FALSE(s.sc->stop_pending(itv));
  }
  SECTION("at the same date, the order they were asked in")
  {
    s.launch(itv, t);
    s.tick();
    happened();
    const auto d = t + frames + 70;
    s.stop(itv, d);
    s.launch(itv, d);
    s.tick();
    CHECK(happened() == events{{false, 70}, {true, 70}});
    s.launch(itv, d + frames);
    s.stop(itv, d + frames);
    s.tick();
    CHECK_FALSE(itv.running());
  }
  s.sc->stop();
}

TEST_CASE("A fade belongs to its run in a buffer of several", "[dataflow][restart][fade]")
{
  audio_array ones;
  ones.resize(1);
  ones[0].assign(4 * rate, 1.f);
  const auto played = std::make_unique<session>();
  auto& s = *played;
  auto c = s.add_clip(make_sound_node(ones, audio_stretch_mode::None, 120.));
  s.start();
  s.launch(*c.itv, 0);
  s.tick_to(4 * frames);
  const int64_t t = 4 * frames;
  // Fades out over 2000 samples, cut by a launch that fades in over 100.
  s.stop(*c.itv, t);
  s.sc->set_request_fade(*c.itv, samples(2000));
  s.tick();
  s.launch(*c.itv, t + frames + 200);
  s.sc->set_request_fade(*c.itv, samples(100));
  s.tick();
  s.tick();

  const auto& out = c.sink->out;
  CHECK(out[t - 1] == 1.);
  CHECK(out[t + 500] == Catch::Approx(1. - 500. / 2000.).margin(2e-3));
  // The cut run fades out by itself as well.
  audio_channel tail(200, 1.);
  snd::do_fade(false, true, tail, 0, 200);
  CHECK(out[t + frames + 100]
        == Catch::Approx((1. - 612. / 2000.) * tail[100]).margin(2e-3));
  const auto l = t + frames + 200;
  CHECK(out[l] == Catch::Approx(0.).margin(1.1e-2));
  CHECK(out[l + 50] == Catch::Approx(0.5).margin(1.1e-2));
  CHECK(out[l + 100] == 1.);
  CHECK(out[l + 700] == 1.);
  CHECK(c.itv->running());
  s.sc->stop();
}

TEST_CASE("A fade in cut by a fade out in the same buffer", "[dataflow][restart][fade]")
{
  audio_array ones;
  ones.resize(1);
  ones[0].assign(4 * rate, 1.f);
  const auto played = std::make_unique<session>();
  auto& s = *played;
  auto c = s.add_clip(make_sound_node(ones, audio_stretch_mode::None, 120.));
  s.start();
  s.tick_to(2 * frames);
  const int64_t t = 2 * frames;
  s.launch(*c.itv, t + 100);
  s.sc->set_request_fade(*c.itv, samples(200));
  s.stop(*c.itv, t + 200);
  s.sc->set_request_fade(*c.itv, samples(100));
  s.tick();
  s.tick();

  const auto& out = c.sink->out;
  CHECK(out[t + 99] == 0.);
  CHECK(out[t + 150] == Catch::Approx(0.25).margin(6e-3));
  CHECK(out[t + 199] == Catch::Approx(0.5).margin(6e-3));
  audio_channel tail(100, 1.);
  snd::do_fade(false, true, tail, 0, 100);
  CHECK(out[t + 250] == Catch::Approx(0.25 * tail[50]).margin(6e-3));
  CHECK(out[t + 300] == 0.);
  CHECK(out[t + frames - 1] == 0.);
  CHECK_FALSE(c.itv->running());
  s.sc->stop();
}

TEST_CASE("Where a token does not continue the one before", "[dataflow][restart][token]")
{
  token_request tk{};
  tk.prev_date = ossia::time_value{250};
  tk.date = ossia::time_value{480};
  tk.start_sample = 0;
  tk.length_sample = 230;
  const auto looped = [](const token_request& t) {
    std::vector<std::pair<int64_t, bool>> res;
    t.loop(
        ossia::time_value{10}, ossia::time_value{100},
        [&](const token_request& p) { res.emplace_back(p.prev_date.impl, p.discontinuity); },
        [](ossia::time_value) {});
    return res;
  };
  using pieces = std::vector<std::pair<int64_t, bool>>;
  CHECK(looped(tk) == pieces{{60, false}, {10, true}, {10, true}});
  // The wrap falls between two buffers.
  tk.prev_date = ossia::time_value{300};
  tk.date = ossia::time_value{350};
  CHECK(looped(tk) == pieces{{10, true}});
  tk.prev_date = ossia::time_value{330};
  tk.discontinuity = true;
  CHECK(looped(tk) == pieces{{40, true}});

  // The start of the run was before the content: it starts at 0.
  token_request before{};
  before.prev_date = ossia::time_value{-50};
  before.date = ossia::time_value{50};
  token_request clipped{};
  REQUIRE(before.clip_before_zero(clipped));
  CHECK(clipped.prev_date.impl == 0);
  CHECK(clipped.discontinuity);

  // A part cut off a token goes on from the part before it.
  before.discontinuity = true;
  before.set_start_time(ossia::time_value{-50});
  CHECK(before.discontinuity);
  before.set_start_time(ossia::time_value{10});
  CHECK_FALSE(before.discontinuity);
}
