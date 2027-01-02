// A track plays its clips on the sample they are at, through trims, slips,
// loops, seeks and edits, and sends the states they start and end with.
#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_static.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/nodes/midi.hpp>
#include <ossia/dataflow/nodes/sound_ref.hpp>
#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/editor/scenario/track.hpp>
#include <ossia/editor/state/message.hpp>
#include <ossia/editor/state/state.hpp>
#include <ossia/editor/state/state_element.hpp>
#include <ossia/network/generic/generic_device.hpp>

#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#else
#include "include_catch.hpp"
#endif

#include "PlayedInParts.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <random>
#include <vector>

namespace
{
using namespace ossia;
constexpr int rate = 48000;
constexpr int64_t flicks = flicks_per_second<int64_t> / rate;
constexpr int bs = 64;

ossia::time_value at(double samples)
{
  return ossia::time_value{int64_t(samples * flicks)};
}

struct audio_sink final : nonowning_graph_node
{
  audio_inlet in;
  std::vector<double> samples;
  audio_sink() { m_inlets.push_back(&in); }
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

struct midi_sink final : nonowning_graph_node
{
  struct event
  {
    int64_t sample;
    int pitch;
    bool on;
    bool operator==(const event&) const = default;
    friend std::ostream& operator<<(std::ostream& o, const event& e)
    {
      return o << e.sample << ':' << e.pitch << (e.on ? " on" : " off");
    }
  };
  midi_inlet in;
  std::vector<event> events;
  int64_t buffer{};
  midi_sink() { m_inlets.push_back(&in); }
  std::string label() const noexcept override { return "midi_sink"; }
  void run(const token_request&, exec_state_facade e) noexcept override
  {
    for(auto& m : in->messages)
    {
      auto m1 = libremidi::midi1_from_ump(m);
      if(m1.is_note_on_or_off())
        events.push_back(
            {buffer + m.timestamp, m1.bytes[1],
             m1.get_message_type() == libremidi::message_type::NOTE_ON
                 && m1.bytes[2] > 0});
    }
    buffer += e.bufferSize();
  }
};

//! Records what the content of a clip is asked to play.
struct probe final : time_process
{
  std::vector<token_request> tokens;
  int offsets{}, transports{};
  void state(const token_request& tk) override { tokens.push_back(tk); }
  void offset_impl(ossia::time_value) override { offsets++; }
  void transport_impl(ossia::time_value) override { transports++; }
};

struct constant_source final : nonowning_graph_node
{
  audio_outlet out;
  constant_source() { m_outlets.push_back(&out); }
  std::string label() const noexcept override { return "constant_source"; }
  void run(const token_request&, exec_state_facade e) noexcept override
  {
    out->set_channels(1);
    out->channel(0).assign(e.bufferSize(), 1.);
  }
};

struct level_sink final : nonowning_graph_node
{
  value_inlet in;
  std::vector<std::pair<int64_t, float>> values;
  int64_t buffer{-1};
  level_sink() { m_inlets.push_back(&in); }
  std::string label() const noexcept override { return "level_sink"; }
  void run(const token_request&, exec_state_facade) noexcept override
  {
    buffer++;
    for(auto& v : in->get_data())
      values.emplace_back(buffer * bs + v.timestamp, ossia::convert<float>(v.value));
  }
};

struct fixture
{
  std::shared_ptr<time_sync> root_start = std::make_shared<time_sync>();
  std::shared_ptr<time_sync> root_end = std::make_shared<time_sync>();
  std::shared_ptr<time_interval> root;
  std::shared_ptr<ossia::track> track = std::make_shared<ossia::track>();
  std::shared_ptr<audio_sink> out = std::make_shared<audio_sink>();
  std::shared_ptr<midi_sink> midi_out = std::make_shared<midi_sink>();
  std::vector<track_clip> clips;
  std::vector<std::pair<std::size_t, ossia::state>> start_states, end_states;
  execution_state e;
  tc_graph g;

