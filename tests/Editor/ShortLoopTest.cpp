// Loops down to one sample, in tracks and launchers, whatever the buffer: each
// sample that comes out is the one it should be.
#define DR_WAV_IMPLEMENTATION 1
#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_static.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/nodes/sound_mmap.hpp>
#include <ossia/dataflow/nodes/sound_ref.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/launcher.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/editor/scenario/track.hpp>

#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#else
#include "include_catch.hpp"
#endif

#if __has_include("AllocCounter.hpp")
#include "AllocCounter.hpp"
#define SHORT_LOOPS_COUNT_ALLOCATIONS 1
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

namespace
{
using namespace ossia;
constexpr int rate = 48000;
constexpr int64_t flicks = flicks_per_second<int64_t> / rate;

ossia::time_value at(double samples)
{
  return ossia::time_value{std::llround(samples * flicks)};
}

struct audio_sink final : nonowning_graph_node
{
  audio_inlet in;
  std::vector<double> samples;
  audio_sink()
  {
    m_inlets.push_back(&in);
    samples.reserve(1 << 21);
  }
  std::string label() const noexcept override { return "audio_sink"; }
  void run(const token_request&, exec_state_facade e) noexcept override
  {
    const auto begin = samples.size();
    samples.resize(begin + e.bufferSize());
    if(in->channels() > 0)
      std::copy_n(
          in->channel(0).begin(),
          std::min<std::size_t>(in->channel(0).size(), e.bufferSize()),
          samples.begin() + begin);
  }
};

//! With it, the content is not made of sounds only: it is cut at each pass.
struct other_process final : time_process
{
  int64_t passes{};
  void state(const token_request& t) override { passes += t.discontinuity; }
  void offset_impl(ossia::time_value) override { }
  void transport_impl(ossia::time_value) override { }
};

enum class source
{
  memory,
  mapped
};

struct fixture
{
  std::shared_ptr<execution_state> st = std::make_shared<execution_state>();
  std::shared_ptr<time_sync> root_start = std::make_shared<time_sync>();
  std::shared_ptr<time_sync> root_end = std::make_shared<time_sync>();
  std::shared_ptr<time_interval> root;
  std::shared_ptr<ossia::track> track = std::make_shared<ossia::track>();
  std::shared_ptr<ossia::launcher> launcher = std::make_shared<ossia::launcher>(st);
  std::shared_ptr<audio_sink> out = std::make_shared<audio_sink>();
  std::vector<char> wav;
  tc_graph g;
  int bs{};

  explicit fixture(int buffer)
      : bs{buffer}
  {
    st->bufferSize = bs;
    st->sampleRate = rate;
    st->modelToSamplesRatio = rate / flicks_per_second<double>;
    st->samplesToModelRatio = flicks_per_second<double> / rate;
    const auto add_event = [](time_sync& s) {
      return *s.emplace(
          s.get_time_events().begin(), [](auto&&...) {},
          expressions::make_expression_true());
    };
    root = time_interval::create(
        {}, *add_event(*root_start), *add_event(*root_end), at(1e9), at(1e9), at(1e9));
    root->add_time_process(track);
    root->add_time_process(launcher);
    root->add_time_process(std::make_shared<node_process>(out));
    g.add_node(track->node);
    g.add_node(launcher->node);
    g.add_node(launcher->inputs());
    g.add_node(out);
    connect(track->node->root_outputs()[0], &out->in, track->node, out);
    connect(launcher->node->root_outputs()[0], &out->in, launcher->node, out);
  }
  ~fixture()
  {
    root->stop();
    g.clear();
    root_start->cleanup();
    root_end->cleanup();
  }

  void connect(outlet* o, inlet* i, node_ptr on, node_ptr in)
  {
    g.connect(g.allocate_edge(immediate_glutton_connection{}, o, i, on, in));
  }

  //! A sound whose frame i is i + 1, with silence before and after the content.
  std::shared_ptr<clip> make_clip(
      double content, double period, const node_ptr& to, source from = source::memory,
      audio_stretch_mode mode = audio_stretch_mode::None, int file = 4000,
      double tempo = 0.)
  {
    auto c = std::make_shared<clip>(at(content));
    const auto room = clip::passes_in(at(period), bs, rate);
    c->node->reserve_requests(room);
    static_cast<nodes::interval&>(*c->node).reserve_envelope(room);
    g.add_node(c->node);
    connect(c->node->root_outputs()[0], to->root_inputs()[0], c->node, to);

    std::shared_ptr<sound_node> snd;
    if(from == source::memory)
    {
      auto n = std::make_shared<nodes::sound_ref>();
      auto data = std::make_shared<audio_data>();
      data->data.resize(1);
      for(int i = 0; i < file; i++)
        data->data[0].push_back(value(i, mode));
      n->set_sound(data, 1, rate);
      connect(n->root_outputs()[0], c->node->root_inputs()[0], n, c->node);
      snd = n;
    }
    else
    {
      const auto put = [&](auto v) {
        const auto* p = reinterpret_cast<const char*>(&v);
        wav.insert(wav.end(), p, p + sizeof(v));
      };
      const auto tag = [&](const char* t) { wav.insert(wav.end(), t, t + 4); };
      wav.clear();
      const uint32_t bytes = file * sizeof(float);
      tag("RIFF");
      put(uint32_t(36 + bytes));
      tag("WAVE");
      tag("fmt ");
      put(uint32_t(16));
      put(uint16_t(3));
      put(uint16_t(1));
      put(uint32_t(rate));
      put(uint32_t(rate * sizeof(float)));
      put(uint16_t(sizeof(float)));
      put(uint16_t(32));
      tag("data");
      put(bytes);
      for(int i = 0; i < file; i++)
        put(value(i, mode));
      auto n = std::make_shared<nodes::sound_mmap>();
      n->set_sound(drwav_handle{wav.data(), wav.size()});
      connect(n->root_outputs()[0], c->node->root_inputs()[0], n, c->node);
      snd = n;
    }
    snd->m_resampler.reset(0, mode, 1, rate, rate);
    snd->set_native_tempo(tempo);
    snd->reserve_requests(room);
    g.add_node(snd);
    c->content()->add_time_process(std::make_shared<sound_process>(snd));
    return c;
  }
  static float value(int i, audio_stretch_mode mode)
  {
    return mode == audio_stretch_mode::None ? float(i + 1)
                                            : float(std::sin(2. * M_PI * i / 40.));
  }

  void in_track(std::shared_ptr<clip> c, double start, clip_settings s)
  {
    auto content = std::make_unique<track_content>();
    content->reserve(1);
    content->add({c, s, at(start), false});
    content->finish();
    track->swap_content(content);
  }
  void in_launcher(std::vector<launcher_clip> clips)
  {
    auto content = std::make_unique<launcher_content>();
    content->add(launcher_lane{.name = "lane", .feedback = feedback, .id = 0});
    for(auto& c : clips)
      content->add_scene(c.scene, "scene");
    for(auto& c : clips)
      content->add(0, c);
    content->finish();
    launcher->swap_content(content);
  }
  void press(int32_t clip, int32_t sample)
  {
    launcher->request({.clip = clip, .sample = sample});
  }
  lane_status status()
  {
    feedback->consume(told);
    return told;
  }

  void tick(double speed, double tempo)
  {
    token_request tok;
    tok.signature = {4, 4};
    tok.tempo = tempo;
    tok.speed = speed;
    tok.start_sample = 0;
    tok.length_sample = bs;
    root->set_speed(speed);
    root->tick(at(bs), tok);
    // It is in no graph
    root->node->requested_tokens.clear();
  }
  void play(int samples, double speed = 1., double tempo = 120.)
  {
    for(int i = 0; i < samples; i += bs)
    {
      st->begin_tick();
      tick(speed, tempo);
      g.state(*st);
      st->commit();
      st->samples_since_start += bs;
    }
  }