  fixture()
  {
    e.bufferSize = bs;
    e.sampleRate = rate;
    e.modelToSamplesRatio = rate / flicks_per_second<double>;
    e.samplesToModelRatio = flicks_per_second<double> / rate;
    const auto add_event = [](time_sync& s) {
      return *s.emplace(
          s.get_time_events().begin(), [](auto&&...) {},
          expressions::make_expression_true());
    };
    root = time_interval::create(
        {}, *add_event(*root_start), *add_event(*root_end), at(1e9), at(1e9), at(1e9));
    root->add_time_process(track);
    root->add_time_process(std::make_shared<node_process>(out));
    root->add_time_process(std::make_shared<node_process>(midi_out));
    g.add_node(track->node);
    g.add_node(out);
    g.add_node(midi_out);
    connect(track->node->root_outputs()[0], &out->in, track->node, out);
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

  clip& add(double start, clip_settings s, double content_samples)
  {
    auto c = std::make_shared<clip>(at(content_samples));
    g.add_node(c->node);
    connect(
        c->node->root_outputs()[0], track->node->root_inputs()[0], c->node, track->node);
    clips.push_back({c, s, at(start), false});
    return *c;
  }
  void add_sound(clip& c, std::vector<float> samples)
  {
    auto snd = std::make_shared<nodes::sound_ref>();
    auto data = std::make_shared<audio_data>();
    data->data.resize(1);
    data->data[0].assign(samples.begin(), samples.end());
    snd->set_sound(data, 1, rate);
    snd->m_resampler.reset(0, audio_stretch_mode::None, 1, rate, rate);
    g.add_node(snd);
    connect(&snd->audio_out, c.node->root_inputs()[0], snd, c.node);
    auto p = std::make_shared<sound_process>(snd);
    c.content()->add_time_process(p);
  }
  void add_notes(clip& c, std::vector<nodes::note_data> notes)
  {
    auto n = std::make_shared<nodes::midi>(int64_t(notes.size()));
    n->set_channel(1);
    nodes::midi::note_set set;
    for(auto& nd : notes)
      set.insert(nd);
    n->set_notes(std::move(set));
    g.add_node(n);
    connect(n->root_outputs()[0], &midi_out->in, n, midi_out);
    c.content()->add_time_process(std::make_shared<nodes::midi_node_process>(n));
  }
  static void add_state(time_event& ev, const ossia::state& s, tc_graph& g)
  {
    auto n = std::make_shared<nodes::state_writer>(s);
    g.add_node(n);
    ev.add_time_process(std::make_shared<node_process>(n));
  }

  void publish()
  {
    auto content = std::make_unique<track_content>();
    content->reserve(clips.size());
    for(auto& c : clips)
      content->add(c);
    for(auto& [i, s] : start_states)
      if(!clips[i].muted)
        content->add_state(clips[i].start, true, s);
    for(auto& [i, s] : end_states)
      if(!clips[i].muted)
        content->add_state(clips[i].end(), false, s);
    content->finish();
    track->swap_content(content);
  }

  void play(int samples, double speed = 1.)
  {
    for(int i = 0; i < samples; i += bs)
    {
      token_request tok;
      tok.signature = {4, 4};
      tok.tempo = 120.;
      tok.speed = speed;
      tok.start_sample = 0;
      tok.length_sample = bs;
      root->set_speed(speed);
      e.begin_tick();
      root->tick(at(bs), tok);
      g.state(e);
      e.commit();
    }
  }
  //! Where non zero samples are, counted from `from`.
  std::vector<std::pair<int, double>> heard(int from = 0) const
  {
    std::vector<std::pair<int, double>> res;
    for(int i = from; i < int(out->samples.size()); i++)
      if(out->samples[i] != 0.)
        res.emplace_back(i - from, out->samples[i]);
    return res;
  }
};
using hits = std::vector<std::pair<int, double>>;

std::vector<float> click(int size, int where, float v = 1.f)
{
  std::vector<float> s(size);
  s[where] = v;
  return s;
}
std::vector<float> ramp(int size, float from = 1.f)
{
  std::vector<float> s(size);
  for(int i = 0; i < size; i++)
    s[i] = from + i;
  return s;
}
}

TEST_CASE("track: the clips covering a range", "[track]")
{
  std::mt19937 rng{42};
  std::vector<track_clip> all;
  for(int i = 0; i < 500; i++)
  {
    track_clip c;
    c.start = ossia::time_value{int64_t(rng() % 10000)};
    c.settings.length = ossia::time_value{int64_t(i % 50 == 0 ? 8000 : rng() % 30)};
    all.push_back(c);
  }
  track_content content;
  for(auto& c : all)
    content.add(c);
  content.finish();

  for(int64_t from = 0; from < 19000; from += 37)
  {
    const int64_t to = from + 1 + int64_t(rng() % 90);
    std::vector<int64_t> expected, found;
    for(auto& c : all)
      if(c.start.impl < to
         && c.start.impl + std::max<int64_t>(1, c.settings.length.impl) > from)
        expected.push_back(c.start.impl);
    content.for_each_in(
        ossia::time_value{from}, ossia::time_value{to},
        [&](const track_clip& c) { found.push_back(c.start.impl); });
    std::sort(expected.begin(), expected.end());
    REQUIRE(found == expected);
  }
}

TEST_CASE("track: a trimmed, slipped and looped clip plays on the sample", "[track]")
{
  // Content of 100 samples with an impulse at 70, entered at 30: heard 40
  // samples into the clip, then each 100.
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(
      150, {.content_start = at(30), .length = at(250), .end = clip_end_mode::loop},
      100);
  f.add_sound(c, click(100, 70));
  f.publish();
  f.root->start();

  SECTION("forward")
  {
    f.play(640);
    CHECK(f.heard() == hits{{190, 1.}, {290, 1.}, {390, 1.}});
    CHECK(f.track->playing().empty());
  }
  SECTION("after a transport")
  {
    f.play(64);
    f.root->transport(at(275));
    f.play(192);
    CHECK(f.heard(64) == hits{{15, 1.}, {115, 1.}});
  }
  SECTION("after an offset")
  {
    f.play(64);
    f.root->offset(at(275));
    f.play(192);
    CHECK(f.heard(64) == hits{{15, 1.}, {115, 1.}});
  }
  SECTION("back to where it already played")
  {
    f.play(320);
    f.root->transport(at(180));
    f.play(192);
    CHECK(f.heard(320) == hits{{10, 1.}, {110, 1.}});
  }
}

TEST_CASE("track: a part of the content loops after what is before it", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(
      150,
      {.length = at(300),
       .loop_start = at(40),
       .loop_length = at(30),
       .end = clip_end_mode::loop},
      100);
  auto sound = click(100, 10);
  sound[50] = 2.f;
  sound[80] = 3.f;
  f.add_sound(c, sound);

  SECTION("forward")
  {
    f.publish();
    f.root->start();
    f.play(640);
    hits expected{{160, 1.}};
    for(int i = 200; i < 450; i += 30)
      expected.emplace_back(i, 2.);
    CHECK(f.heard() == expected);
    CHECK(f.track->playing().empty());
  }
  SECTION("after a seek in the loop, and one before it")
  {
    const bool offset = GENERATE(false, true);
    f.publish();
    f.root->start();
    f.play(64);
    const auto seek = [&](double date) {
      if(offset)
        f.root->offset(at(date));
      else
        f.root->transport(at(date));
    };
    seek(245); // 95 played: 65 in the content
    f.play(64);
    CHECK(f.heard(64) == hits{{15, 2.}, {45, 2.}});
    seek(155);
    f.play(64);
    CHECK(f.heard(128) == hits{{5, 1.}, {45, 2.}});
  }
  SECTION("the notes end with the loop")
  {
    f.add_notes(c, {{at(45), at(45), 60, 100}, {at(5), at(60), 64, 100}});
    f.publish();
    f.root->start();
    f.play(256);
    using event = midi_sink::event;
    auto& e = f.midi_out->events;
    std::stable_sort(e.begin(), e.end(), [](auto& a, auto& b) {
      return std::pair{a.sample, a.on} < std::pair{b.sample, b.on};
    });
    REQUIRE(e.size() >= 6);
    CHECK(e[0] == event{155, 64, true});
    CHECK(e[1] == event{195, 60, true});
    int held = 0, highest = 0;
    for(const auto& n : e)
    {
      held += n.on ? 1 : -1;
      highest = std::max(highest, held);
      if(n.on && n.pitch == 60)
        CHECK((n.sample - 195) % 30 == 0);
    }
    CHECK(highest == 2);
    f.play(320);
    held = 0;
    for(const auto& n : e)
      held += n.on ? 1 : -1;
    CHECK(held == 0);
  }
  SECTION("changed while it plays")
  {
    f.publish();
    f.root->start();
    f.play(192); // 42 in the content
    f.clips[0].settings.loop_length = at(20);
    f.publish();
    f.play(192);
    hits expected;
    for(int i = 200; i < 384; i += 20)
      expected.emplace_back(i - 192, 2.);
    CHECK(f.heard(192) == expected);
  }
}

TEST_CASE("track: the end of the content", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(10, {.content_start = at(-20), .length = at(300)}, 50);
  f.add_sound(c, ramp(50));
  auto p = std::make_shared<probe>();
  c.content()->add_time_process(p);

  SECTION("stop: silence before and after the content")
  {
    f.publish();
    f.root->start();
    f.play(320);
    const auto h = f.heard();
    REQUIRE(h.size() == 50);
    CHECK(h.front() == std::pair<int, double>{30, 1.});
    CHECK(h.back() == std::pair<int, double>{79, 50.});
  }
  SECTION("hold: the content stays on its last date")
  {
    f.clips[0].settings.end = clip_end_mode::hold;
    f.publish();
    f.root->start();
    f.play(192);
    CHECK(f.heard().size() == 50);
    REQUIRE(p->tokens.size() > 2);
    CHECK(p->tokens.back().prev_date == at(50));
    CHECK(p->tokens.back().date == at(50));
    CHECK(p->tokens.back().length_sample == 0);
  }
}

TEST_CASE("track: a process that loops is held at its end, not at its start", "[track]")
{
  struct date_node final : graph_node
  {
    std::vector<int64_t> dates;
    std::string label() const noexcept override { return "date"; }
    void run(const token_request& tk, exec_state_facade) noexcept override
    {
      dates.push_back(tk.date.impl);
    }
  };
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(0, {.length = at(640), .end = clip_end_mode::hold}, 50);
  auto n = std::make_shared<date_node>();
  f.g.add_node(n);
  auto p = std::make_shared<node_process>(n);
  p->set_loops(true);
  p->set_loop_duration(at(50));
  c.content()->add_time_process(p);
  f.publish();
  f.root->start();
  f.play(192);
  REQUIRE(n->dates.size() > 2);
  CHECK(n->dates.back() == at(50).impl - 1);

  // Reached by a seek of the score, it is the same
  f.root->transport(at(300));
  f.play(64);
  CHECK(n->dates.back() == at(50).impl - 1);
  f.root->transport(at(0));
  f.play(64);
  f.root->offset(at(300));
  f.play(64);
  CHECK(n->dates.back() == at(50).impl - 1);

  // A seek there is to the start of the next loop
  token_request still;
  still.prev_date = still.date = at(100);
  p->transport(at(100));
  p->state(still);
  REQUIRE(!n->requested_tokens.empty());
  CHECK(n->requested_tokens.back().date == 0_tv);
}

TEST_CASE("track: two clips meet inside a buffer", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  f.add_sound(f.add(0, {.length = at(100)}, 200), ramp(200, 1.f));
  f.add_sound(
      f.add(100, {.content_start = at(100), .length = at(100)}, 200), ramp(200, 1.f));
  f.publish();
  f.root->start();
  f.play(256);
  // Cut in two, the sound is the one it was.
  for(int i = 0; i < 200; i++)
    REQUIRE(f.out->samples[i] == i + 1.);
  for(int i = 200; i < 256; i++)
    REQUIRE(f.out->samples[i] == 0.);
}

TEST_CASE("track: overlapping clips add up as two cables do", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  f.add_sound(f.add(20, {.length = at(150)}, 300), ramp(300, 1.f));
  f.add_sound(
      f.add(90, {.content_start = at(5), .length = at(150)}, 300), ramp(300, 1000.f));
  f.publish();
  f.root->start();

  // The same two sounds without a track, each with its cable to one inlet.
  auto cables_ptr = std::make_unique<fixture>();
  auto& cables = *cables_ptr;
  const auto add_sound = [&](std::vector<float> v) {
    auto snd = std::make_shared<nodes::sound_ref>();
    auto data = std::make_shared<audio_data>();
    data->data.resize(1);
    data->data[0].assign(v.begin(), v.end());
    snd->set_sound(data, 1, rate);
    snd->m_resampler.reset(0, audio_stretch_mode::None, 1, rate, rate);
    cables.g.add_node(snd);
    cables.connect(&snd->audio_out, &cables.out->in, snd, cables.out);
    return snd;
  };
  auto one = add_sound(ramp(300, 1.f));
  auto two = add_sound(ramp(300, 1005.f));
  for(int b = 0; b < 320; b += bs)
  {
    cables.e.begin_tick();
    const auto request = [&](nodes::sound_ref& n, int first, int last) {
      const int from = std::max(b, first), to = std::min(b + bs, last);
      if(from >= to)
        return;
      token_request t{at(from - first), at(to - first), at(300), at(from - b), 1., {4, 4}, 120.};
      t.start_sample = from - b;
      t.length_sample = to - from;
      n.request(t);
    };
    request(*one, 20, 170);
    request(*two, 90, 240);
    cables.out->request(token_request{at(b), at(b + bs), at(1000), {}, 1., {4, 4}, 120.});
    cables.g.state(cables.e);
    cables.e.commit();
  }

  f.play(320);
  CHECK(f.out->samples[19] == 0.);
  CHECK(f.out->samples[20] == 1.);
  CHECK(f.out->samples[100] == 81. + 1015.);
  CHECK(f.out->samples == cables.out->samples);
}

TEST_CASE("track: fades and gain", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(
      10,
      {.length = at(200), .fade_in = at(100), .fade_out = at(50), .gain = 0.5,
       .end = clip_end_mode::loop},
      70);
  f.add_sound(c, std::vector<float>(400, 1.f));
  f.publish();
  f.root->start();
  f.play(256);
  for(int i = 0; i < 200; i++)
  {
    CAPTURE(i);
    double g = 0.5;
    if(i < 100)
      g *= i / 100.;
    if(i > 150)
      g *= (200 - i) / 50.;
    REQUIRE(f.out->samples[10 + i] == Catch::Approx(g).margin(1e-6));
  }
}

TEST_CASE("track: bent fades", "[track]")
{
  for(const auto [in, out] : {std::pair{3., 0.25}, {1., 16.}, {1. / 16., 1.}})
  {
    auto ptr = std::make_unique<fixture>();
    auto& f = *ptr;
    auto& c = f.add(
        10,
        {.length = at(200), .fade_in = at(100), .fade_out = at(50),
         .fade_in_power = in, .fade_out_power = out, .gain = 0.5,
         .end = clip_end_mode::loop},
        70);
    f.add_sound(c, std::vector<float>(400, 1.f));
    f.publish();
    f.root->start();
    f.play(256);
    for(int i = 0; i < 200; i++)
    {
      CAPTURE(in, out, i);
      double g = 0.5;
      if(i < 100)
        g *= std::pow(i / 100., in);
      if(i > 150)
        g *= std::pow((200 - i) / 50., out);
      REQUIRE(f.out->samples[10 + i] == Catch::Approx(g).margin(1e-6));
    }
  }
}

TEST_CASE("track: the fades of a clip go on in its parts", "[track]")
{
  const auto play = [](bool cut, double speed, double power) {
    auto ptr = std::make_unique<fixture>();
    auto& f = *ptr;
    const auto add = [&](int start, clip_settings s) {
      s.gain = 0.5;
      s.end = clip_end_mode::loop;
      s.fade_in_power = power;
      s.fade_out_power = 1. / power;
      f.add_sound(f.add(start, s, 70), std::vector<float>(400, 1.f));
    };
    if(!cut)
    {
      add(10, {.length = at(200), .fade_in = at(100), .fade_out = at(50)});
    }
    else
    {
      add(10, {.length = at(40), .fade_in = at(100)});
      add(50, {.length = at(130), .fade_in = at(60), .fade_out = at(20),
               .fade_in_done = at(40), .fade_out_left = at(30)});
      add(180, {.length = at(30), .fade_out = at(50)});
    }
    f.publish();
    f.root->start();
    for(int i = 0; i < 6; i++)
      f.play(128, speed);
    return std::vector<double>(f.out->samples.begin(), f.out->samples.end());
  };
  for(const auto [speed, power] : {std::pair{1., 1.}, {0.5, 1.}, {1., 4.}, {0.5, 0.3}})
  {
    const auto whole = play(false, speed, power);
    const auto parts = play(true, speed, power);
    REQUIRE(whole.size() == parts.size());
    for(std::size_t i = 0; i < whole.size(); i++)
    {
      CAPTURE(speed, power, i);
      REQUIRE(parts[i] == Catch::Approx(whole[i]).margin(1e-6));
    }
  }
}

TEST_CASE("track: an image is of one part of a clip that is cut", "[track]")
{
  struct shown final : nodes::graphics_opacity
  {
    float opacity{};
    void run(
        const nodes::forward_node&, const token_request&, exec_state_facade,
        float o) noexcept override
    {
      opacity = o;
    }
  };
  // The opacities at the end of each buffer
  const auto play = [](std::vector<double> cuts, double power) {
    auto ptr = std::make_unique<fixture>();
    auto& f = *ptr;
    std::vector<std::shared_ptr<shown>> clips;
    cuts.push_back(512);
    double from = 0;
    for(const double to : cuts)
    {
      auto& c = f.add(
          from,
          {.length = at(to - from), .fade_in = at(512 - from), .fade_in_done = at(from),
           .fade_in_power = power},
          1000);
      f.add_sound(c, std::vector<float>(1000, 1.f));
      clips.push_back(std::make_shared<shown>());
      std::shared_ptr<nodes::graphics_opacity> o = clips.back();
      static_cast<nodes::interval&>(*c.node).swap_opacity(o);
      from = to;
    }
    f.publish();
    f.root->start();
    std::vector<std::vector<float>> res;
    for(int i = 0; i < 7; i++)
    {
      for(auto& c : clips)
        c->opacity = 0.f;
      f.play(bs);
      auto& all = res.emplace_back();
      for(auto& c : clips)
        if(c->opacity > 0.f)
          all.push_back(c->opacity);
    }
    return res;
  };
  for(const double power : {1., 3.})
  {
    const auto whole = play({}, power);
    for(const double cut : {100., 128., 129., 191.})
    {
      CAPTURE(power, cut);
      const auto parts = play({cut}, power);
      for(std::size_t i = 0; i < whole.size(); i++)
      {
        CAPTURE(i);
        REQUIRE(whole[i].size() == 1);
        REQUIRE(parts[i].size() == 1);
        CHECK(parts[i][0] == Catch::Approx(whole[i][0]).margin(1e-5));
      }
    }
    // As the sound
    for(std::size_t i = 0; i < whole.size(); i++)
      CHECK(whole[i][0] == Catch::Approx(std::pow((i + 1) * bs / 512., power)).margin(1e-5));
  }
}

TEST_CASE("track: at another speed, and backwards", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  f.add_sound(f.add(100, {.length = at(100)}, 100), ramp(100));
  auto p = std::make_shared<probe>();
  f.clips[0].player->content()->add_time_process(p);
  f.publish();
  f.root->start();

  SECTION("twice as fast, the clip lasts half the samples")
  {
    f.play(128, 2.);
    REQUIRE(!p->tokens.empty());
    CHECK(p->tokens.front().start_sample == 50);
    CHECK(p->tokens.front().prev_date == at(0));
    CHECK(p->tokens.back().date == at(100));
    CHECK(p->tokens.back().start_sample + p->tokens.back().length_sample == 36);
  }
  SECTION("backwards, from the end to the start")
  {
    f.play(256);
    p->tokens.clear();
    f.play(256, -1.);
    REQUIRE(!p->tokens.empty());
    CHECK(p->tokens.front().prev_date == at(100));
    CHECK(p->tokens.front().start_sample == 56);
    CHECK(p->tokens.back().date == at(0));
    for(std::size_t i = 1; i < p->tokens.size(); i++)
      CHECK(p->tokens[i].prev_date == p->tokens[i - 1].date);
    CHECK(f.track->playing().empty());
  }
}

TEST_CASE("track: a loop is where it should be after passes under a sample", "[track][speed]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  const auto begin = GENERATE(0, 30);
  auto& c = f.add(
      0,
      {.length = at(1e6),
       .loop_start = at(begin),
       .loop_length = at(130),
       .end = clip_end_mode::loop},
      400);
  auto p = std::make_shared<probe>();
  c.content()->add_time_process(p);
  f.publish();
  f.root->start();
  const auto place = [&](int64_t date) {
    return at(date < begin + 130 ? date : begin + (date - begin) % 130);
  };
  const auto next = [&] {
    p->tokens.clear();
    f.play(64);
    REQUIRE(!p->tokens.empty());
    return p->tokens.front().prev_date;
  };
  f.play(64, 1000.);
  CHECK(next() == place(64000));
  f.play(64, -500.);
  CHECK(next() == place(32064));
  f.play(64, -501.);
  CHECK(next() == place(64));
}

TEST_CASE("track: turning back outside of the content", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  const auto mode = GENERATE(clip_end_mode::stop, clip_end_mode::hold);
  auto& c = f.add(0, {.length = at(640), .end = mode}, 64);
  auto p = std::make_shared<probe>();
  c.content()->add_time_process(p);
  f.publish();
  f.root->start();
  f.play(320);
  p->tokens.clear();
  f.play(256, -1.);
  CHECK(p->tokens.size() == (mode == clip_end_mode::hold ? 4 : 0));
  for(auto& t : p->tokens)
    CHECK(t.prev_date == t.date);

  p->tokens.clear();
  f.play(64, -1.);
  REQUIRE(p->tokens.size() == 1);
  CHECK(p->tokens[0].prev_date == at(64));
  CHECK(p->tokens[0].date == at(0));
}

TEST_CASE("track: a slip while the time stands still", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(0, {.length = at(1000)}, 2000);
  auto p = std::make_shared<probe>();
  c.content()->add_time_process(p);
  f.publish();
  f.root->start();
  f.play(64);
  f.play(64, 0.);
  f.clips[0].settings.content_start = at(500);
  f.publish();
  f.play(128, 0.);
  p->tokens.clear();
  f.play(64);
  REQUIRE(p->tokens.size() == 1);
  CHECK(p->tokens[0].prev_date == at(564));
}

TEST_CASE("track: a content much shorter than the buffer", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(
      0, {.length = at(100000), .fade_in = at(32), .end = clip_end_mode::loop}, 0.5);
  auto p = std::make_shared<probe>();
  c.content()->add_time_process(p);
  f.publish();
  f.root->start();
  const bool backwards = GENERATE(false, true);
  if(backwards)
  {
    f.play(640);
    p->tokens.clear();
  }
  f.play(320, backwards ? -1. : 1.);
  CHECK(p->tokens.size() <= 5 * graph_node::split_requests);
  CHECK(p->tokens.size() >= 5);
  for(auto& t : p->tokens)
  {
    CHECK(t.prev_date <= at(0.5));
    CHECK(t.date <= at(0.5));
  }
}

TEST_CASE("track: the track itself loops", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  f.add_sound(f.add(50, {.length = at(50)}, 50), click(50, 10));
  f.add_sound(f.add(0, {.length = at(120)}, 120), click(120, 5, 3.f));
  f.publish();
  f.track->set_loops(true);
  f.track->set_loop_duration(at(100));
  f.root->start();
  f.play(320);
  CHECK(
      f.heard()
      == hits{{5, 3.}, {60, 1.}, {105, 3.}, {160, 1.}, {205, 3.}, {260, 1.}, {305, 3.}});
}

TEST_CASE("track: notes held across a cut are released", "[track][midi]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(10, {.length = at(100)}, 400);
  f.add_notes(c, {{at(20), at(300), 60, 100}});
  f.publish();
  f.root->start();

  SECTION("at the end of the clip")
  {
    f.play(256);
    REQUIRE(f.midi_out->events.size() == 2);
    CHECK(f.midi_out->events[0] == midi_sink::event{30, 60, true});
    // In the buffer of the cut, and not after it.
    CHECK(!f.midi_out->events[1].on);
    CHECK(f.midi_out->events[1].sample >= 64);
    CHECK(f.midi_out->events[1].sample <= 110);
  }
  SECTION("at the end of the content, in a longer window")
  {
    // A note which ends with the content, and one after it
    const auto mode = GENERATE(clip_end_mode::stop, clip_end_mode::hold);
    f.clips.clear();
    f.midi_out->events.clear();
    f.track->stop();
    auto& d = f.add(10, {.length = at(1000), .end = mode}, 100);
    f.add_notes(d, {{at(20), at(80), 61, 100}, {at(40), at(300), 62, 100}});
    f.publish();
    f.play(512);
    auto ev = f.midi_out->events;
    REQUIRE(ev.size() == 4);
    CHECK(ev[0] == midi_sink::event{30, 61, true});
    CHECK(ev[1] == midi_sink::event{50, 62, true});
    for(int i : {2, 3})
    {
      CHECK(!ev[i].on);
      CHECK(ev[i].sample >= 109);
      CHECK(ev[i].sample <= 110);
    }

    // It plays again when the playhead comes back
    f.midi_out->events.clear();
    f.root->transport(at(0));
    f.play(512);
    CHECK(f.midi_out->events.size() == 4);
  }
  SECTION("when a seek leaves the clip")
  {
    f.play(64);
    f.root->transport(at(2000));
    f.play(64);
    CHECK(f.midi_out->events == std::vector<midi_sink::event>{{30, 60, true}, {64, 60, false}});
  }
  SECTION("when the clip is muted")
  {
    f.play(64);
    f.clips[0].muted = true;
    f.publish();
    f.play(64);
    CHECK(f.midi_out->events == std::vector<midi_sink::event>{{30, 60, true}, {64, 60, false}});
  }
}

TEST_CASE("track: edits while playing", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  f.add_sound(f.add(0, {.length = at(1000)}, 1000), ramp(1000));
  f.publish();
  f.root->start();
  f.play(64);

  SECTION("a clip added under the playhead starts in place")
  {
    f.add_sound(f.add(32, {.length = at(200)}, 200), ramp(200, 10000.f));
    f.publish();
    f.play(64);
    CHECK(f.out->samples[64] == 65. + 10000. + 32.);
  }
  SECTION("a slip moves the content")
  {
    f.clips[0].settings.content_start = at(100);
    f.publish();
    f.play(64);
    CHECK(f.out->samples[64] == 165.);
  }
  SECTION("a new gain does not move it")
  {
    auto p = std::make_shared<probe>();
    f.clips[0].player->content()->add_time_process(p);
    const int before = p->transports;
    f.clips[0].settings.gain = 0.5;
    f.publish();
    f.play(64);
    CHECK(f.out->samples[64] == 32.5);
    CHECK(p->transports == before);
  }
  SECTION("a clip taken away stops")
  {
    auto player = f.clips[0].player;
    f.clips.clear();
    f.publish();
    f.track->forget(*player);
    CHECK(!player->running());
    f.play(64);
    CHECK(f.heard(64).empty());
  }
}

TEST_CASE("track: a clip whose nodes go away, and a muted track", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& a = f.add(0, {.length = at(10000)}, 10000);
  f.add_sound(a, std::vector<float>(10000, 1.f));
  auto& b = f.add(0, {.length = at(10000)}, 10000);
  f.add_sound(b, std::vector<float>(10000, 2.f));
  f.publish();
  f.root->start();
  f.play(2 * bs);
  CHECK(f.track->last_date() == at(2 * bs));
  CHECK(f.out->samples.back() == 3.);

  // Its place in the content stays, silent
  auto released = f.track->release(a);
  CHECK(released.get() == &a);
  CHECK(f.track->playing().size() == 1);
  CHECK(!f.track->release(a));
  f.play(bs);
  CHECK(f.out->samples.back() == 2.);

  // What is published while the track is muted is muted too
  f.track->mute(true);
  f.publish();
  f.play(bs);
  CHECK(f.out->samples.back() == 0.);
  f.track->mute(false);
  f.play(bs);
  CHECK(f.out->samples.back() == 3.);

  f.track->stop();
  CHECK(f.track->last_date() == at(0));
}

TEST_CASE("track: a bypassed track silences its clips", "[track][bypass]")
{
  net::generic_device dev;
  auto level = net::create_node(dev, "/level").create_parameter(val_type::FLOAT);
  std::vector<float> got;
  level->add_callback([&](const value& v) { got.push_back(convert<float>(v)); });
  ossia::state st;
  st.add(message{{*level}, 1.f});

  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& a = f.add(0, {.length = at(100000)}, 100000);
  f.add_sound(a, std::vector<float>(100000, 1.f));
  auto& cue = f.add(1000, {.length = at(10)}, 0);
  f.add_state(*cue.start_event(), st, f.g);
  f.start_states.emplace_back(1, st);
  f.publish();
  f.root->start();
  f.play(2 * bs);
  REQUIRE(f.out->samples.back() == 1.);

  // In 10 ms, without a click
  constexpr int faded = 9 * bs;
  f.track->bypass(true);
  f.play(faded);
  CHECK(f.out->samples.back() == 0.);
  for(std::size_t i = 1; i < f.out->samples.size() - faded; i++)
    CHECK(f.out->samples[i] == 1.);
  for(std::size_t i = f.out->samples.size() - faded; i < f.out->samples.size(); i++)
    REQUIRE(std::abs(f.out->samples[i] - f.out->samples[i - 1]) < 0.02);

  // What is published meanwhile is silent too, and nothing is sent
  auto& b = f.add(0, {.length = at(100000)}, 100000);
  f.add_sound(b, std::vector<float>(100000, 2.f));
  f.publish();
  const auto before = f.out->samples.size();
  f.play(16 * bs);
  CHECK(f.heard(before).empty());
  CHECK(got.empty());
  f.root->transport(at(2000));
  f.play(bs);
  CHECK(got.empty());

  f.track->bypass(false);
  f.play(faded);
  CHECK(f.out->samples.back() == 3.);
}

TEST_CASE("track: states of the clips", "[track][state]")
{
  net::generic_device dev;
  const auto param = [&](const char* name, val_type t) {
    return net::create_node(dev, name).create_parameter(t);
  };
  auto level = param("/level", val_type::FLOAT);
  auto other = param("/other", val_type::FLOAT);
  auto go = param("/go", val_type::IMPULSE);
  std::vector<std::pair<std::string, float>> got;
  level->add_callback([&](const value& v) { got.emplace_back("level", convert<float>(v)); });
  other->add_callback([&](const value& v) { got.emplace_back("other", convert<float>(v)); });
  go->add_callback([&](const value&) { got.emplace_back("go", 0.f); });
  using sent = std::vector<std::pair<std::string, float>>;
  const auto st = [&](std::initializer_list<message> ms) {
    ossia::state s;
    for(auto& m : ms)
      s.add(m);
    return s;
  };

  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  // A cue: no process, no duration.
  auto& a = f.add(100, {.length = at(100)}, 0);
  const auto sa = st({message{{*level}, 1.f}, message{{*other}, 10.f}, message{{*go}, ossia::impulse{}}});
  f.add_state(*a.start_event(), sa, f.g);
  f.start_states.emplace_back(0, sa);
  const auto se = st({message{{*level}, 2.f}});
  f.add_state(*a.end_event(), se, f.g);
  f.end_states.emplace_back(0, se);
  auto& b = f.add(300, {.length = at(100)}, 50);
  const auto sb = st({message{{*level}, 3.f}});
  f.add_state(*b.start_event(), sb, f.g);
  f.start_states.emplace_back(1, sb);
  f.publish();
  f.root->start();

  SECTION("those of clips without nodes, at the same time")
  {
    auto states = std::make_shared<clip_states>();
    states->start.add(sa);
    states->end.add(se);
    f.clips[0].player = nullptr;
    f.clips[0].states = states;
    // Another one at the same place
    f.clips.push_back(f.clips[0]);
    f.clips.back().states = nullptr;
    f.publish();
    f.play(64);
    CHECK(got.empty());
    f.play(64);
    CHECK(got == sent{{"level", 1.f}, {"other", 10.f}, {"go", 0.f}});
    got.clear();
    f.play(128);
    CHECK(got == sent{{"level", 2.f}});
  }
  SECTION("each is sent as the playhead passes")
  {
    f.play(128);
    CHECK(got == sent{{"level", 1.f}, {"other", 10.f}, {"go", 0.f}});
    got.clear();
    f.play(128);
    CHECK(got == sent{{"level", 2.f}});
    got.clear();
    f.play(256);
    CHECK(got == sent{{"level", 3.f}});
  }
  SECTION("an offset sends the last value of each address once, and no event")
  {
    const bool by_offset = GENERATE(true, false);
    if(by_offset)
      f.root->offset(at(200));
    else
      f.root->transport(at(200));
    CHECK(got.empty());
    f.play(64);
    CHECK(got == (by_offset ? sent{{"level", 2.f}, {"other", 10.f}} : sent{}));
    got.clear();
    f.play(64);
    CHECK(got == sent{{"level", 3.f}});
  }
  SECTION("inside of the clip")
  {
    const bool by_offset = GENERATE(true, false);
    if(by_offset)
      f.root->offset(at(120));
    else
      f.root->transport(at(120));
    f.play(64);
    CHECK(got == (by_offset ? sent{{"level", 1.f}, {"other", 10.f}} : sent{}));
  }
  SECTION("a muted clip sends nothing")
  {
    f.clips[0].muted = true;
    f.publish();
    f.root->transport(at(250));
    f.play(128);
    CHECK(got == sent{{"level", 3.f}});
  }
}

TEST_CASE("clip: held by an interval", "[track][clip]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(0, {}, 100);
  f.add_sound(c, ramp(100));
  auto player = f.clips[0].player;
  f.clips.clear();
  f.publish();
  player->set_settings(
      {.content_start = at(40), .length = at(150), .end = clip_end_mode::loop});
  f.root->add_time_process(player);
  f.root->start();
  f.play(64);
  CHECK(f.out->samples[0] == 41.);
  CHECK(f.out->samples[59] == 100.);
  CHECK(f.out->samples[60] == 1.);
  f.root->transport(at(70));
  f.play(64);
  CHECK(f.out->samples[64] == 11.);
  f.root->remove_time_process(player.get());
}

TEST_CASE("track: what comes in or out of the clips is handed over in each buffer", "[track]")
{
  const auto handed
      = GENERATE(&ossia::track::clip_inputs, &ossia::track::clip_outputs);
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto in = std::make_shared<nodes::forward_node>();
  auto src = std::make_shared<constant_source>();
  f.g.add_node(in);
  f.g.add_node(src);
  f.root->add_time_process(std::make_shared<node_process>(src));
  f.connect(&src->out, in->root_inputs()[0], src, in);
  f.connect(in->root_outputs()[0], &f.out->in, in, f.out);
  f.publish();
  f.root->start();
  f.play(4 * bs);
  CHECK(std::ranges::count(f.out->samples, 1.) == 0);

  auto& node = f.track.get()->*handed;
  node = in;
  f.play(4 * bs);
  CHECK(std::ranges::count(f.out->samples, 1.) == 4 * bs);

  node = {};
  f.play(4 * bs);
  CHECK(std::ranges::count(f.out->samples, 1.) == 4 * bs);
}

TEST_CASE("track: the level of the fades of a clip", "[track]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(
      10,
      {.length = at(400), .fade_in = at(100), .fade_out = at(150), .gain = 0.5,
       .end = clip_end_mode::loop},
      70);
  f.add_sound(c, std::vector<float>(400, 1.f));
  auto level = std::make_shared<nodes::fade_level_node>();
  auto sink = std::make_shared<level_sink>();
  f.g.add_node(level);
  f.g.add_node(sink);
  f.root->add_time_process(std::make_shared<node_process>(sink));
  f.connect(&level->level_out, &sink->in, level, sink);
  f.publish();
  f.root->start();