  std::shared_ptr<lane_feedback> feedback = std::make_shared<lane_feedback>();
  lane_status told;
};

auto make(int bs)
{
  return std::make_unique<fixture>(bs);
}

//! The first sample that is not the one expected, or -1.
template <typename F>
int64_t first_wrong(const std::vector<double>& heard, int64_t from, int64_t to, F expected)
{
  for(int64_t i = from; i < to; i++)
    if(heard[i] != expected(i))
    {
      UNSCOPED_INFO(
          "sample " << i << ": " << heard[i] << " instead of " << expected(i));
      return i;
    }
  return -1;
}
int64_t wrap(int64_t x, int64_t n)
{
  return ((x % n) + n) % n;
}
}

TEST_CASE("short loops: each sample, in a track", "[loop][track]")
{
  const int bs = GENERATE(16, 64, 512, 2048, 4096);
  const int loop = GENERATE(1, 2, 3, 7, 10, 24, 47, 48, 100, 239, 241, 700);
  const auto from = GENERATE(source::memory, source::mapped);
  const bool cut = GENERATE(false, true);
  CAPTURE(bs, loop, from == source::mapped, cut);
  auto ptr = make(bs);
  auto& f = *ptr;
  auto c = f.make_clip(loop, loop, f.track->node, from);
  auto other = std::make_shared<other_process>();
  if(cut)
    c->content()->add_time_process(other);
  constexpr int start = 5;
  f.in_track(c, start, {.length = at(1e6), .end = clip_end_mode::loop});
  f.root->start();

  f.play(8192);
  const auto& heard = f.out->samples;
  REQUIRE(heard.size() == 8192);
  CHECK(first_wrong(heard, 0, start, [](int64_t) { return 0.; }) == -1);
  CHECK(first_wrong(heard, start, 8192, [&](int64_t i) {
    return double(1 + (i - start) % loop);
  }) == -1);
  if(cut)
    CHECK(other->passes >= (8192 - start) / loop);

  f.play(4096, -1.);
  CHECK(first_wrong(heard, 8192, 8192 + 4096, [&](int64_t i) {
    return double(1 + wrap(8192 - start - 1 - (i - 8192), loop));
  }) == -1);

  f.play(4096);
  CHECK(first_wrong(heard, 12288, 12288 + 4096, [&](int64_t i) {
    return double(1 + (4096 - start + i - 12288) % loop);
  }) == -1);
}

TEST_CASE("short loops: each sample, in a launcher", "[loop][launcher]")
{
  const int bs = GENERATE(64, 512, 2048);
  const int loop = GENERATE(1, 3, 10, 24, 48, 200, 500);
  const int first = GENERATE(0, 1000);
  const bool cut = GENERATE(false, true);
  CAPTURE(bs, loop, first, cut);
  auto ptr = make(bs);
  auto& f = *ptr;
  const int content = first ? 3000 : loop;
  auto c = f.make_clip(content, loop, f.launcher->node);
  if(cut)
    c->content()->add_time_process(std::make_shared<other_process>());
  const clip_settings s{
      .content_start = at(first), .length = at(loop), .end = clip_end_mode::loop};
  auto next = f.make_clip(3000, 3000, f.launcher->node);
  launcher_clip a{.player = c, .settings = s, .id = 1, .scene = 1};
  const bool follows = GENERATE(false, true);
  if(follows)
  {
    a.launch.follow = follow_kind::next;
    a.launch.follow_loops = 9;
  }
  f.in_launcher(
      {a,
       {.player = next,
        .settings = {.content_start = at(2000), .length = at(900)},
        .id = 2,
        .scene = 2}});
  f.root->start();
  f.press(1, 13);
  const int length = 8192;
  f.play(length);
  const auto& heard = f.out->samples;
  const int end = follows ? std::min(length, 13 + 9 * loop) : length;
  CHECK(first_wrong(heard, 0, 13, [](int64_t) { return 0.; }) == -1);
  // What is cut fades out over what it has of the buffer
  const int whole = follows ? std::max(13, (end - 1) / bs * bs) : end;
  CHECK(first_wrong(heard, 13, whole, [&](int64_t i) {
    return double(first + 1 + (i - 13) % loop);
  }) == -1);
  if(follows)
  {
    CHECK(first_wrong(heard, end, std::min(length, end + 900), [&](int64_t i) {
      return double(2001 + i - end);
    }) == -1);
  }
  else
  {
    CHECK(std::abs(f.status().passes - (length - 13) / loop) <= 1);
    CHECK(f.status().playing == 1);
  }
}

TEST_CASE("loops: a part of the content, each sample", "[loop][track][launcher]")
{
  struct part
  {
    int content, from, start, length;
  };
  const int bs = GENERATE(16, 64, 512, 4096);
  const auto l = GENERATE(
      part{4000, 0, 1000, 500}, part{4000, 1200, 1000, 500}, part{4000, 1700, 1000, 500},
      part{4000, 0, 0, 700}, part{4000, 0, 100, 10}, part{4000, 100, 100, 10},
      part{4000, -30, 100, 10}, part{2000, 0, 1900, 500}, part{2000, 1990, 7, 3},
      part{2000, 0, 2500, 500});
  const auto from = GENERATE(source::memory, source::mapped);
  const bool cut = GENERATE(false, true);
  const bool launched = GENERATE(false, true);
  CAPTURE(bs, l.content, l.from, l.start, l.length, from == source::mapped, cut, launched);

  const auto loop = clip_loop::of(
      {.loop_start = ossia::time_value{l.start},
       .loop_length = ossia::time_value{l.length}},
      l.content);
  const auto expected = [&](int64_t date) {
    if(date < 0)
      return 0.;
    int64_t at = loop.fold(l.from) + date;
    if(at >= loop.end)
      at = loop.begin + (at - loop.begin) % loop.length();
    return at < 0 ? 0. : double(1 + at);
  };

  auto ptr = make(bs);
  auto& f = *ptr;
  const auto to = launched ? f.launcher->node : f.track->node;
  auto c = f.make_clip(l.content, double(loop.length()), to, from);
  if(cut)
    c->content()->add_time_process(std::make_shared<other_process>());
  const clip_settings s{
      .content_start = at(l.from),
      .length = at(launched ? 50 : 1e6),
      .loop_start = at(l.start),
      .loop_length = at(l.length),
      .end = clip_end_mode::loop};
  constexpr int start = 5;
  if(launched)
    f.in_launcher({{.player = c, .settings = s, .id = 1, .scene = 1}});
  else
    f.in_track(c, start, s);
  f.root->start();
  if(launched)
    f.press(1, start);

  f.play(8192);
  const auto& heard = f.out->samples;
  CHECK(first_wrong(heard, 0, 8192, [&](int64_t i) { return expected(i - start); }) == -1);
  if(launched)
  {
    const int64_t first = std::max(loop.end - loop.fold(l.from), loop.length());
    const auto told = f.status();
    CHECK(told.length == at(double(first)).impl);
    const int64_t played = 8192 - start;
    CHECK(told.passes == (played <= first ? 0 : 1 + (played - 1 - first) / loop.length()));
    return;
  }

  f.play(8192, -1.);
  CHECK(first_wrong(heard, 8192, 16384, [&](int64_t i) {
    return expected(16384 - 1 - i - start);
  }) == -1);
  f.play(4096);
  CHECK(first_wrong(heard, 16384, 16384 + 4096, [&](int64_t i) {
    return expected(i - 16384 - start);
  }) == -1);
}