  SECTION("nothing runs when nobody asks for it")
  {
    f.play(512);
    CHECK(sink->values.empty());
  }
  SECTION("one by buffer, which is what the sound gets without the gain")
  {
    c.fade_level = level;
    f.play(512);
    REQUIRE(sink->values.size() == 7);
    CHECK(sink->values[0].first == 10);
    CHECK(sink->values.back().second == 0.f);
    CHECK(std::ranges::count(sink->values, 1.f, &std::pair<int64_t, float>::second) == 3);
    for(int i = 0; i < 6; i++)
    {
      CAPTURE(i);
      CHECK(sink->values[i].first == (i == 0 ? 10 : i * bs));
      const double heard = f.out->samples[(i + 1) * bs];
      CHECK(sink->values[i].second == Catch::Approx(heard / 0.5).margin(1e-5));
    }
  }
  SECTION("where the content does not play")
  {
    c.fade_level = level;
    f.clips[0].settings.end = clip_end_mode::stop;
    f.publish();
    f.play(512);
    CHECK(sink->values.size() == 7);
    CHECK(sink->values.back().second == 0.f);
  }
}

namespace
{
expression_ptr above(net::parameter_base& p, int v = 0)
{
  return expressions::make_expression_atom(
      destination{p}, expressions::comparator::GREATER, ossia::value{v});
}

//! A clip of a track, and the same box in a scenario: from 100 to 230.
struct clip_and_box : fixture
{
  struct received
  {
    int at{};
    float value{};
    bool operator==(const received&) const = default;
    friend std::ostream& operator<<(std::ostream& o, const received& m)
    {
      return o << m.at << ':' << m.value;
    }
  };
  using sent = std::vector<received>;
  struct side
  {
    std::shared_ptr<audio_sink> out = std::make_shared<audio_sink>();
    net::parameter_base* address{};
    sent messages;
    time_event* start{};
    time_event* end{};
  };