TEST_CASE("short loops: launched again inside a pass", "[loop][launcher]")
{
  const bool cut = GENERATE(false, true);
  // The last one is not looped by the sound
  const int loop = GENERATE(24, 100, 400);
  CAPTURE(cut, loop);
  auto ptr = make(512);
  auto& f = *ptr;
  auto c = f.make_clip(loop, loop, f.launcher->node);
  if(cut)
    c->content()->add_time_process(std::make_shared<other_process>());
  f.in_launcher(
      {{.player = c,
        .settings = {.length = at(loop), .end = clip_end_mode::loop},
        .launch = {.mode = launch_mode::retrigger},
        .id = 1,
        .scene = 1}});
  f.root->start();
  f.press(1, 0);
  f.play(1024);
  f.press(1, 100);
  f.play(1024);
  CHECK(first_wrong(f.out->samples, 0, 1024, [&](int64_t i) {
    return double(1 + i % loop);
  }) == -1);
  CHECK(first_wrong(f.out->samples, 1124, 2048, [&](int64_t i) {
    return double(1 + (i - 1124) % loop);
  }) == -1);
}

TEST_CASE("short loops: launched at the end of a pass, or in its place", "[loop][launcher]")
{
  const int loop = GENERATE(1, 10, 100);
  const bool legato = GENERATE(false, true);
  const bool cut = GENERATE(false, true);
  CAPTURE(loop, legato, cut);
  auto ptr = make(512);
  auto& f = *ptr;
  auto a = f.make_clip(3000, loop, f.launcher->node);
  auto b = f.make_clip(3000, loop, f.launcher->node);
  if(cut)
    for(auto& c : {a, b})
      c->content()->add_time_process(std::make_shared<other_process>());
  f.in_launcher(
      {{.player = a,
        .settings = {.length = at(loop), .end = clip_end_mode::loop},
        .id = 1,
        .scene = 1},
       {.player = b,
        .settings
        = {.content_start = at(1000), .length = at(loop), .end = clip_end_mode::loop},
        .launch = {.at_clip_end = !legato, .legato = legato},
        .id = 2,
        .scene = 2}});
  f.root->start();
  f.press(1, 0);
  f.play(1024);
  f.press(2, 205);
  f.play(1024);
  const auto& heard = f.out->samples;
  // Entered in the middle, it fades in until the end of the buffer
  const int64_t start = legato ? 1536 : (1024 + 205 + loop - 1) / loop * loop;
  CHECK(first_wrong(heard, 0, 1024, [&](int64_t i) {
    return double(1 + i % loop);
  }) == -1);
  CHECK(first_wrong(heard, start, 2048, [&](int64_t i) {
    return double(1001 + i % loop);
  }) == -1);
}

TEST_CASE("short loops: a clip that is stopped fades out", "[loop][launcher]")
{
  const bool cut = GENERATE(false, true);
  auto ptr = make(512);
  auto& f = *ptr;
  auto c = f.make_clip(1, 1, f.launcher->node);
  if(cut)
    c->content()->add_time_process(std::make_shared<other_process>());
  f.in_launcher(
      {{.player = c,
        .settings
        = {.length = at(1), .fade_out = at(1000), .end = clip_end_mode::loop},
        .id = 1,
        .scene = 1}});
  f.root->start();
  f.press(1, 0);
  f.play(1024);
  f.launcher->request({.clip = 1, .sample = 100, .kind = launcher_request::stop});
  f.play(2048);
  const auto& heard = f.out->samples;
  CHECK(first_wrong(heard, 0, 1124, [](int64_t) { return 1.; }) == -1);
  double worst = 0.;
  for(int i = 1124; i < 3072; i++)
    worst = std::max(
        worst, std::abs(heard[i] - std::max(0., 1. - (i - 1124) / 1000.)));
  CHECK(worst < 0.002);
}

TEST_CASE("short loops: clips without a length that follow each other", "[loop][launcher]")
{
  auto ptr = make(512);
  auto& f = *ptr;
  auto a = f.make_clip(10, 10, f.launcher->node);
  auto b = f.make_clip(10, 10, f.launcher->node);
  const launch_settings next{.follow = follow_kind::next};
  f.in_launcher(
      {{.player = a, .settings = {}, .launch = next, .id = 1, .scene = 1},
       {.player = b, .settings = {}, .launch = next, .id = 2, .scene = 2}});
  a->content()->set_nominal_duration(0_tv);
  b->content()->set_nominal_duration(0_tv);
  f.root->start();
  f.press(1, 0);
  f.play(4096);
  CHECK(a->node->requested_tokens.size() < 64);
  CHECK(f.out->samples.size() == 4096);
}

TEST_CASE("short loops: a period between two samples does not drift", "[loop]")
{
  const int bs = GENERATE(64, 512, 2048);
  const double loop = GENERATE(1.25, 2.5, 10.4, 22.05);
  const bool cut = GENERATE(false, true);
  CAPTURE(bs, loop, cut);
  auto ptr = make(bs);
  auto& f = *ptr;
  auto c = f.make_clip(loop, loop, f.track->node);
  if(cut)
    c->content()->add_time_process(std::make_shared<other_process>());
  f.in_track(c, 0, {.length = at(1e7), .end = clip_end_mode::loop});
  f.root->start();
  constexpr int length = 10 * rate;
  f.play(length);
  const auto& heard = f.out->samples;
  int64_t passes = 0, worst = 0;
  for(int64_t i = 0; i < length; i++)
  {
    if(heard[i] == 1.)
    {
      worst = std::max<int64_t>(
          worst, std::llround(std::abs(double(i) - double(passes) * loop)));
      passes++;
    }
    else
    {
      REQUIRE(heard[i] == heard[i - 1] + 1.);
    }
  }
  CHECK(worst <= 1);
  CHECK(std::abs(double(passes) - length / loop) <= 1.);
}

TEST_CASE("short loops: shorter than a sample", "[loop]")
{
  const bool cut = GENERATE(false, true);
  const bool launched = GENERATE(false, true);
  CAPTURE(cut, launched);
  auto ptr = make(512);
  auto& f = *ptr;
  auto c = f.make_clip(0.4, 0.4, launched ? f.launcher->node : f.track->node);
  if(cut)
    c->content()->add_time_process(std::make_shared<other_process>());
  if(launched)
    f.in_launcher(
        {{.player = c,
          .settings = {.length = at(0.4), .end = clip_end_mode::loop},
          .id = 1,
          .scene = 1}});
  else
    f.in_track(c, 0, {.length = at(1e6), .end = clip_end_mode::loop});
  f.root->start();
  if(launched)
    f.press(1, 0);
  f.play(2048);
  CHECK(first_wrong(f.out->samples, 0, 2048, [](int64_t) { return 1.; }) == -1);
}

TEST_CASE("short loops: edited while it plays", "[loop]")
{
  auto ptr = make(512);
  auto& f = *ptr;
  auto c = f.make_clip(1000, 1, f.track->node);
  f.in_track(c, 0, {.length = at(1e6), .end = clip_end_mode::loop});
  f.root->start();
  f.play(1024);
  // 24 samples in the second pass, to loops of 10 samples, then to 700
  c->content()->set_nominal_duration(at(10));
  f.play(1024);
  c->content()->set_nominal_duration(at(700));
  f.play(1024);
  const auto& heard = f.out->samples;
  CHECK(first_wrong(heard, 1024, 2048, [](int64_t i) {
    return double(1 + (24 + i - 1024) % 10);
  }) == -1);
  CHECK(first_wrong(heard, 2048, 3072, [](int64_t i) {
    return double(1 + (8 + i - 2048) % 700);
  }) == -1);
}

TEST_CASE("short loops: fades and gain go over the passes", "[loop]")
{
  const bool cut = GENERATE(false, true);
  auto ptr = make(512);
  auto& f = *ptr;
  auto c = f.make_clip(1, 1, f.track->node);
  if(cut)
    c->content()->add_time_process(std::make_shared<other_process>());
  f.in_track(
      c, 0,
      {.length = at(3000),
       .fade_in = at(1000),
       .fade_out = at(1000),
       .gain = 0.5,
       .end = clip_end_mode::loop});
  f.root->start();
  f.play(3584);
  int wrong = 0;
  for(int i = 0; i < 3584; i++)
  {
    const double in = std::clamp(i / 1000., 0., 1.);
    const double out = std::clamp((3000. - i) / 1000., 0., 1.);
    wrong += std::abs(f.out->samples[i] - 0.5 * in * out) > 1e-6;
  }
  CHECK(wrong == 0);
}