  net::generic_device dev{"dev"};
  net::parameter_base& go = *net::create_node(dev, "/go").create_parameter(val_type::INT);
  net::parameter_base& end_go
      = *net::create_node(dev, "/end").create_parameter(val_type::INT);
  std::shared_ptr<ossia::scenario> scenario = std::make_shared<ossia::scenario>();
  std::shared_ptr<clip_ends> ends = std::make_shared<clip_ends>();
  side box, placed;
  std::vector<std::shared_ptr<time_sync>> syncs;

  explicit clip_and_box(bool has_nodes = true)
  {
    e.register_device(&dev);
    const auto setup = [&](side& s, const char* name) {
      s.address = net::create_node(dev, name).create_parameter(val_type::FLOAT);
      s.address->add_callback([this, &s](const ossia::value& v) {
        s.messages.emplace_back(int(out->samples.size()), v.get<float>());
      });
    };
    setup(box, "/box");
    setup(placed, "/clip");
    const auto set = [](side& s, float v) {
      ossia::state st;
      st.add(message{{*s.address}, v});
      return st;
    };

    root->add_time_process(scenario);
    g.add_node(scenario->node);
    root->add_time_process(std::make_shared<node_process>(box.out));
    g.add_node(box.out);
    connect(scenario->node->root_outputs()[0], &box.out->in, scenario->node, box.out);
    const auto sync = [&] {
      auto s = std::make_shared<time_sync>();
      auto ev = *s->emplace(s->get_time_events().begin(), {}, {});
      scenario->add_time_sync(s);
      syncs.push_back(s);
      return ev.get();
    };
    const auto interval = [&](time_event& a, time_event& b, double length) {
      auto itv = time_interval::create({}, a, b, at(length), at(length), at(length));
      scenario->add_time_interval(itv);
      g.add_node(itv->node);
      connect(
          itv->node->root_outputs()[0], scenario->node->root_inputs()[0], itv->node,
          scenario->node);
      return itv;
    };
    auto& first = *scenario->get_start_time_sync();
    first.emplace(first.get_time_events().begin(), {}, {});
    box.start = sync();
    box.end = sync();
    before = interval(*first.get_time_events().front(), *box.start, 100);
    content = interval(*box.start, *box.end, 130);
    add_state(*box.start, set(box, 1.f), g);
    add_state(*box.end, set(box, 2.f), g);
    auto snd = std::make_shared<nodes::sound_ref>();
    auto data = std::make_shared<audio_data>();
    data->data.push_back({});
    data->data[0].resize(130, 1.f);
    snd->set_sound(data, 1, rate);
    snd->m_resampler.reset(0, audio_stretch_mode::None, 1, rate, rate);
    g.add_node(snd);
    connect(&snd->audio_out, content->node->root_inputs()[0], snd, content->node);
    content->add_time_process(std::make_shared<sound_process>(snd));

    placed.start = ends->start.get();
    placed.end = ends->end.get();
    auto& c = add(100, {.length = at(130)}, 130);
    add_sound(c, std::vector<float>(130, 1.f));
    add_state(*c.start_event(), set(placed, 1.f), g);
    add_state(*c.end_event(), set(placed, 2.f), g);
    clips[0].ends = ends;
    if(!has_nodes)
    {
      clips[0].player = nullptr;
      clips[0].states = std::make_shared<clip_states>();
      clips[0].states->start.add(set(placed, 1.f));
      clips[0].states->end.add(set(placed, 2.f));
    }
    show();
  }
  std::shared_ptr<time_interval> before;
  std::shared_ptr<time_interval> content;