TEST_CASE("short loops: at another tempo, without stretching", "[loop]")
{
  // The clip lasts twice as long, the sound keeps its speed.
  const bool cut = GENERATE(false, true);
  auto ptr = make(512);
  auto& f = *ptr;
  auto c = f.make_clip(10, 10, f.track->node);
  if(cut)
    c->content()->add_time_process(std::make_shared<other_process>());
  f.in_track(c, 0, {.length = at(1e6), .end = clip_end_mode::loop});
  f.root->start();
  f.play(4096, 0.5, 120.);
  CHECK(first_wrong(f.out->samples, 0, 4096, [](int64_t i) {
    return double(1 + i % 20);
  }) == -1);
}

TEST_CASE("short loops: stretched", "[loop][stretch]")
{
  // A period of the sine in each pass: the loop is the same sine.
  const auto mode = GENERATE(
      audio_stretch_mode::Repitch, audio_stretch_mode::RepitchFastestQ,
      audio_stretch_mode::RubberBandStandard, audio_stretch_mode::RubberBandStandardHQ);
  const int bs = GENERATE(64, 512, 2048);
  const bool backwards = GENERATE(false, true);
  const bool cut = GENERATE(false, true);
  CAPTURE(int(mode), bs, backwards, cut);
  auto ptr = make(bs);
  auto& f = *ptr;
  // The sound is at 120, played at 90: 40 frames of it last 40 in the model.
  auto c = f.make_clip(40, 40, f.track->node, source::memory, mode, 4000, 120.);
  if(cut)
    c->content()->add_time_process(std::make_shared<other_process>());
  f.in_track(c, 0, {.length = at(1e6), .end = clip_end_mode::loop});
  f.root->start();
  if(backwards)
    f.play(40960, 0.75, 120.);
  const auto from = f.out->samples.size();
  f.play(16384, backwards ? -0.75 : 0.75, 120.);

  const bool repitch = mode == audio_stretch_mode::Repitch
                       || mode == audio_stretch_mode::RepitchFastestQ;
  // Goertzel at the frequency it should be heard at, against the whole
  const double w = 2. * M_PI / 40. * (repitch ? 0.75 : 1.);
  double re = 0., im = 0., energy = 0.;
  int64_t n = 0;
  for(std::size_t i = from + 6000; i < f.out->samples.size(); i++, n++)
  {
    const double x = f.out->samples[i];
    re += x * std::cos(w * n);
    im += x * std::sin(w * n);
    energy += x * x;
  }
  const double rms = std::sqrt(energy / n);
  const double at_pitch = std::sqrt(2.) * std::hypot(re, im) / n;
  CAPTURE(rms, at_pitch);
  CHECK(rms > 0.6);
  CHECK(rms < 0.8);
  // A phase vocoder wavers a little
  CHECK(at_pitch > (repitch ? 0.99 : 0.9) * rms);
}