  void show()
  {
    const auto set = [&](float v) {
      ossia::state st;
      st.add(message{{*placed.address}, v});
      return st;
    };
    auto held = std::make_unique<track_content>();
    held->add(clips[0]);
    held->add_state(at(100), true, set(1.f), ends);
    held->add_state(at(230), false, set(2.f), ends);
    held->finish();
    track->swap_content(held);
  }

  //! `end` gives its minimum and its maximum
  void triggers(bool start, std::optional<std::pair<double, double>> end)
  {
    const auto never = [] { return expressions::make_expression_false(); };
    clips[0].until = ossia::time_value{Infinite};
    if(start)
    {
      before->set_max_duration(Infinite);
      syncs[0]->set_expression(never());
      ends->start_sync->set_expression(never());
    }
    if(end)
    {
      const auto max = end->second > 0 ? at(end->second) : ossia::time_value{Infinite};
      content->set_min_duration(at(end->first));
      content->set_max_duration(max);
      clips[0].settings.min_length = at(end->first);
      clips[0].settings.max_length = max;
      syncs[1]->set_expression(never());
      ends->end_sync->set_expression(never());
    }
    show();
  }
  void each_start(auto f)
  {
    f(*syncs[0]);
    f(*ends->start_sync);
  }
  void each_end(auto f)
  {
    f(*syncs[1]);
    f(*ends->end_sync);
  }
  void press_start()
  {
    each_start([](time_sync& s) { s.start_trigger_request(); });
  }
  void press_end()
  {
    each_end([](time_sync& s) { s.start_trigger_request(); });
  }
  void bars()
  {
    root->set_time_signature_map(
        time_signature_map{{ossia::time_value{}, time_signature{4, 4}}});
    root->set_quarter_duration(double(at(100).impl));
  }
  void loop(double samples)
  {
    for(time_process* p : {(time_process*)track.get(), (time_process*)scenario.get()})
    {
      p->set_loops(true);
      p->set_loop_duration(at(samples));
    }
  }

  void conditions(auto on_start, auto on_end)
  {
    for(auto s : {&box, &placed})
    {
      s->start->set_expression(on_start());
      s->end->set_expression(on_end());
    }
  }
  void offsets(time_event::offset_behavior start, time_event::offset_behavior end)
  {
    for(auto s : {&box, &placed})
    {
      s->start->set_offset_behavior(start);
      s->end->set_offset_behavior(end);
    }
  }
  static std::vector<int> sounding(const audio_sink& s)
  {
    std::vector<int> res;
    for(int i = 0; i < int(s.samples.size()); i++)
      if(s.samples[i] != 0.)
        res.push_back(i);
    return res;
  }
};
}

TEST_CASE("track: conditions are those of a scenario", "[track][condition]")
{
  const bool has_nodes = GENERATE(true, false);
  auto ptr = std::make_unique<clip_and_box>(has_nodes);
  auto& f = *ptr;
  f.conditions([&] { return above(f.go); }, [&] { return above(f.end_go); });
  const int on_start = GENERATE(0, 1);
  const int on_end = GENERATE(0, 1);
  CAPTURE(has_nodes, on_start, on_end);
  f.go.push_value(on_start);
  f.end_go.push_value(on_end);
  const auto same = [&] {
    CHECK(f.placed.messages == f.box.messages);
    if(has_nodes)
      CHECK(f.sounding(*f.out) == f.sounding(*f.box.out));
  };
  const auto values = [&] {
    std::vector<float> res;
    for(auto& [at, v] : f.placed.messages)
      res.push_back(v);
    return res;
  };
  using floats = std::vector<float>;

  SECTION("played through")
  {
    f.root->start();
    f.play(384);
    same();
    CHECK(values() == (!on_start ? floats{} : on_end ? floats{1.f, 2.f} : floats{1.f}));
    if(has_nodes)
      CHECK(f.sounding(*f.out).size() == (on_start ? 130 : 0));
  }
  SECTION("a value that changes after the start")
  {
    f.root->start();
    f.play(128);
    f.go.push_value(!on_start);
    f.end_go.push_value(!on_end);
    f.play(256);
    same();
    CHECK(values() == (!on_start ? floats{} : !on_end ? floats{1.f, 2.f} : floats{1.f}));
  }
  SECTION("after a seek")
  {
    using enum time_event::offset_behavior;
    const auto start = GENERATE(EXPRESSION_TRUE, EXPRESSION_FALSE, EXPRESSION);
    const auto end = GENERATE(EXPRESSION_TRUE, EXPRESSION_FALSE, EXPRESSION);
    const int to = GENERATE(100, 150, 300);
    CAPTURE(int(start), int(end), to);
    f.offsets(start, end);
    f.root->start();
    f.root->offset(at(to));
    f.play(256);
    same();
  }
  SECTION("in a parent that loops")
  {
    for(time_process* p : {(time_process*)f.track.get(), (time_process*)f.scenario.get()})
    {
      p->set_loops(true);
      p->set_loop_duration(at(320));
    }
    f.root->start();
    f.play(320);
    f.go.push_value(!on_start);
    f.play(320);
    f.go.push_value(on_start);
    f.play(320);
    same();
    if(on_end)
      CHECK(values().size() == (on_start ? 4 : 2));
  }
  SECTION("removed while it is skipped, or plays")
  {
    f.root->start();
    f.play(128);
    f.conditions(
        [] { return expressions::make_expression_true(); },
        [] { return expressions::make_expression_true(); });
    f.play(256);
    same();
    CHECK(values() == (on_start ? floats{1.f, 2.f} : floats{}));
  }
}

TEST_CASE("track: a clip whose condition is false is not under what plays", "[track][condition]")
{
  auto ptr = std::make_unique<clip_and_box>();
  auto& f = *ptr;
  f.conditions([&] { return above(f.go); }, [&] { return above(f.end_go); });
  f.root->start();
  f.play(128);
  CHECK(f.track->playing().empty());
  // An edit does not start it either
  f.go.push_value(1);
  f.publish();
  f.play(64);
  CHECK(f.track->playing().empty());
  CHECK(f.sounding(*f.out).empty());
}

TEST_CASE("track: a trigger at the start is the one of a scenario", "[track][trigger]")
{
  const bool has_nodes = GENERATE(true, false);
  auto ptr = std::make_unique<clip_and_box>(has_nodes);
  auto& f = *ptr;
  f.triggers(true, {});
  using sent = clip_and_box::sent;
  const auto same = [&] {
    CHECK(f.placed.messages == f.box.messages);
    if(has_nodes)
      CHECK(f.sounding(*f.out) == f.sounding(*f.box.out));
  };

  SECTION("it is waited for")
  {
    f.root->start();
    f.play(640);
    same();
    CHECK(f.placed.messages.empty());
  }
  SECTION("asked for at each buffer")
  {
    const int when = GENERATE(0, 64, 128, 192, 320);
    const bool latched = GENERATE(false, true);
    CAPTURE(when, latched);
    f.each_start([&](time_sync& s) { s.set_trigger_latched(latched); });
    f.root->start();
    f.play(when);
    f.press_start();
    f.play(640);
    same();
    // What is asked for before its date is for nothing, unless it is kept
    CHECK(f.placed.messages.size() == (when > 64 || latched ? 2 : 0));
  }
  SECTION("on an expression")
  {
    f.each_start([&](time_sync& s) { s.set_expression(above(f.go)); });
    f.root->start();
    f.play(256);
    CHECK(f.placed.messages.empty());
    f.go.push_value(1);
    f.play(256);
    same();
    CHECK(f.placed.messages.size() == 2);
  }
  SECTION("then its condition")
  {
    f.conditions(
        [&] { return above(f.go); }, [] { return expressions::make_expression_true(); });
    const bool plays = GENERATE(false, true);
    f.go.push_value(!plays);
    f.root->start();
    f.play(192);
    f.go.push_value(plays);
    f.press_start();
    f.play(64);
    f.go.push_value(!plays);
    f.press_start();
    f.play(256);
    same();
    CHECK(f.placed.messages.size() == (plays ? 2 : 0));
  }
  SECTION("quantized")
  {
    f.bars();
    const double rate = GENERATE(1., 4.);
    const int when = GENERATE(128, 192, 256, 448);
    CAPTURE(rate, when);
    f.each_start([&](time_sync& s) { s.set_sync_rate(rate); });
    f.root->start();
    f.play(when);
    f.press_start();
    f.play(1024);
    same();
    CHECK(f.placed.messages.size() == 2);
    if(has_nodes)
      CHECK(f.sounding(*f.out).front() % int(400 / rate) == 0);
  }
  SECTION("after a seek")
  {
    const int to = GENERATE(50, 100, 150, 230, 300);
    const bool pressed = GENERATE(false, true);
    CAPTURE(to, pressed);
    f.root->start();
    f.root->offset(at(to));
    f.play(128);
    if(pressed)
      f.press_start();
    f.play(256);
    same();
  }
  SECTION("sought while it waits, or plays")
  {
    const bool pressed = GENERATE(false, true);
    f.root->start();
    f.play(192);
    if(pressed)
      f.press_start();
    f.play(64);
    const int to = GENERATE(0, 50, 150, 300);
    CAPTURE(pressed, to);
    f.root->transport(at(to));
    f.play(128);
    f.press_start();
    f.play(256);
    CHECK(f.placed.messages == f.box.messages);
    if(!has_nodes)
      return;
    // The box can lose one sample where it is moved to
    const auto clip = f.sounding(*f.out), box = f.sounding(*f.box.out);
    REQUIRE(clip.empty() == box.empty());
    if(!clip.empty())
    {
      CHECK(clip.back() == box.back());
      CHECK(box.front() - clip.front() <= 1);
    }
  }
  SECTION("in a parent that loops")
  {
    f.loop(320);
    f.root->start();
    f.play(192);
    f.press_start();
    f.play(384);
    f.press_start();
    f.play(384);
    same();
    CHECK(!f.placed.messages.empty());
  }
  SECTION("removed while it is waited for")
  {
    f.root->start();
    f.play(192);
    f.each_start([](time_sync& s) {
      s.set_expression(expressions::make_expression_true());
    });
    f.play(256);
    CHECK(f.placed.messages.size() == 2);
    CHECK(f.placed.messages == sent{{192, 1.f}, {320, 2.f}});
  }
}

TEST_CASE("track: a trigger at the end is the one of a scenario", "[track][trigger]")
{
  const bool has_nodes = GENERATE(true, false);
  auto ptr = std::make_unique<clip_and_box>(has_nodes);
  auto& f = *ptr;
  const auto same = [&] {
    CHECK(f.placed.messages == f.box.messages);
    if(has_nodes)
      CHECK(f.sounding(*f.out) == f.sounding(*f.box.out));
  };
  const std::pair<double, double> bounds
      = GENERATE(std::pair{0., 0.}, std::pair{60., 0.}, std::pair{0., 200.},
                 std::pair{60., 200.}, std::pair{130., 130.});
  CAPTURE(has_nodes, bounds.first, bounds.second);
  f.triggers(false, bounds);

  SECTION("not asked for")
  {
    f.root->start();
    f.play(640);
    same();
    CHECK(f.placed.messages.size() == (bounds.second > 0 ? 2 : 1));
  }
  SECTION("asked for at each buffer")
  {
    const int when = GENERATE(0, 64, 128, 192, 256, 320);
    const bool latched = GENERATE(false, true);
    CAPTURE(when, latched);
    f.each_end([&](time_sync& s) { s.set_trigger_latched(latched); });
    f.root->start();
    f.play(when);
    f.press_end();
    f.play(640);
    same();
  }
  SECTION("quantized")
  {
    f.bars();
    f.each_end([&](time_sync& s) { s.set_sync_rate(4.); });
    f.root->start();
    f.play(192);
    f.press_end();
    f.play(640);
    same();
  }
  SECTION("then its condition")
  {
    f.conditions(
        [] { return expressions::make_expression_true(); },
        [&] { return above(f.end_go); });
    f.end_go.push_value(GENERATE(0, 1));
    f.root->start();
    f.play(192);
    f.press_end();
    f.play(512);
    same();
  }
  SECTION("after a seek")
  {
    const int to = GENERATE(50, 100, 120, 200, 230, 300);
    CAPTURE(to);
    f.root->start();
    f.root->offset(at(to));
    f.play(64);
    f.press_end();
    f.play(448);
    same();
  }
  SECTION("in a parent that loops")
  {
    f.loop(320);
    f.root->start();
    f.play(192);
    f.press_end();
    f.play(512);
    f.press_end();
    f.play(384);
    same();
  }
}

TEST_CASE("track: a clip that is late makes way for the next one", "[track][trigger]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  const bool on_start = GENERATE(true, false);
  for(int i : {0, 1})
  {
    auto& c = f.add(100 + 300 * i, {.length = at(200)}, 400);
    f.add_sound(c, std::vector<float>(400, 1.f + i));
  }
  auto& c = f.clips[0];
  c.until = at(400);
  c.ends = std::make_shared<clip_ends>();
  auto& sync = on_start ? *c.ends->start_sync : *c.ends->end_sync;
  sync.set_expression(expressions::make_expression_false());
  const bool fades = GENERATE(false, true);
  if(fades)
    c.settings.fade_out = at(40);
  f.publish();
  CAPTURE(on_start, fades);
  const auto& heard = f.out->samples;

  SECTION("which is played at its date")
  {
    f.root->start();
    f.play(320);
    if(on_start)
      sync.start_trigger_request();
    f.play(384);
    CHECK(heard[on_start ? 319 : 99] == 0.);
    CHECK(heard[on_start ? 384 : 100] > 0.9);
    CHECK(heard[on_start ? 383 : 99] == 0.);
    CHECK(heard[359] == (on_start ? 0. : 1.));
    CHECK((heard[390] < 1.) == fades);
    CHECK(heard[399] > 0.);
    CHECK((heard[399] < 0.1) == fades);
    for(int i = 400; i < 600; i++)
      REQUIRE(heard[i] == 2.);
    CHECK(heard[600] == 0.);
    CHECK(c.ends->at == clip_ends::phase::done);
  }
  SECTION("even if it did not start")
  {
    if(!on_start)
      return;
    f.root->start();
    f.play(448);
    CHECK_FALSE(sync.is_evaluating());
    sync.start_trigger_request();
    f.play(256);
    CHECK(f.heard().front() == std::pair{400, 2.});
    CHECK(f.heard().size() == 200);
  }
  SECTION("after the trigger at its end, it fades out")
  {
    if(on_start)
      return;
    f.root->start();
    f.play(192);
    sync.start_trigger_request();
    f.play(128);
    CHECK(heard[255] == 1.);
    CHECK((heard[256] > 0.9) == fades);
    CHECK((heard[290] > 0.) == fades);
    CHECK(heard[297] == 0.);
    CHECK(f.track->playing().empty());
  }
}

TEST_CASE("track: turning back after a clip with a trigger does not start it", "[track][trigger][speed]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  const auto max = GENERATE(ossia::time_value{Infinite}, at(300));
  auto& c = f.add(100, {.length = at(200), .max_length = max}, 1000);
  auto p = std::make_shared<probe>();
  c.content()->add_time_process(p);
  f.add_sound(c, std::vector<float>(1000, 1.f));
  f.clips[0].until = at(600);
  f.clips[0].ends = std::make_shared<clip_ends>();
  f.clips[0].ends->end_sync->set_expression(expressions::make_expression_false());
  f.publish();
  f.root->start();
  f.play(640);
  f.play(192, -1.);
  REQUIRE(f.root->get_date() == at(448));

  // As from a seek there
  p->tokens.clear();
  f.play(192);
  CHECK(p->tokens.empty());
  CHECK(f.heard(832).empty());
  CHECK(f.track->playing().empty());
}

TEST_CASE("track: a trigger goes on with the fade that has begun", "[track][trigger]")
{
  auto ptr = std::make_unique<fixture>();
  auto& f = *ptr;
  auto& c = f.add(100, {.length = at(400), .max_length = at(400)}, 600);
  f.add_sound(c, std::vector<float>(600, 1.f));
  auto& s = f.clips[0].settings;
  s.fade_out = at(GENERATE(96, 400));
  s.fade_out_power = GENERATE(1., 2.);
  s.fade_out_left = at(GENERATE(0, 50));
  s.fade_in = at(GENERATE(0, 380));
  const bool quantized = GENERATE(false, true);
  CAPTURE(
      s.fade_out.impl / flicks, s.fade_out_power, s.fade_out_left.impl / flicks,
      s.fade_in.impl / flicks, quantized);
  auto ends = std::make_shared<clip_ends>();
  ends->end_sync->set_expression(expressions::make_expression_false());
  f.clips[0].ends = ends;
  f.clips[0].until = ossia::time_value{Infinite};
  if(quantized)
  {
    f.root->set_time_signature_map(
        time_signature_map{{ossia::time_value{}, time_signature{4, 4}}});
    f.root->set_quarter_duration(double(at(110).impl));
    ends->end_sync->set_sync_rate(4.);
  }
  nodes::interval::envelope_t whole{
      .length = at(400).impl,
      .fade_in = s.fade_in.impl,
      .fade_out = s.fade_out.impl,
      .fade_out_left = s.fade_out_left.impl,
      .fade_out_power = s.fade_out_power};
  f.publish();
  f.root->start();
  f.play(384);
  ends->end_sync->start_trigger_request();
  f.play(256);
  for(int i = 0; i < 400; i++)
  {
    CAPTURE(i);
    REQUIRE(f.out->samples[100 + i] == Catch::Approx(whole.at(at(i).impl)).margin(1e-6));
  }
  for(int i = 500; i < 640; i++)
    REQUIRE(f.out->samples[i] == 0.);
}

TEST_CASE("track: a trigger is asked once in a buffer played in parts", "[track][trigger]")
{
  using namespace played_in_parts;
  const bool has_nodes = GENERATE(true, false);
  const bool at_end = GENERATE(false, true);
  const double rate = GENERATE(0., 4.);
  const std::size_t yes = rate > 0. ? GENERATE(2, 100) : GENERATE(1, 2, 3, 100);
  CAPTURE(has_nodes, at_end, rate, yes);
  auto ptr = std::make_unique<clip_and_box>(has_nodes);
  auto& f = *ptr;
  if(at_end)
    f.triggers(false, std::pair{60., 0.});
  else
    f.triggers(true, {});
  f.bars();
  std::vector<int64_t> box, clip;
  const auto now = [&] { return int64_t(f.out->samples.size()); };
  const auto listen = [&](time_sync& s, std::vector<int64_t>& at) {
    s.set_expression(expressions::make_expression_generic<asked>(now, at, yes));
    s.set_sync_rate(rate);
  };
  listen(*f.syncs[at_end], box);
  listen(at_end ? *f.ends->end_sync : *f.ends->start_sync, clip);
  holder parts{f.g, *f.root, at(bs), 12, {f.scenario, f.track}};

  f.root->start();
  parts.cut();
  f.play(640);
  CAPTURE(box, clip);
  // A quantized one is looked at before and after what a part plays
  CHECK(times_in_a_buffer(box) <= (rate > 0. ? 2 : 1));
  CHECK(clip == box);
  CHECK(f.placed.messages == f.box.messages);
  CHECK(f.box.messages.size() == (yes < 100 ? 2 : at_end ? 1 : 0));
  if(has_nodes)
    CHECK(f.sounding(*f.out) == f.sounding(*f.box.out));
}