#if defined(SHORT_LOOPS_COUNT_ALLOCATIONS)
TEST_CASE("short loops: nothing is allocated", "[loop][rt]")
{
  const int bs = GENERATE(64, 512, 2048);
  const int loop = GENERATE(1, 10, 24, 240);
  const bool cut = GENERATE(false, true);
  const bool launched = GENERATE(false, true);
  CAPTURE(bs, loop, cut, launched);
  auto ptr = make(bs);
  auto& f = *ptr;
  auto c = f.make_clip(3000, loop, launched ? f.launcher->node : f.track->node);
  if(cut)
    c->content()->add_time_process(std::make_shared<other_process>());
  if(launched)
    f.in_launcher(
        {{.player = c,
          .settings
          = {.content_start = at(100), .length = at(loop), .end = clip_end_mode::loop},
          .id = 1,
          .scene = 1}});
  else
  {
    c->content()->set_nominal_duration(at(loop));
    f.in_track(
        c, 0,
        {.length = at(1e6), .fade_in = at(20000), .end = clip_end_mode::loop});
  }
  f.root->start();
  f.press(1, 0);
  // Not the first buffer: the ports get their storage there
  int allocations = 0;
  for(int i = 0; i < 20; i++)
  {
    f.st->begin_tick();
    alloc_counter::scope s;
    f.tick(1., 120.);
    allocations += s.allocations() + s.frees();
    f.g.state(*f.st);
    f.st->commit();
    f.st->samples_since_start += bs;
  }
  CHECK(allocations == 0);
}

TEST_CASE("short loops: faster than there is room for", "[loop][rt]")
{
  const int loop = GENERATE(1, 10, 100, 230);
  const double speed = GENERATE(20., 90., 200.);
  CAPTURE(loop, speed);
  auto ptr = make(512);
  auto& f = *ptr;
  auto c = f.make_clip(loop, loop, f.track->node);
  auto other = std::make_shared<other_process>();
  c->content()->add_time_process(other);
  f.in_track(c, 0, {.length = at(1e8), .end = clip_end_mode::loop});
  f.root->start();
  f.play(1024);
  int allocations = 0;
  for(int i = 0; i < 10; i++)
  {
    f.st->begin_tick();
    alloc_counter::scope s;
    f.tick(speed, 120.);
    allocations += s.allocations() + s.frees();
    f.g.state(*f.st);
    f.st->commit();
    f.st->samples_since_start += 512;
  }
  CHECK(allocations == 0);
  const auto begin = f.out->samples.size();
  f.play(1024);
  // Where the content is was not lost, unless a pass was less than a sample
  const auto date
      = loop > speed ? int64_t(1024 + 10 * 512 * speed) : std::llround(f.out->samples[begin]) - 1;
  // The sound, which is not stretched, goes on in the pass where it was
  CHECK(first_wrong(f.out->samples, begin + loop, begin + 1024, [&](int64_t i) {
    return double(1 + (date + i - begin) % loop);
  }) == -1);
}
#endif

TEST_CASE("short loops: what a buffer costs", "[.][bench]")
{
  using clk = std::chrono::steady_clock;
  std::cout << "buffer loop(samples) mode content: median us, p99 us, longest us\n";
  for(const auto mode :
      {audio_stretch_mode::None, audio_stretch_mode::Repitch,
       audio_stretch_mode::RubberBandStandard})
    for(const int bs : {64, 512, 2048})
      for(const double loop : {1., 10., 24., 240., 48000.})
        for(const bool cut : {false, true})
        {
          auto ptr = make(bs);
          auto& f = *ptr;
          auto c = f.make_clip(
              loop, loop, f.track->node, source::memory, mode, 48000, 120.);
          if(cut)
            c->content()->add_time_process(std::make_shared<other_process>());
          f.in_track(c, 0, {.length = at(1e9), .end = clip_end_mode::loop});
          f.root->start();
          f.play(16 * bs, 1., 120.);
          std::vector<double> us;
          const int count = mode == audio_stretch_mode::None ? 2000 : 100;
          for(int i = 0; i < count; i++)
          {
            f.out->samples.clear();
            const auto t0 = clk::now();
            f.play(bs, 1., 120.);
            us.push_back(
                std::chrono::duration<double, std::micro>(clk::now() - t0).count());
          }
          std::sort(us.begin(), us.end());
          std::cout << bs << ' ' << loop << ' ' << int(mode) << ' '
                    << (cut ? "cut at each pass" : "sound alone") << ": "
                    << us[us.size() / 2] << ", " << us[us.size() * 99 / 100]
                    << ", " << us.back() << "\n";
        }
}
