// The clips of a launcher start and stop on the sample they are asked for,
// whoever asks: a hand, a scene, a port, or the clip before them.
//
// A bar is 1000 samples, a buffer 64: bar 1 is on sample 40 of buffer 15.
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
#include <ossia/dataflow/step_gate.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/expression/expression_generic.hpp>
#include <ossia/editor/scenario/launch_trigger.hpp>
#include <ossia/editor/scenario/launcher.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/editor/state/message.hpp>
#include <ossia/editor/state/state.hpp>
#include <ossia/editor/state/state_element.hpp>
#include <ossia/network/base/protocol.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/protocols/midi/midi_stream.hpp>

#include <libremidi/libremidi.hpp>

#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#else
#include "include_catch.hpp"
#endif

#if __has_include("AllocCounter.hpp")
#include "AllocCounter.hpp"
#define LAUNCHER_COUNTS_ALLOCATIONS 1
#endif

#include "PlayedInParts.hpp"

#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace
{
using namespace ossia;
constexpr int rate = 48000;
constexpr int64_t flicks = flicks_per_second<int64_t> / rate;
constexpr int bs = 64;
constexpr int bar = 1000;

ossia::time_value at(double samples)
{
  return ossia::time_value{int64_t(samples * flicks)};
}

struct hit
{
  int64_t sample{};
  double value{};
  bool operator==(const hit&) const = default;
  friend std::ostream& operator<<(std::ostream& o, const hit& h)
  {
    return o << h.sample << ':' << h.value;
  }
};
using hits = std::vector<hit>;

struct audio_sink final : nonowning_graph_node
{
  audio_inlet in;
  std::vector<double> samples;
  audio_sink()
  {
    m_inlets.push_back(&in);
    samples.reserve(1 << 20);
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

struct midi_sink final : nonowning_graph_node
{
  midi_inlet in;
  //! Positive for a note on, negative for its end
  hits events;
  int64_t buffer{};
  midi_sink() { m_inlets.push_back(&in); }
  std::string label() const noexcept override { return "midi_sink"; }
  void run(const token_request&, exec_state_facade e) noexcept override
  {
    for(auto& m : in->messages)
    {
      auto m1 = libremidi::midi1_from_ump(m);
      if(!m1.is_note_on_or_off())
        continue;
      const bool on = m1.get_message_type() == libremidi::message_type::NOTE_ON
                      && m1.bytes[2] > 0;
      events.push_back({buffer + m.timestamp, on ? m1.bytes[1] : -double(m1.bytes[1])});
    }
    buffer += e.bufferSize();
  }
};

//! Sends what it was given in the next buffer.
struct source final : nonowning_graph_node
{
  value_outlet values;
  std::vector<std::pair<int, ossia::value>> next_values;
  source() { m_outlets.push_back(&values); }
  std::string label() const noexcept override { return "source"; }
  void run(const token_request&, exec_state_facade) noexcept override
  {
    for(auto& [t, v] : next_values)
      values->write_value(v, t);
    next_values.clear();
  }
};

struct note_source final : nonowning_graph_node
{
  midi_outlet notes;
  std::vector<libremidi::ump> next;
  note_source() { m_outlets.push_back(&notes); }
  std::string label() const noexcept override { return "note_source"; }
  void run(const token_request&, exec_state_facade) noexcept override
  {
    for(auto& m : next)
      notes->messages.push_back(m);
    next.clear();
  }
  void on(int sample, int note, int velocity = 100, int channel = 1)
  {
    next.push_back(libremidi::from_midi1::note_on(channel, note, velocity));
    next.back().timestamp = sample;
  }
  void off(int sample, int note)
  {
    next.push_back(libremidi::from_midi1::note_off(1, note, 0));
    next.back().timestamp = sample;
  }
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
  std::shared_ptr<execution_state> st = std::make_shared<execution_state>();
  std::shared_ptr<time_sync> root_start = std::make_shared<time_sync>();
  std::shared_ptr<time_sync> root_end = std::make_shared<time_sync>();
  std::shared_ptr<time_interval> root;
  std::shared_ptr<scene_clock> clock = std::make_shared<scene_clock>(st);
  std::shared_ptr<ossia::launcher> launcher = std::make_shared<ossia::launcher>(st);
  std::shared_ptr<audio_sink> out = std::make_shared<audio_sink>();
  std::shared_ptr<midi_sink> midi_out = std::make_shared<midi_sink>();
  std::vector<launcher_lane> lanes;
  std::deque<std::pair<int32_t, launcher_clip>> clips;
  std::vector<std::pair<int32_t, int32_t>> kept;
  std::vector<int32_t> scenes{1, 2, 3};
  double default_rate{};
  double tolerance{};
  int32_t first_note{36};
  tc_graph g;

  fixture()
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
    root->set_time_signature_map(
        time_signature_map{{ossia::time_value{}, time_signature{4, 4}}});
    root->set_quarter_duration(double(at(bar / 4).impl));
    root->set_scene_clock(clock);
    std::vector<scene_clock::entry> entries;
    for(auto s : scenes)
      entries.push_back({s, {}});
    clock->swap_scenes(entries);

    auto c = clock;
    launcher->set_scenes(c);
    root->add_time_process(launcher);
    root->add_time_process(std::make_shared<node_process>(out));
    root->add_time_process(std::make_shared<node_process>(midi_out));
    g.add_node(launcher->node);
    g.add_node(launcher->inputs());
    g.add_node(out);
    g.add_node(midi_out);
    connect(launcher->node->root_outputs()[0], &out->in, launcher->node, out);
    lane(0);
    lane(1);
  }
  ~fixture()
  {
    root->stop();
    g.clear();
    root_start->cleanup();
    root_end->cleanup();
  }

  launcher_lane& lane(int32_t id)
  {
    return lanes.emplace_back(launcher_lane{
        .name = "lane " + std::to_string(id),
        .feedback = std::make_shared<lane_feedback>(),
        .id = id});
  }

  void connect(outlet* o, inlet* i, node_ptr on, node_ptr in)
  {
    g.connect(g.allocate_edge(immediate_glutton_connection{}, o, i, on, in));
  }

  //! Heard as impulses of the value of its id, each `period` samples from its
  //! beginning.
  launcher_clip& add(
      int32_t lane, int32_t scene, int32_t id, clip_settings s, int content = 400,
      int period = 100)
  {
    auto c = std::make_shared<clip>(at(content));
    g.add_node(c->node);
    connect(
        c->node->root_outputs()[0], launcher->node->root_inputs()[0], c->node,
        launcher->node);
    std::vector<float> samples(content);
    for(int i = 0; i < content; i += period)
      samples[i] = float(id);
    auto snd = std::make_shared<nodes::sound_ref>();
    auto data = std::make_shared<audio_data>();
    data->data.resize(1);
    data->data[0].assign(samples.begin(), samples.end());
    snd->set_sound(data, 1, rate);
    snd->m_resampler.reset(0, audio_stretch_mode::None, 1, rate, rate);
    g.add_node(snd);
    connect(&snd->audio_out, c->node->root_inputs()[0], snd, c->node);
    c->node->requested_tokens.reserve(16);
    snd->requested_tokens.reserve(16);
    c->content()->add_time_process(std::make_shared<sound_process>(snd));
    clips.emplace_back(
        lane, launcher_clip{
                  .player = c,
                  .settings = s,
                  .name = "clip " + std::to_string(id),
                  .id = id,
                  .scene = scene});
    return clips.back().second;
  }

  void add_notes(launcher_clip& c, std::vector<nodes::note_data> notes)
  {
    auto n = std::make_shared<nodes::midi>(int64_t(notes.size()));
    n->set_channel(1);
    nodes::midi::note_set set;
    for(auto& nd : notes)
      set.insert(nd);
    n->set_notes(std::move(set));
    g.add_node(n);
    connect(n->root_outputs()[0], &midi_out->in, n, midi_out);
    c.player->content()->add_time_process(std::make_shared<nodes::midi_node_process>(n));
  }

  //! Cabled to the launcher
  std::shared_ptr<note_source> notes()
  {
    auto n = std::make_shared<note_source>();
    g.add_node(n);
    root->add_time_process(std::make_shared<node_process>(n));
    connect(&n->notes, &launcher->inputs()->notes, n, launcher->inputs());
    return n;
  }
  void set_late_tolerance(double seconds)
  {
    auto entries = clock->scenes();
    for(auto& e : entries)
      e.late_tolerance = seconds;
    clock->swap_scenes(entries);
  }
  void order_scenes(std::vector<int32_t> ids, double r = 0.)
  {
    std::vector<scene_clock::entry> entries;
    for(auto s : ids)
      entries.push_back({.id = s, .state = {}, .trigger = {}, .rate = r});
    clock->swap_scenes(entries);
  }

  std::unique_ptr<launcher_content> content() const
  {
    auto res = std::make_unique<launcher_content>();
    res->default_rate = default_rate;
    res->late_tolerance = tolerance;
    res->first_note = first_note;
    for(auto& l : lanes)
      res->add(l);
    for(auto s : scenes)
      res->add_scene(s, "scene " + std::to_string(s));
    for(auto& [l, c] : clips)
      res->add(l, c);
    for(auto [l, s] : kept)
      res->keep(l, s);
    for(auto [clip, by] : replaced)
      res->replace(clip, by);
    for(auto& o : outgoing)
      res->add_replaced(0, o.first, o.second, place, back);
    res->finish();
    return res;
  }
  void publish()
  {
    auto c = content();
    launcher->swap_content(c);
    replaced.clear();
  }
  //! Once in the lane 0: `clip` goes, then `by` comes at its place.
  launcher_clip& replace(int32_t clip, int32_t by)
  {
    const auto it = ossia::find_if(clips, [&](auto& c) { return c.second.id == clip; });
    const auto scene = it->second.scene;
    REQUIRE(launcher->release(*it->second.player));
    clips.erase(it);
    replaced.emplace_back(clip, by);
    return add(0, scene, by, {.length = at(400), .end = clip_end_mode::loop});
  }
  std::vector<std::pair<int32_t, int32_t>> replaced;

  //! The same, but `clip` plays on until launcher::take_over().
  launcher_clip& put_over(int32_t clip, int32_t by, clip_settings settings, int content = 400)
  {
    const auto it = ossia::find_if(clips, [&](auto& c) { return c.second.id == clip; });
    const auto scene = it->second.scene;
    outgoing.emplace_back(it->second, by);
    clips.erase(it);
    return add(0, scene, by, settings, content);
  }
  std::vector<std::pair<launcher_clip, int32_t>> outgoing;
  //! What comes is what they replaced
  bool back{};
  std::optional<clip_place> place;
  //! Then what is put over comes back with the place that it has now
  void undone()
  {
    outgoing.clear();
    back = true;
  }
  [[nodiscard]] clip_place place_now()
  {
    const auto& s = status(0);
    return {s.since, s.launch};
  }
  void start()
  {
    publish();
    root->start();
  }

  void play_buffer(int size = bs)
  {
    st->bufferSize = size;
    st->begin_tick();
    root->tick(at(size), token(size));
    g.state(*st);
    st->commit();
    st->samples_since_start += size;
  }
  static token_request token(int size = bs)
  {
    token_request tok;
    tok.signature = {4, 4};
    tok.tempo = 120.;
    tok.speed = 1.;
    tok.start_sample = 0;
    tok.length_sample = size;
    return tok;
  }
  //! Up to the buffer which has this sample
  void play_to(int64_t sample)
  {
    while(int64_t(out->samples.size()) + bs <= sample)
      play_buffer();
  }
  void play(int64_t samples) { play_to(int64_t(out->samples.size()) + samples); }

  int32_t in_buffer() const { return int32_t(st->samples_since_start % bs); }
  bool ask(launcher_request::kind_t k, int32_t clip, int sample = -1, double r = -1.)
  {
    launcher_request req;
    req.kind = k;
    req.clip = clip;
    req.sample = sample;
    req.rate = r;
    return launcher->request(req);
  }
  void press(int32_t clip, int sample = -1) { ask(launcher_request::press, clip, sample); }
  void stop_lane(int32_t lane, int sample = -1)
  {
    launcher_request req;
    req.kind = launcher_request::stop_lane;
    req.lane = lane;
    req.sample = sample;
    launcher->request(req);
  }
  void scene(int32_t s, double r = 0., int sample = -1)
  {
    scene_request req;
    req.scene = s;
    req.rate = r;
    req.sample = sample;
    req.source = scene_source::launcher;
    clock->request(req);
  }

  lane_status status(int32_t lane)
  {
    lane_status s = m_status[lane];
    lanes[lane].feedback->consume(s);
    return m_status[lane] = s;
  }

  hits heard(int64_t from = 0) const
  {
    hits res;
    for(int64_t i = from; i < int64_t(out->samples.size()); i++)
      if(out->samples[i] != 0.)
        res.push_back({i, out->samples[i]});
    return res;
  }
  //! Where what is heard changes: once for each clip that starts or restarts
  //! from its beginning, for clips of one impulse.
  lane_status m_status[32];
};

clip_settings once(double length)
{
  return {.length = at(length)};
}
clip_settings looped(double length)
{
  return {.length = at(length), .end = clip_end_mode::loop};
}
auto make()
{
  return std::make_unique<fixture>();
}
}

TEST_CASE("launcher: a clip starts on the sample it is asked for", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& c = f.add(0, 1, 1, once(400));

  SECTION("at once, inside of a buffer")
  {
    f.start();
    f.play_to(640);
    f.press(1, 17);
    f.play_to(1280);
    CHECK(f.heard() == hits{{657, 1.}, {757, 1.}, {857, 1.}, {957, 1.}});
    CHECK(f.status(0).playing == -1);
  }
  SECTION("on the bar")
  {
    c.launch.rate = 1.;
    f.start();
    f.play_to(640);
    f.press(1, 17);
    f.play_buffer();
    CHECK(f.status(0).waits == lane_status::start);
    CHECK(f.status(0).waiting == 1);
    CHECK(f.status(0).playing == -1);
    CHECK(double(f.status(0).wait) / flicks == Catch::Approx(1000 - 704).margin(1));
    f.play_to(1024);
    CHECK(f.status(0).waits == lane_status::nothing);
    CHECK(f.status(0).playing == 1);
    CHECK(double(f.status(0).position) / flicks == Catch::Approx(24).margin(1));
    f.play_to(1536);
    CHECK(f.heard() == hits{{1000, 1.}, {1100, 1.}, {1200, 1.}, {1300, 1.}});
  }
  SECTION("before the first tick")
  {
    f.publish();
    f.press(1);
    f.root->start();
    f.play(256);
    CHECK(f.heard().front() == hit{0, 1.});
  }
}

TEST_CASE("launcher: a lane has a node of its own", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(100));
  auto& c = f.add(1, 1, 2, looped(100));

  // The clips of the second lane go through it.
  auto node = std::make_shared<nodes::forward_node>();
  auto main = std::static_pointer_cast<nodes::forward_node>(f.launcher->node);
  auto apart = std::make_shared<audio_sink>();
  f.root->add_time_process(std::make_shared<node_process>(apart));
  f.g.add_node(node);
  f.g.add_node(apart);
  auto from = c.player->node;
  nodes::disconnect_forward(f.g, *from->root_outputs()[0], *main);
  f.connect(from->root_outputs()[0], &node->audio_in, from, node);
  f.connect(&node->audio_out, &apart->in, node, apart);
  std::unique_ptr<nodes::forward_ports> none;
  nodes::set_forward_parent(f.g, node, main, 1, none);
  CHECK(nodes::set_forwards(f.g, node, audio_port::which, true, none));
  CHECK(nodes::set_forwards(f.g, node, audio_port::which, true, none));
  CHECK(node->audio_out.targets.size() == 2);
  f.lanes[1].node = node;

  f.start();
  f.press(1);
  f.press(2);
  f.play_to(128);
  CHECK(f.heard() == hits{{0, 3.}, {100, 3.}});
  CHECK(apart->samples[0] == 2.);
  CHECK(apart->samples[100] == 2.);

  // Kept there, it is only heard where it is cabled to.
  CHECK(nodes::set_forwards(f.g, node, audio_port::which, false, none));
  f.play_to(256);
  CHECK(f.heard(128) == hits{{200, 1.}});
  CHECK(apart->samples[200] == 2.);
}

TEST_CASE("launcher: one launch waits, the latest", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  for(int i = 1; i <= 3; i++)
    f.add(0, i, i, looped(400)).launch.rate = 1.;
  f.start();
  f.play_to(128);
  f.press(1);
  f.play_buffer();
  f.press(2);
  f.play_buffer();
  CHECK(f.status(0).waiting == 2);
  f.play_to(1984);
  CHECK(f.heard().front() == hit{1000, 2.});

  // Two in the same buffer
  f.press(1, 5);
  f.press(3, 12);
  f.play_to(2560);
  const auto h = f.heard(1999);
  REQUIRE(!h.empty());
  // Both were asked a hair before the bar.
  CHECK(h.front().sample == 2000);
  CHECK(h.front().value == 3.);
  for(auto& x : h)
    CHECK(x.value == 3.);
}

TEST_CASE("launcher: down, up, down in a buffer", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& c = f.add(0, 1, 1, looped(400));

  SECTION("gate")
  {
    c.launch.mode = launch_mode::gate;
    f.start();
    f.play_to(64);
    f.press(1, 5);
    f.ask(launcher_request::release, 1, 20);
    f.press(1, 40);
    f.play(128);
    CHECK(f.heard() == hits{{69, 1.}, {104, 1.}});
    f.ask(launcher_request::release, 1, 0);
    f.play(640);
    CHECK(f.heard(192).empty());
  }
  SECTION("toggle")
  {
    c.launch.mode = launch_mode::toggle;
    f.start();
    f.play_to(64);
    f.press(1, 5);
    f.press(1, 20);
    f.press(1, 40);
    f.play(128);
    CHECK(f.heard() == hits{{69, 1.}, {104, 1.}});
  }
  SECTION("retrigger")
  {
    c.launch.mode = launch_mode::retrigger;
    f.start();
    f.play_to(64);
    f.press(1, 5);
    f.press(1, 20);
    f.press(1, 40);
    f.play(128);
    CHECK(f.heard() == hits{{69, 1.}, {84, 1.}, {104, 1.}});
  }
  SECTION("trigger: what plays goes on")
  {
    f.start();
    f.play_to(64);
    f.press(1, 5);
    f.press(1, 20);
    f.press(1, 40);
    f.play(128);
    CHECK(f.heard() == hits{{69, 1.}, {169, 1.}});
  }
}

TEST_CASE("launcher: what is asked before the start is for the start", "[launcher]")
{
  // The scene 1 is at the start of the interval, whatever its clips wait for otherwise
  const double r = GENERATE(0., 1.);
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400)).launch.rate = r;
  f.add(0, 2, 2, looped(400)).launch.rate = r;
  f.add(1, 1, 3, looped(400)).launch.rate = r;
  std::vector<scene_marker> markers;
  markers.emplace_back(0_tv, 1);
  f.clock->swap_markers(markers);
  f.publish();

  // The two lanes together
  hits scene, other;
  for(int i = 0; i < 6; i++)
  {
    scene.push_back({i * 100, 1. + 3.});
    other.push_back({i * 100, 2. + 3.});
  }
  SECTION("nothing: the scene")
  {
    f.root->start();
    f.play(576);
    CHECK(f.heard() == scene);
  }
  SECTION("a clip: its lane plays it, and the others the scene")
  {
    f.press(2);
    f.root->start();
    f.play(576);
    CHECK(f.heard() == other);
    CHECK(f.status(0).playing == 2);
    CHECK(f.status(1).playing == 3);
  }
  SECTION("a clip, between two bars: its lane waits, without the scene")
  {
    f.press(2);
    f.root->start();
    f.root->offset(at(300));
    f.play(1600);
    // On the next bar, 700 samples later
    const int64_t begins = r > 0. ? 700 : 0;
    const auto heard = f.heard();
    const auto first = ossia::find_if(
        heard, [](const hit& h) { return h.value == 2. || h.value == 2. + 3.; });
    REQUIRE(first != heard.end());
    CHECK(first->sample == begins);
    // The other lane is alone until then
    CHECK(std::all_of(heard.begin(), first, [](const hit& h) { return h.value == 3.; }));
    CHECK(ossia::none_of(
        heard, [](const hit& h) { return h.value == 1. || h.value == 1. + 3.; }));
    CHECK(f.status(0).playing == 2);
  }
  SECTION("only for this start")
  {
    f.press(2);
    f.root->start();
    f.play(576);
    f.root->stop();
    f.g.state(*f.st);
    const auto from = int64_t(f.out->samples.size());
    f.root->start();
    f.play(576);
    CHECK(f.status(0).playing == 1);
    CHECK(f.heard(from).front() == hit{from, 1. + 3.});
  }
}

TEST_CASE("launcher: a toggle that waits to start again is stopped", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400)).launch.mode = launch_mode::toggle;
  f.start();
  f.play_to(64);
  f.ask(launcher_request::press, 1, 5, 0.);
  // On the next bar
  f.ask(launcher_request::start, 1, 20, 1.);
  f.play(64);
  CHECK(f.status(0).playing == 1);
  CHECK(f.status(0).waits == lane_status::start);
  f.ask(launcher_request::press, 1, 0, 0.);
  f.play(1500);
  CHECK(f.heard() == hits{{69, 1.}});
  CHECK(f.status(0).playing == -1);
  CHECK(f.status(0).waits == lane_status::nothing);
}

TEST_CASE("launcher: a released gate which waited does not start", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& c = f.add(0, 1, 1, looped(400));
  c.launch.mode = launch_mode::gate;
  c.launch.rate = 1.;
  f.start();
  f.play_to(128);
  f.press(1);
  f.play_buffer();
  f.ask(launcher_request::release, 1);
  f.play_to(2048);
  CHECK(f.heard().empty());
}

TEST_CASE("launcher: a scene starts its row on one sample", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.lane(2).ignores_scenes = true;
  f.lane(3);
  f.add(0, 1, 1, looped(400));
  f.add(1, 1, 2, looped(400));
  f.add(1, 2, 4, looped(400));
  f.add(2, 1, 8, looped(400));
  f.add(2, 2, 16, looped(400));
  f.add(3, 1, 32, looped(400));
  f.kept.push_back({3, 2});
  f.start();
  f.press(8);
  f.play_to(500);
  f.scene(1, 1.);
  f.play_to(1024);
  // The lane which ignores the scenes goes on.
  CHECK(f.heard(990).front() == hit{1000, 1. + 2. + 8. + 32.});
  CHECK(f.status(2).playing == 8);
  f.play_to(1500);

  f.scene(2, 1.);
  f.play_to(2048);
  // Lane 0 has nothing there: it stops. Lane 3 neither, but it plays on.
  CHECK(f.heard(1990).front() == hit{2000, 4. + 8. + 32.});
  CHECK(f.status(0).playing == -1);
  CHECK(f.status(1).playing == 4);
  CHECK(f.status(3).playing == 32);

  // Launched by hand, the clip leaves the scene; the scene brings it back.
  f.press(2);
  f.play(128);
  CHECK(f.status(1).playing == 2);
  CHECK(f.clock->current() == 2);
  f.scene(2);
  f.play(128);
  CHECK(f.status(1).playing == 4);
}

TEST_CASE("launcher: loops keep their period", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  SECTION("the whole content")
  {
    f.add(0, 1, 1, looped(300), 300, 300);
  }
  SECTION("a part of it")
  {
    // The impulses at 0, 400: only the second is in the window
    auto s = looped(300);
    s.content_start = at(400);
    f.add(0, 1, 1, s, 900, 400);
  }
  SECTION("longer than the content")
  {
    // Loops at 200, cut at 300
    f.add(0, 1, 1, looped(300), 200, 200);
    f.start();
    f.press(1, 7);
    f.play_to(1000);
    CHECK(f.heard()
          == hits{{7, 1.}, {207, 1.}, {307, 1.}, {507, 1.}, {607, 1.}, {807, 1.}, {907, 1.}});
    return;
  }
  f.start();
  f.press(1, 7);
  f.play_to(4000);
  const auto h = f.heard();
  REQUIRE(h.size() == 14);
  for(std::size_t i = 0; i < h.size(); i++)
    CHECK(h[i].sample == 7 + 300 * int64_t(i));
  CHECK(f.status(0).passes == 13);
}

TEST_CASE("launcher: what follows a clip", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  for(int i = 1; i <= 3; i++)
    f.add(0, i, i, looped(100), 100, 100);
  auto launch = [&](int i) -> launch_settings& { return f.clips[i - 1].second.launch; };
  auto played = [&] {
    std::vector<int> res;
    for(auto& h : f.heard())
      res.push_back(int(h.value));
    return res;
  };
  auto on_time = [&] {
    int64_t i = 0;
    for(auto& h : f.heard())
      if(h.sample != 3 + 100 * i++)
        return false;
    return true;
  };

  SECTION("next, after two loops, then the first again")
  {
    for(int i = 1; i <= 3; i++)
    {
      launch(i).follow = follow_kind::next;
      launch(i).follow_loops = 2;
    }
    f.start();
    f.press(1, 3);
    f.play_to(800);
    CHECK(played() == std::vector{1, 1, 2, 2, 3, 3, 1, 1});
    CHECK(on_time());
  }
  SECTION("previous")
  {
    for(int i = 1; i <= 3; i++)
      launch(i).follow = follow_kind::previous;
    f.start();
    f.press(1, 3);
    f.play_to(500);
    CHECK(played() == std::vector{1, 3, 2, 1, 3});
    CHECK(on_time());
  }
  SECTION("first, last, a given one")
  {
    launch(1).follow = follow_kind::last;
    launch(3).follow = follow_kind::clip;
    launch(3).follow_clip = 2;
    launch(2).follow = follow_kind::first;
    f.start();
    f.press(1, 3);
    f.play_to(500);
    CHECK(played() == std::vector{1, 3, 2, 1, 3});
    CHECK(on_time());
  }
  SECTION("stop")
  {
    launch(1).follow = follow_kind::stop;
    launch(1).follow_loops = 3;
    f.start();
    f.press(1, 3);
    f.play_to(1000);
    CHECK(played() == std::vector{1, 1, 1});
  }
  SECTION("another one, at random")
  {
    for(int i = 1; i <= 3; i++)
      launch(i).follow = follow_kind::random;
    f.start();
    f.press(1, 3);
    f.play_to(20000);
    const auto p = played();
    REQUIRE(p.size() == 200);
    for(std::size_t i = 1; i < p.size(); i++)
      CHECK(p[i] != p[i - 1]);
    CHECK(std::set<int>(p.begin(), p.end()).size() == 3);
    CHECK(on_time());
  }
  SECTION("with a chance")
  {
    launch(1).follow = follow_kind::clip;
    launch(1).follow_clip = 2;
    launch(1).follow_chance = 0.25;
    launch(2).follow = follow_kind::first;
    f.start();
    f.press(1, 3);
    f.play_to(100000);
    const auto p = played();
    // Each pass of 1 goes to 2 one time in four.
    const auto twos = std::count(p.begin(), p.end(), 2);
    const auto ones = std::count(p.begin(), p.end(), 1);
    CHECK(double(twos) / ones == Catch::Approx(0.25).margin(0.07));
    CHECK(on_time());
  }
  SECTION("what plays once ends, then the next")
  {
    for(int i = 1; i <= 3; i++)
      f.clips[i - 1].second.settings = once(100);
    launch(1).follow = follow_kind::next;
    f.start();
    f.press(1, 3);
    f.play_to(600);
    CHECK(played() == std::vector{1, 2});
    CHECK(on_time());
  }
}

TEST_CASE("launcher: a clip that follows itself", "[launcher]")
{
  const auto kind = GENERATE(
      follow_kind::next, follow_kind::previous, follow_kind::first, follow_kind::last,
      follow_kind::clip);
  const bool loops = GENERATE(true, false);
  const auto play = [&](bool legato) {
    auto f = make();
    auto& c = f->add(0, 1, 1, loops ? looped(100) : once(100), 100, 100);
    c.launch.follow = kind;
    c.launch.follow_clip = 1;
    c.launch.legato = legato;
    f->start();
    f->press(1, 3);
    f->play_to(640);
    return f->heard();
  };
  const auto heard = play(false);
  CHECK(heard.size() == 7);
  CHECK(play(true) == heard);
}

TEST_CASE("launcher: what waits is played after a clip that stops itself", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& a = f.add(0, 1, 1, looped(100), 100, 100);
  a.settings.end = GENERATE(clip_end_mode::loop, clip_end_mode::hold, clip_end_mode::stop);
  a.launch.follow = follow_kind::stop;
  f.add(0, 2, 2, looped(400)).launch.rate = 1.;
  f.start();
  f.press(1, 3);
  f.play_buffer();
  f.press(2);
  f.play_to(1050);
  CHECK(f.heard(300) == hits{{1000, 2.}});
}

TEST_CASE("launcher: when the current clip ends", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(300), 300, 300);
  f.add(0, 2, 2, looped(300), 300, 300).launch.at_clip_end = true;
  f.start();

  SECTION("nothing plays: at once")
  {
    f.press(2, 9);
    f.play(128);
    CHECK(f.heard() == hits{{9, 2.}});
  }
  SECTION("at the end of the loop")
  {
    f.press(1, 9);
    f.play_to(400);
    f.press(2);
    f.play_buffer();
    CHECK(double(f.status(0).wait) / flicks
          == Catch::Approx(609 - double(f.out->samples.size())).margin(1));
    f.play_to(960);
    CHECK(f.heard() == hits{{9, 1.}, {309, 1.}, {609, 2.}, {909, 2.}});
  }
}

TEST_CASE("launcher: a launch a little late starts in position", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  // A tenth of a quarter: 25 samples
  f.add(0, 1, 1, looped(400)).launch = {.rate = 1., .late_tolerance = 0.05};
  f.add(1, 1, 2, looped(400));
  f.set_late_tolerance(0.05);
  f.start();
  f.play_to(960);

  SECTION("within the tolerance")
  {
    f.press(1, 50); // sample 1010
    f.play_to(1280);
    CHECK(f.heard() == hits{{1100, 1.}, {1200, 1.}});
  }
  SECTION("past it")
  {
    f.play_buffer();
    f.press(1, 10); // sample 1034
    f.play_to(2048);
    CHECK(f.heard() == hits{{2000, 1.}});
  }
  SECTION("a scene")
  {
    f.scene(1, 1., 50);
    f.play_to(1280);
    CHECK(f.heard() == hits{{1100, 3.}, {1200, 3.}});
  }
}

TEST_CASE("launcher: clips much shorter than a buffer", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  const auto tokens = [&](const launcher_clip& c) {
    f.st->begin_tick();
    f.root->tick(at(bs), f.token());
    const auto n = c.player->content()->node->requested_tokens.size();
    f.g.state(*f.st);
    f.st->commit();
    f.st->samples_since_start += bs;
    return n;
  };
  SECTION("which follow each other")
  {
    auto& a = f.add(0, 1, 1, once(0));
    a.launch.follow = follow_kind::clip;
    a.launch.follow_clip = 2;
    auto& b = f.add(0, 2, 2, once(1));
    b.launch.follow = follow_kind::clip;
    b.launch.follow_clip = 1;
    f.start();
    f.press(1);
    for(int i = 0; i < 4; i++)
      CHECK(tokens(i % 2 ? a : b) <= graph_node::split_requests);
    // What is asked still acts
    f.stop_lane(0);
    f.play_buffer();
    CHECK(f.status(0).playing == -1);
  }
  SECTION("which loop")
  {
    auto s = looped(48);
    s.content_start = at(10);
    auto& a = f.add(0, 1, 1, s, 400);
    f.start();
    f.press(1);
    for(int i = 0; i < 20; i++)
      CHECK(tokens(a) <= graph_node::split_requests);
    CHECK(f.status(0).passes >= 20);
  }
  SECTION("which loop by themselves in a long buffer")
  {
    auto& a = f.add(0, 1, 1, looped(48), 48);
    f.start();
    f.press(1);
    auto tok = f.token();
    tok.length_sample = 8192;
    f.st->begin_tick();
    f.root->tick(at(8192), tok);
    CHECK(a.player->content()->node->requested_tokens.size() <= graph_node::split_requests);
    CHECK(f.status(0).playing == 1);
  }
}

TEST_CASE("launcher: legato", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400));
  f.add(0, 2, 2, looped(400)).launch.legato = true;
  f.start();
  f.press(1);
  f.play_to(640);
  f.press(2, 10); // 650: 250 in the clip
  f.play_to(1024);
  // Up to 704, the end of the buffer, it fades in so as not to click.
  CHECK(f.heard(704) == hits{{800, 2.}, {900, 2.}, {1000, 2.}});
}

TEST_CASE("launcher: stops", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.default_rate = 1.;
  auto& c = f.add(0, 1, 1, looped(400), 400, 1);
  c.launch.rate = 0.;

  SECTION("on the grid of the launcher")
  {
    f.start();
    f.press(1);
    f.play_to(300);
    f.stop_lane(0);
    f.play_buffer();
    CHECK(f.status(0).waits == lane_status::stop);
    CHECK(f.status(0).waiting == -1);
    f.play_to(1280);
    // Sounds end without a click
    CHECK(f.heard().back().sample == 999);
    CHECK(f.status(0).playing == -1);
  }
  SECTION("everything at once")
  {
    f.start();
    f.press(1);
    f.play_to(300);
    f.ask(launcher_request::stop_all, -1, 3, 0.);
    const auto now = int64_t(f.out->samples.size());
    f.play(256);
    CHECK(f.heard().back().sample == now + 2);
  }
  SECTION("with its fade")
  {
    c.settings.fade_out = at(100);
    f.start();
    f.press(1);
    f.play_to(256);
    const auto now = int64_t(f.out->samples.size());
    f.ask(launcher_request::stop, 1, 0);
    f.play(320);
    CHECK(f.out->samples[now - 1] == Catch::Approx(1.));
    CHECK(f.out->samples[now + 50] == Catch::Approx(0.5).margin(0.03));
    CHECK(f.out->samples[now + 99] == Catch::Approx(0.).margin(0.03));
    CHECK(f.heard().back().sample <= now + 100);
  }
}

TEST_CASE("launcher: the notes held are released where the clip ends", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& a = f.add(0, 1, 1, looped(400));
  f.add_notes(a, {{at(10), at(380), 60, 100}});
  auto& b = f.add(0, 2, 2, looped(400));
  f.add_notes(b, {{at(0), at(380), 64, 100}});
  a.launch.mode = launch_mode::retrigger;
  f.start();
  f.press(1, 0);
  f.play_to(192);

  SECTION("replaced")
  {
    f.press(2, 20);
    f.play_buffer();
    auto e = f.midi_out->events;
    std::sort(e.begin(), e.end(), [](auto& a, auto& b) {
      return std::pair{a.sample, a.value} < std::pair{b.sample, b.value};
    });
    REQUIRE(e.size() == 3);
    CHECK(e[0] == hit{10, 60.});
    CHECK(e[1].value == -60.);
    CHECK(e[1].sample <= 212);
    CHECK(e[2] == hit{212, 64.});
  }
  SECTION("stopped")
  {
    f.stop_lane(0, 20);
    f.play_buffer();
    REQUIRE(f.midi_out->events.size() == 2);
    CHECK(f.midi_out->events[1].value == -60.);
  }
  SECTION("the transport stops")
  {
    f.root->stop();
    f.midi_out->request(f.token());
    f.g.state(*f.st);
    REQUIRE(f.midi_out->events.size() == 2);
    CHECK(f.midi_out->events[1].value == -60.);
  }
}

TEST_CASE("launcher: notes in a window longer than the content", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  const auto mode
      = GENERATE(clip_end_mode::stop, clip_end_mode::hold, clip_end_mode::loop);
  auto& a = f.add(0, 1, 1, {.length = at(1000), .end = mode}, 300);
  f.add_notes(a, {{at(20), at(500), 60, 100}});
  f.start();
  f.press(1, 0);
  f.play_to(640);
  const auto& e = f.midi_out->events;
  const auto offs = std::ranges::count(e, -60., &hit::value);
  const auto ons = std::ranges::count(e, 60., &hit::value);
  REQUIRE(e.size() >= 2);
  CHECK(e[0] == hit{20, 60.});
  CHECK(e[1].value == -60.);
  CHECK(e[1].sample <= 320);
  if(mode == clip_end_mode::loop)
  {
    // At 20, 320 and 620
    CHECK(ons == 3);
    CHECK(offs == 2);
  }
  else
  {
    CHECK(ons == 1);
    CHECK(offs == 1);
  }
}

TEST_CASE("launcher: the states of a clip", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  net::generic_device dev{"dev"};
  auto& p = *net::create_node(dev, "/p").create_parameter(val_type::INT);
  std::vector<int> got;
  p.add_callback([&](const ossia::value& v) { got.push_back(v.get<int>()); });
  f.st->register_device(&dev);
  const auto add_state = [&](time_event& ev, int v) {
    ossia::state s;
    s.add(ossia::message{{p}, v});
    auto n = std::make_shared<nodes::state_writer>(s);
    f.g.add_node(n);
    ev.add_time_process(std::make_shared<node_process>(n));
  };
  auto& a = f.add(0, 1, 1, once(100), 100);
  add_state(*a.player->start_event(), 1);
  add_state(*a.player->end_event(), 2);
  auto& b = f.add(0, 2, 2, looped(100), 100);
  add_state(*b.player->start_event(), 3);
  add_state(*b.player->end_event(), 4);
  f.start();

  f.press(1);
  f.play(256);
  CHECK(got == std::vector{1, 2});
  got.clear();

  // Once for the launch, not for each loop
  f.press(2);
  f.play(512);
  CHECK(got == std::vector{3});
  f.stop_lane(0);
  f.play(128);
  CHECK(got == std::vector{3, 4});
  got.clear();

  // Bypassed, the lanes go on without a sound nor a state.
  f.launcher->bypass(true);
  f.play(1024);
  auto from = int64_t(f.out->samples.size());
  f.press(2);
  f.play(512);
  CHECK(f.status(0).playing == 2);
  f.publish();
  f.play(512);
  CHECK(f.heard(from).empty());
  CHECK(got.empty());
  f.launcher->bypass(false);
  f.play(1024);
  from = int64_t(f.out->samples.size());
  f.play(256);
  CHECK(!f.heard(from).empty());
  f.stop_lane(0);
  f.play(128);
  CHECK(got == std::vector{4});
  got.clear();

  // The end of the transport is not the end of the clip.
  f.press(2);
  f.play(128);
  f.root->stop();
  f.g.state(*f.st);
  CHECK(got == std::vector{3});
}

TEST_CASE("launcher: seeks and loops of what holds it", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400));
  f.start();
  f.press(1);
  f.play_to(128);

  SECTION("a loop does not touch the clips")
  {
    f.root->loop_to(ossia::time_value{});
    f.play_to(512);
    CHECK(f.heard()
          == hits{{0, 1.}, {100, 1.}, {200, 1.}, {300, 1.}, {400, 1.}, {500, 1.}});
  }
  SECTION("a seek stops what was launched by hand")
  {
    f.root->transport(at(5000));
    f.play_to(1024);
    CHECK(f.heard().size() == 2);
    CHECK(f.status(0).playing == -1);
  }
}

TEST_CASE("launcher: the clips of a held scene go on when a box loops", "[launcher][scenes][hold]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400), 400, 400);

  auto sc = std::make_shared<scenario>();
  auto end = std::make_shared<time_sync>();
  sc->add_time_sync(end);
  const auto event = [](time_sync& s) {
    return *s.emplace(
        s.get_time_events().begin(), [](auto&&...) {},
        expressions::make_expression_true());
  };
  auto first = event(*sc->get_start_time_sync());
  auto last = event(*end);
  auto box = time_interval::create({}, *first, *last, at(700), at(700), at(700));
  auto back = time_interval::create({}, *last, *first, 0_tv, 0_tv, 0_tv);
  back->graphal = true;
  sc->add_time_interval(box);
  sc->add_time_interval(back);
  f.root->remove_time_process(f.launcher.get());
  f.root->set_scene_clock({});
  box->set_scene_clock(f.clock);
  box->add_time_process(f.launcher);
  f.root->add_time_process(sc);

  const bool held = GENERATE(true, false);
  CAPTURE(held);
  f.start();
  f.play_to(128);
  if(held)
    f.clock->follow_markers(false);
  f.scene(1);
  f.play_to(2560);
  CHECK(box->runs() == 4);
  if(held)
    CHECK(f.heard() == hits{{128, 1.}, {528, 1.}, {928, 1.}, {1328, 1.}, {1728, 1.}, {2128, 1.}, {2528, 1.}});
  else
    CHECK(f.heard() == hits{{128, 1.}, {528, 1.}});
}

TEST_CASE("launcher: a clip with its own loop", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto s = looped(50);
  s.loop_start = at(100);
  s.loop_length = at(250);

  SECTION("what is before the loop plays once")
  {
    f.add(0, 1, 1, s, 400, 150);
    f.start();
    f.press(1);
    f.play_to(960);
    CHECK(
        f.heard()
        == hits{{0, 1.}, {150, 1.}, {300, 1.}, {400, 1.}, {550, 1.}, {650, 1.}, {800, 1.}, {900, 1.}});
    const auto told = f.status(0);
    CHECK(told.length == at(350).impl);
    CHECK(told.position == at(100 + (960 - 350) % 250).impl);
    CHECK(told.passes == 3);
  }
  SECTION("what follows counts it with the first loop")
  {
    auto& c = f.add(0, 1, 1, s, 400, 150);
    c.launch.follow = follow_kind::next;
    c.launch.follow_loops = 2;
    f.add(0, 2, 2, looped(400));
    f.start();
    f.press(1);
    f.play_to(768);
    CHECK(f.heard() == hits{{0, 1.}, {150, 1.}, {300, 1.}, {400, 1.}, {550, 1.}, {600, 2.}, {700, 2.}});
  }
  SECTION("with legato, one takes the place of the other")
  {
    f.add(0, 1, 1, looped(400), 400, 150);
    f.add(0, 2, 2, s, 400, 150).launch.legato = true;
    f.start();
    f.press(1);
    f.play_to(192);
    f.press(2, 4); // 196 in the pass; it fades in up to 256
    f.play_to(640);
    CHECK(f.heard(256) == hits{{300, 2.}, {400, 2.}, {550, 2.}});
    CHECK(f.status(0).position == at(100 + (640 - 350) % 250).impl);
  }
  SECTION("changed while it plays")
  {
    auto& c = f.add(0, 1, 1, s, 400, 150);
    f.start();
    f.press(1);
    f.play_to(256);
    c.settings.loop_length = at(200);
    f.publish();
    f.play_to(640);
    CHECK(f.heard(256) == hits{{350, 1.}, {550, 1.}});
    CHECK(f.status(0).length == at(300).impl);
  }
}

TEST_CASE("launcher: a clip which plays is replaced", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& first = f.add(0, 1, 1, looped(400));
  f.add_notes(first, {{at(10), at(380), 60, 100}});
  f.start();
  f.press(1);
  f.play_to(256); // 256 in the clip

  SECTION("it starts at once, without quantization")
  {
    f.replace(1, 3).launch.rate = 1.;
    f.publish();
    f.play_to(640);
    CHECK(f.heard(256) == hits{{256, 3.}, {356, 3.}, {456, 3.}, {556, 3.}});
    CHECK(f.status(0).playing == 3);
    REQUIRE(f.midi_out->events.size() == 2);
    CHECK(f.midi_out->events[0] == hit{10, 60.});
    CHECK(f.midi_out->events[1].value == -60.);
    CHECK(f.midi_out->events[1].sample <= 320);
  }
  SECTION("with legato, where the other one would be")
  {
    f.replace(1, 3).launch.legato = true;
    f.play_to(320); // Nothing plays meanwhile
    f.publish();
    f.play_to(960);
    CHECK(f.heard(256).front().value == 3.);
    CHECK(f.heard(384) == hits{{400, 3.}, {500, 3.}, {600, 3.}, {700, 3.}, {800, 3.}, {900, 3.}});
  }
  SECTION("several times before the next buffer")
  {
    f.replace(1, 3);
    f.publish();
    f.replace(3, 4);
    f.publish();
    f.play_to(448);
    CHECK(f.heard(256) == hits{{256, 4.}, {356, 4.}});
  }
  SECTION("not once it was stopped")
  {
    f.replace(1, 3);
    f.stop_lane(0);
    f.play_buffer();
    f.publish();
    f.play_to(640);
    CHECK(f.heard(256).empty());
  }
  SECTION("not once it was released")
  {
    f.replace(1, 3);
    f.ask(launcher_request::stop, 1);
    f.play_buffer();
    f.publish();
    f.play_to(640);
    CHECK(f.heard(256).empty());
  }
  SECTION("what waits goes on waiting")
  {
    f.add(0, 2, 2, looped(400)).launch.rate = 1.;
    f.publish();
    f.press(2);
    f.play_buffer(); // 320
    f.replace(1, 3);
    f.publish();
    f.play_to(1280);
    CHECK(f.heard(320).front() == hit{320, 3.});
    CHECK(f.heard(990).front() == hit{1000, 2.});
  }
  SECTION("one that does not play stays stopped")
  {
    f.add(0, 2, 2, looped(400));
    f.publish();
    f.replace(2, 3);
    f.publish();
    f.play_to(640);
    for(auto& h : f.heard())
      CHECK(h.value == 1.);
    CHECK(f.status(0).playing == 1);
  }
}

TEST_CASE("launcher: what replaces a clip goes on from where it is", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& first = f.add(0, 1, 1, looped(400));
  f.add_notes(first, {{at(10), at(380), 60, 100}});
  f.start();
  f.press(1);
  f.play_to(256);

  SECTION("the first one plays until then, and nothing is heard twice")
  {
    f.put_over(1, 3, looped(400)).launch.rate = 1.;
    f.publish();
    f.play_to(320);
    CHECK(f.heard(256) == hits{{300, 1.}});
    CHECK(f.status(0).playing == 1);
    REQUIRE(f.midi_out->events.size() == 1);

    f.launcher->take_over(1);
    f.play_to(1280);
    CHECK(f.status(0).playing == 3);
    hits expected;
    for(int i = 400; i < 1280; i += 100)
      expected.push_back({i, 3.});
    CHECK(f.heard(320) == expected);
    REQUIRE(f.midi_out->events.size() == 2);
    CHECK(f.midi_out->events[1].value == -60.);
    CHECK(f.midi_out->events[1].sample <= 384);
    CHECK_FALSE(f.launcher->uses(*f.outgoing[0].first.player));
    CHECK(f.launcher->release(*f.outgoing[0].first.player));
    f.outgoing.clear();
    f.publish();
    f.play(400);
    CHECK(f.status(0).playing == 3);
  }
  SECTION("a shorter loop")
  {
    // 256 is 56 in the third pass
    f.put_over(1, 3, looped(100), 100);
    f.publish();
    f.launcher->take_over(1);
    f.play_to(640);
    // The first one is faded in, as what starts in a sound is
    CHECK(f.heard(256).front().sample == 300);
    CHECK(f.heard(301) == hits{{400, 3.}, {500, 3.}, {600, 3.}});
  }
  SECTION("a loop in the content, and an offset")
  {
    clip_settings s = looped(400);
    s.content_start = at(50);
    f.put_over(1, 3, s);
    f.publish();
    f.launcher->take_over(1);
    f.play_to(384);
    // 256 of the window is 306 of the content
    CHECK(f.heard(256) == hits{{350, 3.}});
  }
  SECTION("a longer one goes on after the end of the first")
  {
    f.put_over(1, 3, looped(800), 800);
    f.publish();
    f.launcher->take_over(1);
    f.play_buffer();
    CHECK(f.status(0).position == at(320).impl);
    f.play_to(576);
    CHECK(f.status(0).position == at(576).impl);
    CHECK(f.status(0).passes == 0);
  }
  SECTION("dropped in the second turn, and undone")
  {
    // Where it is in the first one, then as if that had never left
    const auto [length, position] = GENERATE(
        std::pair{800, 240}, std::pair{200, 40}, std::pair{300, 240});
    CAPTURE(length);
    f.play_to(576); // 176 in the second pass
    const auto first_place = f.place_now();
    f.put_over(1, 3, looped(length), length);
    f.publish();
    f.launcher->take_over(1);
    f.play_buffer();
    CHECK(f.status(0).position == at(position).impl);
    f.play_to(1024);
    CHECK(f.status(0).position == at((position + 384) % length).impl);
    const auto other_place = f.place_now();

    f.undone();
    f.place = first_place;
    f.put_over(3, 4, looped(400));
    f.publish();
    f.launcher->take_over(3);
    f.play_buffer();
    CHECK(f.status(0).position == at(1088 % 400).impl);
    CHECK(f.place_now().since == first_place.since);

    // Redone
    f.undone();
    f.place = other_place;
    f.put_over(4, 5, looped(length), length);
    f.publish();
    f.launcher->take_over(4);
    f.play_buffer();
    CHECK(f.status(0).position == at((position + 512) % length).impl);
  }
  SECTION("a place from another launch is not one")
  {
    f.place = clip_place{at(-100).impl, at(-100).impl};
    f.put_over(1, 3, looped(400));
    f.publish();
    f.launcher->take_over(1);
    f.play_buffer();
    CHECK(f.status(0).position == at(320).impl);
  }
  SECTION("what was replaced by a shorter loop comes back at its own place")
  {
    f.place = f.place_now();
    f.put_over(1, 3, looped(100), 100);
    f.publish();
    f.launcher->take_over(1);
    f.play_to(576);
    f.undone();
    f.put_over(3, 4, looped(400));
    f.publish();
    f.launcher->take_over(3);
    f.play_buffer();
    CHECK(f.status(0).playing == 4);
    CHECK(f.status(0).position == at(240).impl);
  }
  SECTION("one that does not loop comes back at its own place")
  {
    f.place = f.place_now();
    f.put_over(1, 3, looped(100), 100);
    f.publish();
    f.launcher->take_over(1);
    f.play_to(576);
    f.undone();
    f.put_over(3, 4, once(1000), 1000);
    f.publish();
    f.launcher->take_over(3);
    f.play_buffer();
    CHECK(f.status(0).position == at(640).impl);
  }
  SECTION("what was replaced by one that is over")
  {
    f.place = f.place_now();
    f.put_over(1, 3, once(100), 100);
    f.publish();
    f.launcher->take_over(1);
    f.play_to(576);
    f.outgoing.clear();
    REQUIRE(f.status(0).playing == -1);
    REQUIRE(f.status(0).over == 3);

    SECTION("comes back at its place")
    {
      f.back = true;
      f.put_over(3, 4, looped(400));
      f.publish();
      f.launcher->take_over(3);
      CHECK(f.launcher->uses(*f.outgoing[0].first.player));
      f.play_buffer();
      CHECK(f.status(0).playing == 4);
      CHECK(f.status(0).over == -1);
      CHECK(f.status(0).position == at(240).impl);
      CHECK_FALSE(f.launcher->uses(*f.outgoing[0].first.player));
    }
    SECTION("not if it would be over too")
    {
      f.back = true;
      f.put_over(3, 4, once(400));
      f.publish();
      f.launcher->take_over(3);
      f.play_buffer();
      CHECK(f.status(0).playing == -1);
      CHECK_FALSE(f.launcher->uses(*f.outgoing[0].first.player));
    }
    SECTION("not once the lane was stopped")
    {
      f.stop_lane(0);
      f.play_buffer();
      CHECK(f.status(0).over == -1);
      f.back = true;
      f.put_over(3, 4, looped(400));
      f.publish();
      f.launcher->take_over(3);
      f.play_buffer();
      CHECK(f.status(0).playing == -1);
    }
    SECTION("another one does not start")
    {
      f.put_over(3, 4, looped(400));
      f.publish();
      f.launcher->take_over(3);
      f.play_buffer();
      CHECK(f.status(0).playing == -1);
    }
  }
  SECTION("one that was launched and is over leaves nothing behind")
  {
    f.stop_lane(0);
    f.play_buffer();
    f.add(0, 2, 2, once(100), 100);
    f.publish();
    f.press(2);
    f.play_to(576);
    CHECK(f.status(0).playing == -1);
    CHECK(f.status(0).over == -1);
  }
  SECTION("a shorter one that does not loop is over, and is followed")
  {
    auto& c = f.put_over(1, 3, once(100), 100);
    c.launch.follow = follow_kind::clip;
    c.launch.follow_clip = 2;
    f.add(0, 2, 2, looped(400));
    f.publish();
    f.launcher->take_over(1);
    f.play_to(448);
    // In the middle of the buffer, where the first one stops
    CHECK(f.heard(256) == hits{{288, 2.}, {388, 2.}});
    CHECK(f.status(0).playing == 2);
  }
  SECTION("a shorter one that does not loop, without anything after it")
  {
    f.put_over(1, 3, once(100), 100);
    f.publish();
    f.launcher->take_over(1);
    f.play_to(448);
    CHECK(f.heard(256).empty());
    CHECK(f.status(0).playing == -1);
  }
  SECTION("what waits goes on waiting")
  {
    f.add(0, 2, 2, looped(400)).launch.rate = 1.;
    f.publish();
    f.press(2);
    f.play_buffer(); // 320
    f.put_over(1, 3, looped(400));
    f.publish();
    f.launcher->take_over(1);
    f.play_to(1280);
    CHECK(f.heard(320).front() == hit{400, 3.});
    CHECK(f.heard(990).front() == hit{1000, 2.});
  }
  SECTION("a stop that waits")
  {
    launcher_request stop;
    stop.kind = launcher_request::stop_lane;
    stop.lane = 0;
    stop.rate = 1.;
    f.launcher->request(stop);
    f.play_buffer();
    f.put_over(1, 3, looped(400));
    f.publish();
    f.launcher->take_over(1);
    f.play_to(1280);
    CHECK(f.heard(320).back() == hit{900, 3.});
    CHECK(f.status(0).playing == -1);
  }
  SECTION("its own launch that waits")
  {
    f.stop_lane(0);
    f.play_buffer();
    REQUIRE(f.status(0).playing == -1);
    f.ask(launcher_request::press, 1, -1, 1.);
    f.play_buffer();
    REQUIRE(f.status(0).waiting == 1);
    f.put_over(1, 3, looped(400));
    f.publish();
    f.launcher->take_over(1);
    f.play_to(1152);
    CHECK(f.heard(320) == hits{{1000, 3.}, {1100, 3.}});
  }
  SECTION("the passes are counted on")
  {
    f.play_to(960); // The third pass
    REQUIRE(f.status(0).passes == 2);
    auto& c = f.put_over(1, 3, looped(400));
    c.launch.follow = follow_kind::stop;
    c.launch.follow_loops = 4;
    f.publish();
    f.launcher->take_over(1);
    f.play_buffer();
    CHECK(f.status(0).passes == 2);
    f.play_to(1920);
    CHECK(f.heard(960).back() == hit{1500, 3.});
    CHECK(f.status(0).playing == -1);
  }
  SECTION("what is asked of the new one is done at once")
  {
    f.put_over(1, 3, looped(400));
    f.publish();
    f.ask(launcher_request::stop, 3, 10);
    f.play_to(640);
    CHECK(f.heard(256).empty());
    CHECK(f.status(0).playing == -1);
  }
  SECTION("it is replaced again before")
  {
    f.put_over(1, 3, looped(400));
    f.publish();
    f.play_buffer();
    f.clips.pop_back();
    f.outgoing[0].second = 4;
    f.add(0, 1, 4, looped(400));
    f.publish();
    f.launcher->take_over(1);
    f.play_to(576);
    CHECK(f.heard(320) == hits{{400, 4.}, {500, 4.}});
  }
  SECTION("one that does not play stays stopped")
  {
    f.stop_lane(0);
    f.play_buffer();
    f.put_over(1, 3, looped(400));
    f.publish();
    f.launcher->take_over(1);
    f.play_to(640);
    CHECK(f.heard(256).empty());
    CHECK_FALSE(f.launcher->uses(*f.outgoing[0].first.player));
  }
}

TEST_CASE("launcher: edits while it plays", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400));
  f.add(0, 2, 2, looped(400)).launch.rate = 1.;
  f.start();
  f.press(1);
  f.play_to(128);
  f.press(2);
  f.play_buffer();

  SECTION("what plays and what waits stay")
  {
    f.add(1, 1, 3, looped(400));
    f.lanes[0].gain = 0.5;
    f.publish();
    f.play_to(1280);
    CHECK(f.heard(192).front() == hit{200, 0.5});
    CHECK(f.heard(990).front() == hit{1000, 1.});
  }
  SECTION("the clip which plays is removed")
  {
    auto player = f.clips[0].second.player;
    auto released = f.launcher->release(*player);
    CHECK(released == player);
    f.clips.erase(f.clips.begin());
    f.publish();
    f.play_to(960);
    CHECK(f.heard(192).empty());
    f.play_to(1280);
    CHECK(f.heard(990).front() == hit{1000, 2.});
  }
}

TEST_CASE("launcher: the clip whose end is waited for is removed", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400));
  f.add(0, 2, 2, looped(400)).launch.at_clip_end = true;
  f.start();
  f.press(1);
  f.play_to(128);
  f.press(2);
  f.play_buffer();
  CHECK(f.status(0).waiting == 2);

  const bool released = GENERATE(true, false);
  const auto player = f.clips[0].second.player;
  if(released)
    CHECK(f.launcher->release(*player) == player);
  f.clips.erase(f.clips.begin());
  f.publish();
  f.play_to(384);
  CHECK(f.heard(192) == hits{{192, 2.}, {292, 2.}});
}

TEST_CASE("launcher: what an address brings counts once in a buffer", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400)).launch.mode = launch_mode::toggle;
  net::generic_device dev{"dev"};
  auto& p = *net::create_node(dev, "/launch").create_parameter(val_type::LIST);
  f.launcher->inputs()->launch.address = &p;
  f.st->register_device(&dev);
  f.st->register_port(f.launcher->inputs()->launch);
  f.start();
  f.play_buffer();
  const auto play_twice = [&] {
    f.st->begin_tick();
    for(int i = 0; i < 2; i++)
    {
      auto tok = f.token();
      tok.start_sample = i * bs / 2;
      tok.length_sample = bs / 2;
      f.root->tick(at(bs / 2), tok);
    }
    f.g.state(*f.st);
    f.st->commit();
    f.st->samples_since_start += bs;
  };
  p.push_value(std::vector<ossia::value>{0, 0});
  play_twice();
  CHECK(f.status(0).playing == 1);
  p.push_value(std::vector<ossia::value>{0, 0});
  play_twice();
  CHECK(f.status(0).playing == -1);
}

TEST_CASE("launcher: from cables and addresses", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400));
  using list = std::vector<ossia::value>;

  SECTION("a cable: at the same place of the next buffer")
  {
    auto src = std::make_shared<source>();
    f.g.add_node(src);
    f.root->add_time_process(std::make_shared<node_process>(src));
    f.connect(&src->values, &f.launcher->inputs()->launch, src, f.launcher->inputs());
    f.start();
    f.play_to(128);
    src->next_values.emplace_back(12, list{std::string("lane 0"), 0});
    f.play(128);
    CHECK(f.heard() == hits{{204, 1.}});
  }
  SECTION("an address: in the buffer it came before")
  {
    net::generic_device dev{"dev"};
    auto& p = *net::create_node(dev, "/launch").create_parameter(val_type::LIST);
    f.launcher->inputs()->launch.address = &p;
    f.st->register_device(&dev);
    f.st->register_port(f.launcher->inputs()->launch);
    f.start();
    f.play_to(128);
    p.push_value(list{0, 0});
    f.play(64);
    CHECK(f.heard() == hits{{128, 1.}});
    p.push_value(list{0, -1});
    f.play_to(1024);
    CHECK(f.heard().size() == 1);
  }
}

TEST_CASE("launcher: a note launches the scene of its row", "[launcher][notes]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.scenes = {1, 2, 3};
  for(int s = 1; s <= 3; s++)
    f.add(0, s, s, once(400), 400, 400);
  auto n = f.notes();

  SECTION("at its place of the next buffer")
  {
    f.start();
    f.play_to(640);
    n->on(17, 36);
    f.play(256);
    n->on(63, 38, 1, 16);
    f.play(128);
    CHECK(f.heard() == hits{{640 + bs + 17, 1.}, {896 + bs + 63, 3.}});
  }
  SECTION("not those of no scene, nor the ends of notes")
  {
    f.start();
    f.play_to(640);
    n->on(1, 35);
    n->on(2, 39);
    n->on(3, 0);
    n->on(4, 127);
    n->on(5, 36, 0);
    n->off(6, 37);
    f.play(256);
    CHECK(f.heard().empty());
    CHECK(f.clock->refused() == 0);
  }
  SECTION("by date, whatever the cable")
  {
    auto other = f.notes();
    f.start();
    f.play_to(640);
    n->on(50, 37);
    n->on(20, 38);
    other->on(10, 36);
    f.play(256);
    CHECK(f.heard() == hits{{714, 1.}, {724, 3.}, {754, 2.}});
  }
  SECTION("the last of the latest ones, when there are too many")
  {
    f.start();
    f.play_to(640);
    n->on(60, 38);
    for(int i = 0; i < 40; i++)
      n->on(i, 36 + i % 2);
    f.play(256);
    CHECK(f.heard().back() == hit{640 + bs + 60, 3.});
    CHECK(f.clock->current() == 3);
  }
  SECTION("from the note which is set, in the order of the scenes")
  {
    f.first_note = 60;
    f.start();
    f.play_to(640);
    n->on(0, 36);
    n->on(1, 60);
    f.play(256);
    CHECK(f.heard() == hits{{705, 1.}});
    f.order_scenes({3, 1, 2});
    n->on(1, 60);
    f.play(256);
    CHECK(f.heard(800) == hits{{896 + bs + 1, 3.}});
  }
  SECTION("not without scenes")
  {
    std::shared_ptr<scene_clock> none;
    f.launcher->set_scenes(none);
    f.start();
    f.play_to(640);
    n->on(0, 36);
    f.play(256);
    CHECK(f.heard().empty());
  }
  SECTION("not after the interval has stopped")
  {
    f.start();
    f.play_to(640);
    f.root->stop();
    scene_request r{.scene = 2, .sample = 3, .from_node = true};
    f.clock->request(r);
    f.st->samples_since_start += 10 * bs;
    f.root->start();
    f.play(256);
    CHECK(f.heard().empty());
  }
}

TEST_CASE("launcher: a note waits for the grid as a click made then", "[launcher][notes]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, once(400), 400, 100);
  f.order_scenes({1, 2, 3}, 1.);
  auto n = f.notes();
  f.start();
  // Bar 1 is on the sample 40 of the buffer which begins at 960
  const auto play = [&](int sample, int64_t to) {
    f.play_to(960);
    n->on(sample, 36);
    f.play_to(to);
    return f.heard();
  };

  SECTION("before it")
  {
    n->on(17, 36);
    f.play_to(1152);
    CHECK(f.heard() == hits{{1000, 1.}, {1100, 1.}});
  }
  SECTION("on it: late by a buffer, and whole")
  CHECK(play(40, 1472) == hits{{1064, 1.}, {1164, 1.}, {1264, 1.}, {1364, 1.}});
  SECTION("less than a buffer before it")
  CHECK(play(20, 1152) == hits{{1044, 1.}, {1144, 1.}});
  SECTION("after it")
  CHECK(play(50, 2112) == hits{{2000, 1.}, {2100, 1.}});
  SECTION("after it, within the tolerance")
  {
    f.set_late_tolerance(12. / 500.);
    // Ten samples late: its content is ten samples further
    CHECK(play(50, 1216) == hits{{1164, 1.}});
  }
}

TEST_CASE("launcher: a scene which sends its own note", "[launcher][notes]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& c = f.add(0, 1, 1, once(400), 400, 400);
  auto n = std::make_shared<nodes::midi>(1);
  n->set_channel(1);
  nodes::midi::note_set set;
  nodes::note_data nd;
  nd.start = at(8);
  nd.duration = at(32);
  nd.pitch = 36;
  nd.velocity = 100;
  set.insert(nd);
  n->set_notes(std::move(set));
  f.g.add_node(n);
  f.connect(
      n->root_outputs()[0], &f.launcher->inputs()->notes, n, f.launcher->inputs());
  c.player->content()->add_time_process(std::make_shared<nodes::midi_node_process>(n));
  f.start();
  f.scene(1);
  for(int i = 0; i < 20; i++)
  {
    f.play_buffer();
    // Never twice in a buffer
    CHECK(f.clock->changes().size() <= 1);
  }
  // It restarts a buffer after each note
  const auto h = f.heard();
  REQUIRE(h.size() > 3);
  for(std::size_t i = 1; i < h.size(); i++)
    CHECK(h[i].sample - h[i - 1].sample == bs + 8);
}

namespace
{
//! What a surface sends
struct surface
{
  net::generic_device dev{"dev"};
  net::parameter_base& pad = *net::create_node(dev, "/pad").create_parameter(val_type::INT);
  net::parameter_base& other
      = *net::create_node(dev, "/other").create_parameter(val_type::INT);

  static expression_ptr above(net::parameter_base& p, int v = 0)
  {
    return expressions::make_expression_atom(
        destination{p}, expressions::comparator::GREATER, ossia::value{v});
  }
  static expression_ptr pulse(net::parameter_base& p)
  {
    return expressions::make_expression_pulse(destination{p});
  }
  static expression_ptr
  both(expression_ptr a, expressions::binary_operator op, expression_ptr b)
  {
    return expressions::make_expression_composition(std::move(a), op, std::move(b));
  }
  static std::shared_ptr<launch_trigger> on(expression_ptr e, expression_ptr off = {})
  {
    auto t = std::make_shared<launch_trigger>();
    t->listen(std::move(e), std::move(off));
    return t;
  }
};
}

TEST_CASE("launcher: an expression launches a clip when it becomes true", "[launcher][trigger]")
{
  surface s;
  auto ptr = make();
  auto& f = *ptr;
  auto& c = f.add(0, 1, 1, looped(400));
  c.launch.mode = launch_mode::retrigger;

  SECTION("a level")
  {
    c.trigger = s.on(s.above(s.pad, 10));
    s.pad.push_value(5);
    f.start();
    f.play_to(128);
    CHECK(f.heard().empty());
    s.pad.push_value(100);
    f.play_to(192);
    s.pad.push_value(101);
    s.pad.push_value(102);
    f.play_to(256);
    CHECK(f.heard() == hits{{128, 1.}, {228, 1.}});
    s.pad.push_value(0);
    f.play_to(320);
    s.pad.push_value(100);
    f.play_to(384);
    CHECK(f.heard(256) == hits{{320, 1.}});
  }
  SECTION("each pulse")
  {
    c.trigger = s.on(s.pulse(s.pad));
    f.start();
    for(int i = 0; i < 3; i++)
    {
      s.pad.push_value(0);
      f.play(64);
    }
    CHECK(f.heard() == hits{{0, 1.}, {64, 1.}, {128, 1.}});
  }
  SECTION("a pulse waits for the rest of the expression, as in a sync")
  {
    c.trigger = s.on(
        s.both(s.pulse(s.pad), expressions::binary_operator::AND, s.above(s.other)));
    f.start();
    s.pad.push_value(1);
    f.play_to(64);
    CHECK(f.status(0).playing == -1);
    s.other.push_value(1);
    f.play_to(128);
    CHECK(f.heard() == hits{{64, 1.}});
    s.other.push_value(1);
    f.play_to(256);
    CHECK(f.heard() == hits{{64, 1.}, {164, 1.}});
    s.pad.push_value(1);
    f.play_to(320);
    CHECK(f.heard(256) == hits{{256, 1.}});
  }
  SECTION("two in a buffer are one launch")
  {
    c.trigger = s.on(s.above(s.pad));
    f.start();
    for(int v : {1, 0, 1, 0, 1})
      s.pad.push_value(v);
    f.play_to(256);
    CHECK(f.heard() == hits{{0, 1.}, {100, 1.}, {200, 1.}});
  }
  SECTION("what is true without a message does not")
  {
    s.pad.push_value(100);
    c.trigger = s.on(GENERATE(false, true) ? s.above(s.pad)
                                           : expressions::make_expression_true());
    f.start();
    f.play_to(256);
    CHECK(f.heard().empty());
  }
  SECTION("what came before the start is ignored, what comes in a pause waits")
  {
    c.trigger = s.on(s.above(s.pad));
    f.publish();
    s.pad.push_value(100);
    f.root->start();
    f.play_to(128);
    CHECK(f.heard().empty());

    s.pad.push_value(0);
    s.pad.push_value(100);
    auto tok = f.token();
    f.st->begin_tick();
    f.root->tick(ossia::time_value{}, tok);
    f.g.state(*f.st);
    f.st->commit();
    const auto paused = int64_t(f.out->samples.size());
    f.play(64);
    CHECK(f.heard() == hits{{paused, 1.}});
  }
}

TEST_CASE("launcher: an expression launches as a hand does", "[launcher][trigger]")
{
  surface s;
  auto ptr = make();
  auto& f = *ptr;
  auto& c = f.add(0, 1, 1, looped(400));
  c.trigger = s.on(s.above(s.pad));
  const auto tap = [&] {
    s.pad.push_value(100);
    s.pad.push_value(0);
  };

  SECTION("on the bar, and a toggle stops on the next one")
  {
    c.launch.rate = 1.;
    c.launch.mode = launch_mode::toggle;
    f.start();
    f.play_to(640);
    tap();
    f.play_to(704);
    CHECK(f.status(0).waits == lane_status::start);
    f.play_to(1280);
    CHECK(f.heard() == hits{{1000, 1.}, {1100, 1.}, {1200, 1.}});
    tap();
    f.play_to(2560);
    CHECK(f.heard().back() == hit{1900, 1.});
    CHECK(f.status(0).playing == -1);
  }
  SECTION("late, as if it had been on time")
  {
    c.launch.rate = 1.;
    c.launch.late_tolerance = 0.1;
    f.start();
    f.play_to(1024);
    s.pad.push_value(100);
    f.play_to(1280);
    CHECK(f.heard() == hits{{1100, 1.}, {1200, 1.}});
  }
  SECTION("a gate plays until the expression is false")
  {
    c.launch.mode = launch_mode::gate;
    f.start();
    f.play_to(128);
    s.pad.push_value(100);
    f.play_to(320);
    s.pad.push_value(0);
    f.play_to(640);
    CHECK(f.heard() == hits{{128, 1.}, {228, 1.}});
    CHECK(f.status(0).playing == -1);

    // Shorter than a buffer: it is heard for one
    const auto now = int64_t(f.out->samples.size());
    tap();
    f.play(64);
    CHECK(f.status(0).playing == 1);
    f.play(256);
    CHECK(f.heard(now) == hits{{now, 1.}});
  }
  SECTION("a gate held while another clip takes its place")
  {
    c.launch.mode = launch_mode::gate;
    const bool other = GENERATE(false, true);
    auto& by = f.add(1, 1, 3, looped(400));
    by.launch.mode = launch_mode::gate;
    if(other)
      by.trigger = s.on(s.above(s.other));
    f.start();
    f.play_to(128);
    s.pad.push_value(100);
    f.play_to(256);
    REQUIRE(f.status(0).playing == 1);

    // Each in the lane of the other
    for(auto& [lane, clip] : f.clips)
      lane = 1 - lane;
    f.replaced.emplace_back(1, 3);
    s.other.push_value(other);
    f.publish();
    f.play_to(320);
    s.pad.push_value(0);
    f.play_to(384);
    CHECK(f.status(0).playing == (other ? 3 : -1));
    CHECK(f.status(1).playing == -1);
    s.other.push_value(0);
    f.play_to(512);
    CHECK(f.status(0).playing == -1);
  }
  SECTION("a gate has no end with a pulse")
  {
    c.launch.mode = launch_mode::gate;
    c.trigger = s.on(s.pulse(s.pad));
    f.start();
    tap();
    f.play_to(256);
    CHECK(f.status(0).playing == 1);
  }
  SECTION("a gate with two pulses, as the note on and the note off of a key")
  {
    c.launch.mode = launch_mode::gate;
    c.trigger = s.on(s.pulse(s.pad), s.pulse(s.other));
    f.start();
    const auto on = [&] { s.pad.push_value(100); };
    const auto off = [&] { s.other.push_value(64); };
    off();
    f.play_to(64);
    CHECK(f.heard().empty());
    on();
    f.play_to(320);
    CHECK(f.status(0).playing == 1);
    off();
    f.play_to(384);
    CHECK(f.status(0).playing == -1);

    // Both in a buffer: heard for one
    on();
    off();
    f.play_to(448);
    CHECK(f.status(0).playing == 1);
    f.play_to(576);
    CHECK(f.status(0).playing == -1);

    // The other way: held
    on();
    f.play_to(640);
    off();
    on();
    f.play_to(1024);
    CHECK(f.status(0).playing == 1);

    // The addresses are looked for again under the finger
    c.trigger->listen_again(s.pulse(s.pad), s.pulse(s.other));
    f.play_to(1088);
    CHECK(f.status(0).playing == 1);
    off();
    f.play_to(1152);
    CHECK(f.status(0).playing == -1);
  }
  SECTION("with a second expression the first one becoming false does nothing")
  {
    c.launch.mode = launch_mode::gate;
    c.trigger = s.on(s.above(s.pad), s.above(s.other));
    f.start();
    tap();
    f.play_to(320);
    CHECK(f.status(0).playing == 1);
    s.other.push_value(1);
    f.play_to(384);
    CHECK(f.status(0).playing == -1);
  }
  SECTION("then what follows it")
  {
    c.settings = once(200);
    c.launch.follow = follow_kind::next;
    f.add(0, 2, 2, once(200));
    f.start();
    f.play_to(64);
    s.pad.push_value(1);
    f.play_to(640);
    CHECK(f.heard() == hits{{64, 1.}, {164, 1.}, {264, 2.}, {364, 2.}});
  }
  SECTION("one in each lane, whatever listens to the same address")
  {
    auto log = std::make_shared<performance_log>(64);
    auto taken = log;
    f.add(0, 2, 2, looped(400)).trigger = s.on(s.above(s.pad));
    f.add(1, 3, 4, looped(400)).trigger = s.on(s.above(s.pad));
    f.start();
    f.launcher->set_log(taken);
    s.pad.push_value(1);
    f.play_to(64);
    CHECK(f.status(0).playing == 2);
    CHECK(f.status(1).playing == 4);
    int starts = 0;
    for(performance_event e; log->events.try_dequeue(e);)
      starts += e.kind == performance_event::start;
    CHECK(starts == 2);
  }
  SECTION("a hundred at once")
  {
    for(int i = 2; i < 102; i++)
    {
      f.lane(i);
      f.add(i, 1, i, looped(400)).trigger = s.on(s.above(s.pad));
    }
    f.start();
    s.pad.push_value(1);
    f.play_buffer();
    CHECK(f.launcher->refused() == 0);
    int playing = 0;
    for(auto& l : f.lanes)
    {
      lane_status st;
      l.feedback->consume(st);
      playing += st.playing >= 0;
    }
    CHECK(playing == 101);
  }
}

TEST_CASE("launcher: the expression of a clip is edited while it plays", "[launcher][trigger]")
{
  surface s;
  auto ptr = make();
  auto& f = *ptr;
  auto& c = f.add(0, 1, 1, looped(400));
  c.launch.mode = launch_mode::gate;
  c.trigger = s.on(s.above(s.pad));
  f.start();
  s.pad.push_value(100);
  f.play_to(64);
  REQUIRE(f.status(0).playing == 1);

  SECTION("the content is replaced: it is still held")
  {
    f.publish();
    f.play_to(320);
    CHECK(f.status(0).playing == 1);
    s.pad.push_value(0);
    f.play_to(384);
    CHECK(f.status(0).playing == -1);
  }
  SECTION("removed: it is released")
  {
    c.trigger.reset();
    f.publish();
    f.play_to(128);
    CHECK(f.status(0).playing == -1);
    CHECK(s.pad.callback_count() == 0);
  }
  SECTION("another one")
  {
    c.trigger->listen(s.above(s.other));
    CHECK(s.pad.callback_count() == 0);
    f.play_to(128);
    CHECK(f.status(0).playing == -1);
    s.pad.push_value(0);
    s.pad.push_value(100);
    f.play_to(192);
    CHECK(f.status(0).playing == -1);
    s.other.push_value(100);
    f.play_to(256);
    CHECK(f.status(0).playing == 1);
  }
  SECTION("the same, its addresses looked for again")
  {
    c.trigger->listen_again(s.above(s.pad));
    s.pad.push_value(101);
    f.play_to(128);
    CHECK(f.status(0).playing == 1);
    c.trigger->listen_again({});
    f.play_to(192);
    CHECK(f.status(0).playing == -1);
  }
}

TEST_CASE("launcher: expressions edited under the messages", "[launcher][trigger]")
{
  surface s;
  launch_trigger t;
  std::atomic_bool done{};
  std::vector<std::thread> messages;
  for(auto p : {&s.pad, &s.other})
    messages.emplace_back([&, p] {
      for(int i = 0; !done; i++)
        p->push_value(i % 2);
    });
  int64_t pressed = 0;
  std::thread audio{[&] {
    while(!done)
      pressed += t.take().pressed;
  }};
  for(int i = 0; i < 20000; i++)
  {
    if(i % 3 == 0)
      t.listen(
          s.both(s.pulse(s.pad), expressions::binary_operator::AND, s.above(s.other)),
          s.pulse(s.other));
    else if(i % 3 == 1)
      t.listen_again(
          s.both(s.above(s.pad), expressions::binary_operator::OR, s.above(s.other)));
    else
      t.listen({});
  }
  t.listen(s.pulse(s.pad));
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  done = true;
  for(auto& th : messages)
    th.join();
  audio.join();
  CHECK(pressed > 0);
  t.listen({});
  CHECK(s.pad.callback_count() == 0);
  CHECK(s.other.callback_count() == 0);
}

TEST_CASE("launcher: a full queue keeps the stops", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& c = f.add(0, 1, 1, looped(400), 400, 1);
  c.launch.mode = launch_mode::gate;
  f.start();
  int taken = 0;
  for(int i = 0; i < 100; i++)
    taken += f.ask(launcher_request::press, 1, 0);
  CHECK(taken < 100);
  CHECK(f.launcher->refused() == uint32_t(100 - taken));
  for(int i = 0; i < 100; i++)
    CHECK(f.ask(launcher_request::release, 1, 1));
  f.play(256);
  CHECK(f.status(0).playing == -1);
  CHECK(f.heard(64).empty());
}

TEST_CASE("launcher: a record asked before a seek begins where it plays", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400));
  f.start();
  const bool played = GENERATE(false, true);
  if(played)
    f.play_to(128);
  auto log = std::make_shared<performance_log>(64);
  auto taken = log;
  f.launcher->set_log(taken);
  f.root->transport(at(5000));
  f.press(1, 10);
  f.play_buffer();
  performance_event begin, start;
  REQUIRE(log->events.try_dequeue(begin));
  REQUIRE(log->events.try_dequeue(start));
  CHECK((begin == performance_event{0, 5000 * flicks, -1, -1, performance_event::begin}));
  CHECK((start == performance_event{10 * flicks, 0, 0, 1, performance_event::start}));
}

TEST_CASE("launcher: a record has the volume of the lane at each launch", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400));
  f.add(0, 2, 2, looped(400));
  auto log = std::make_shared<performance_log>(64);
  auto taken = log;
  f.lanes[0].gain = 0.25;
  f.start();
  f.press(1);
  f.play_buffer();
  f.launcher->set_log(taken);
  f.play_buffer();
  f.lanes[0].gain = 0.5;
  f.publish();
  f.press(2);
  f.play_buffer();
  f.lanes[0].gain = 0.;
  f.publish();
  f.play_buffer();

  std::vector<double> got;
  for(performance_event x; log->events.try_dequeue(x);)
    if(x.kind == performance_event::start)
      got.push_back(x.gain);
  CHECK(got == std::vector<double>{0.25, 0.5});
}

TEST_CASE("launcher: what was launched is written down", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400));
  auto& b = f.add(0, 2, 2, looped(400));
  b.launch.legato = true;
  b.settings.fade_out = at(30);
  f.start();
  f.press(1);
  f.play_to(128);

  auto log = std::make_shared<performance_log>(64);
  auto taken = log;
  f.launcher->set_log(taken);
  f.press(2, 10);
  f.play_buffer();
  f.stop_lane(0, 20);
  f.play_buffer();
  f.press(1, 30);
  f.play_buffer();
  taken = nullptr;
  f.launcher->set_log(taken);
  REQUIRE(taken == log);

  using e = performance_event;
  std::vector<e> got;
  for(e x; log->events.try_dequeue(x);)
    got.push_back(x);
  const auto t = [](int64_t s) { return s * flicks; };
  const std::vector<e> expected{
      {0, t(128), -1, -1, e::begin},   {0, t(128), 0, 1, e::start},
      {t(10), 0, 0, 1, e::stop},       {t(10), t(138), 0, 2, e::start},
      {t(84), t(30), 0, 2, e::stop},   {t(158), 0, 0, 1, e::start},
      {t(192), 0, 0, 1, e::stop},      {t(192), 0, -1, -1, e::end}};
  REQUIRE(got.size() == expected.size());
  for(std::size_t i = 0; i < got.size(); i++)
  {
    INFO(i);
    CHECK(got[i].kind == expected[i].kind);
    CHECK(got[i].clip == expected[i].clip);
    CHECK(got[i].lane == expected[i].lane);
    CHECK(got[i].time == expected[i].time);
    CHECK(got[i].position == expected[i].position);
  }

  SECTION("what does not fit is counted")
  {
    auto small = std::make_shared<performance_log>(1);
    auto l = small;
    f.launcher->set_log(l);
    for(int i = 0; i < 200; i++)
    {
      f.press(1 + i % 2);
      f.play_buffer();
    }
    CHECK(small->lost > 0);
  }
}

#if defined(LAUNCHER_COUNTS_ALLOCATIONS)
TEST_CASE("launcher: a row of 32 allocates nothing", "[launcher][rt]")
{
  auto ptr = make();
  auto& f = *ptr;
  for(int i = 2; i < 32; i++)
    f.lane(i);
  for(int s = 1; s <= 3; s++)
    for(int i = 0; i < 32; i++)
    {
      auto& c = f.add(i, s, s * 100 + i, looped(400));
      c.settings.fade_out = at(20);
    }
  auto log = std::make_shared<performance_log>();
  f.launcher->set_log(log);
  f.start();
  // Each clip once, for the storage of the nodes
  for(int n = 0; n < 2; n++)
    for(int s = 1; s <= 3; s++)
    {
      f.scene(s);
      f.play(1024);
    }

  int allocations = 0;
  int64_t worst = 0;
  for(int i = 0; i < 300; i++)
  {
    f.st->begin_tick();
    if(i % 4 == 0)
      f.scene(1 + (i / 4) % 3, 0., 13);
    if(i % 4 == 2)
      f.press(100 + i % 32, 31);
    const auto tok = f.token();
    {
      alloc_counter::scope s;
      const auto t0 = std::chrono::steady_clock::now();
      f.root->tick(at(bs), tok);
      const auto t1 = std::chrono::steady_clock::now();
      const int n = s.allocations() + s.frees();
      if(n > 0)
        UNSCOPED_INFO("buffer " << i << ": " << n);
      allocations += n;
      worst = std::max<int64_t>(worst, (t1 - t0).count());
    }
    f.g.state(*f.st);
    f.st->commit();
    f.st->samples_since_start += bs;
    // It is in no graph
    f.root->node->requested_tokens.clear();
  }
  INFO("longest temporal pass, in ns: " << worst);
  CHECK(allocations == 0);
}

TEST_CASE("launcher: notes allocate nothing", "[launcher][notes][rt]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.scenes.clear();
  for(int s = 1; s <= 100; s++)
  {
    f.scenes.push_back(s);
    f.add(0, s, s, looped(400));
  }
  f.order_scenes(f.scenes);
  f.first_note = 0;
  auto n = f.notes();
  f.start();
  for(int s = 0; s < 100; s++)
  {
    n->on(0, s);
    f.play(bs);
  }
  f.play(1024);

  int allocations = 0;
  for(int i = 0; i < 300; i++)
  {
    f.st->begin_tick();
    auto& in = *f.launcher->inputs();
    in.notes->messages.reserve(16);
    for(int k = 0; k < i % 16; k++)
    {
      in.notes->messages.push_back(
          libremidi::from_midi1::note_on(1, (i * 7 + k) % 128, 100));
      in.notes->messages.back().timestamp = (i * 13 + k * 29) % bs;
    }
    const auto tok = f.token();
    {
      alloc_counter::scope s;
      f.root->tick(at(bs), tok);
      in.run(tok, {f.st.get()});
      allocations += s.allocations() + s.frees();
    }
    f.g.state(*f.st);
    f.st->commit();
    f.st->samples_since_start += bs;
    f.root->node->requested_tokens.clear();
  }
  CHECK(allocations == 0);
}

TEST_CASE("launcher: a hundred expressions among a thousand clips", "[launcher][rt]")
{
  surface s;
  auto ptr = make();
  auto& f = *ptr;
  const int triggers = GENERATE(0, 100);
  f.scenes.clear();
  for(int i = 0; i < 100; i++)
    f.scenes.push_back(i + 1);
  for(int i = 0; i < 1000; i++)
  {
    auto& c = f.add(i % 2, 1 + i / 10, 1 + i, looped(400), 1);
    if(i % 10 == 0 && triggers > 0)
      c.trigger = s.on(s.above(i % 20 ? s.pad : s.other, 1 << 20));
  }
  f.start();
  f.play(1024);

  std::vector<int64_t> times;
  int allocations = 0;
  for(int i = 0; i < 2000; i++)
  {
    f.st->begin_tick();
    s.pad.push_value(i);
    const auto tok = f.token();
    {
      alloc_counter::scope count;
      const auto t0 = std::chrono::steady_clock::now();
      f.root->tick(at(bs), tok);
      const auto t1 = std::chrono::steady_clock::now();
      allocations += count.allocations() + count.frees();
      times.push_back((t1 - t0).count());
    }
    f.g.state(*f.st);
    f.st->commit();
    f.st->samples_since_start += bs;
    f.root->node->requested_tokens.clear();
  }
  std::sort(times.begin(), times.end());
  WARN(
      triggers << " expressions, temporal pass in ns: median " << times[1000] << ", 99% "
               << times[1980] << ", longest " << times.back());
  CHECK(allocations == 0);

  if(triggers > 0)
  {
    f.st->begin_tick();
    s.pad.push_value((1 << 20) + 1);
    s.other.push_value((1 << 20) + 1);
    const auto tok = f.token();
    alloc_counter::scope count;
    f.root->tick(at(bs), tok);
    CHECK(count.allocations() + count.frees() == 0);
  }
}
#endif

namespace
{
//! What is run for a process that follows the scenes
struct follower final : time_process
{
  std::shared_ptr<scene_clock> clock;
  int runs{};
  step_gate* gate{};
  std::shared_ptr<time_process> next;
  explicit follower(std::shared_ptr<scene_clock> c)
      : clock{std::move(c)}
  {
  }
  bool follows_scenes() const noexcept override { return true; }
  scene_clock* followed_scenes() const noexcept override { return clock.get(); }
  void state(const token_request& tok) override
  {
    runs++;
    gate = request_gate::current();
    if(next)
      clock->defer(*next, tok);
  }
  void offset_impl(ossia::time_value) override { }
  void transport_impl(ossia::time_value) override { }
};

//! A process that has another one, as a Nodal does
struct process_host final : time_process
{
  std::shared_ptr<time_process> child;
  step_gate* gate{};
  explicit process_host(std::shared_ptr<time_process> p)
      : child{std::move(p)}
  {
  }
  void state(const token_request& tok) override
  {
    std::optional<request_gate> through;
    if(gate)
      through.emplace(*gate);
    if(auto c = child->followed_scenes())
      c->defer(*child, tok);
    else
      child->state(tok);
  }
  void start() override { child->start(); }
  void stop() override { child->stop(); }
  void offset_impl(ossia::time_value) override { }
  void transport_impl(ossia::time_value) override { }
};

}

TEST_CASE("launcher: a launcher in a clip of a launcher, under the scenes", "[launcher][nested]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 2, 7, once(400));
  auto inner = std::make_shared<ossia::launcher>(f.st);
  auto outer = std::make_shared<ossia::launcher>(f.st);
  for(auto& l : {inner, outer})
  {
    auto c = f.clock;
    l->set_scenes(c);
    f.g.add_node(l->node);
    f.g.add_node(l->inputs());
  }
  {
    auto c = f.content();
    inner->swap_content(c);
    f.clips.clear();
  }
  auto holds = std::make_shared<clip>(at(100000));
  holds->content()->set_parent_scene_clock(f.clock);
  holds->content()->add_time_process(inner);
  auto content = std::make_unique<launcher_content>();
  content->add({.name = "x", .feedback = std::make_shared<lane_feedback>(), .id = 0});
  content->add_scene(1, "1");
  content->add(0, {.player = holds, .settings = looped(100000), .id = 1, .scene = 1});
  content->keep(0, 2);
  content->finish();
  outer->swap_content(content);

  auto box = std::make_shared<clip>(at(100000));
  box->set_settings(once(100000));
  box->content()->set_parent_scene_clock(f.clock);
  box->content()->add_time_process(outer);
  f.root->add_time_process(box);

  f.start();
  outer->request({.clip = 1, .kind = launcher_request::press});
  f.play_to(640);
  f.scene(2, 0., 13);
  f.play(1000);
  REQUIRE(!f.heard().empty());
  CHECK(f.heard()[0] == hit{640 + 13, 7.});
}

TEST_CASE("launcher: what waits for the scenes runs once in a buffer", "[launcher][nested][rt]")
{
  auto ptr = make();
  auto& f = *ptr;
  const int count = GENERATE(12, 256, 300);
  auto box = std::make_shared<clip>(at(100000));
  box->set_settings(once(100000));
  box->content()->set_parent_scene_clock(f.clock);
  box->content()->reserve_processes(count);
  std::vector<std::shared_ptr<follower>> all, nested;
  for(int i = 0; i < count; i++)
  {
    all.push_back(std::make_shared<follower>(f.clock));
    nested.push_back(std::make_shared<follower>(f.clock));
    all.back()->next = nested.back();
    box->content()->add_time_process(all.back());
  }
  f.root->add_time_process(box);
  f.start();
  f.root->tick(at(bs), f.token());
#if defined(LAUNCHER_COUNTS_ALLOCATIONS)
  {
    alloc_counter::scope s;
    f.root->tick(at(bs), f.token());
    CHECK(s.allocations() == 0);
  }
#else
  f.root->tick(at(bs), f.token());
#endif
  for(int i = 0; i < count; i++)
  {
    CHECK(all[i]->runs == 2);
    CHECK(nested[i]->runs == 2);
  }
  CHECK((f.clock->refused() > 0) == (count > int(scene_clock::max_deferred)));
}

TEST_CASE("launcher: in another process, on the sample of the scene", "[launcher][nested]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 2, 1, once(400));
  f.root->remove_time_process(f.launcher.get());
  f.root->add_time_process(std::make_shared<process_host>(f.launcher));
  f.start();
  f.play_to(640);
  f.scene(2, 1.);
  f.play(1000);
  REQUIRE(!f.heard().empty());
  CHECK(f.heard()[0].sample == bar);
}

TEST_CASE("launcher: what waits for the scenes keeps its gate", "[launcher][nested]")
{
  auto ptr = make();
  auto& f = *ptr;
  step_gate outer, inner;
  auto p = std::make_shared<follower>(f.clock);
  auto in = std::make_shared<process_host>(p);
  in->gate = &inner;
  auto out = std::make_shared<process_host>(in);
  out->gate = &outer;
  auto after = std::make_shared<follower>(f.clock);
  f.root->add_time_process(out);
  f.root->add_time_process(std::make_shared<process_host>(after));
  f.start();
  f.play(bs);
  CHECK(p->runs == 1);
  CHECK(p->gate == &inner);
  CHECK(inner.parent == &outer);
  CHECK(after->runs == 1);
  CHECK(after->gate == nullptr);
  CHECK(request_gate::current() == nullptr);
}

TEST_CASE("launcher: requests in buffers of any size", "[launcher][buffers]")
{
  const int first = GENERATE(1, 17, 64, 4096);
  const int second = GENERATE(1, 17, 64, 4096);
  INFO("buffers of " << first << ", then " << second);
  auto ptr = make();
  auto& f = *ptr;
  f.scenes = {1, 2, 3};
  f.add(0, 2, 1, once(100));
  f.add(1, 1, 2, once(100));
  const auto play = [&](int64_t samples) {
    const auto end = f.st->samples_since_start + samples;
    while(f.st->samples_since_start < end)
      f.play_buffer(second);
  };
  const int sample = first * 15 / 16;

  SECTION("A note that comes by a cable")
  {
    const bool on_the_grid = GENERATE(false, true);
    if(on_the_grid)
      f.order_scenes(f.scenes, 1.);
    auto n = f.notes();
    f.start();
    while(f.st->samples_since_start < 5000)
      f.play_buffer(first);
    const int64_t at_start = f.st->samples_since_start;
    n->on(sample, 37);
    f.play_buffer(first);
    play(20000);
    CHECK(f.clock->current() == 2);
    CHECK(f.clock->refused() == 0);
    REQUIRE(f.heard().size() == 1);
    const int64_t asked = at_start + sample;
    // At its place in the next buffer, or where the one after starts
    const int64_t taken = at_start + first + std::min(sample, second);
    const auto heard = f.heard()[0];
    CHECK(heard.value == 1.);
    if(!on_the_grid)
    {
      CHECK(heard.sample == taken);
    }
    else
    {
      const int64_t next = (asked + bar - 1) / bar * bar;
      CHECK(heard.sample >= std::max(next, taken) - 1);
      CHECK(heard.sample <= std::max(next, taken) + 1);
    }
  }
  SECTION("A scene, then a clip, in the buffer to come")
  {
    f.start();
    for(int i = 0; i < 3; i++)
      f.play_buffer(first);
    const int64_t now = f.st->samples_since_start;
    f.scene(2, 0., sample);
    f.launcher->request(
        {.clip = 2, .sample = sample, .kind = launcher_request::press});
    // Another device is there by now
    play(5000);
    const int64_t at = now + std::min(sample, second);
    std::vector<int64_t> starts;
    double sum = 0.;
    for(auto& h : f.heard())
    {
      starts.push_back(h.sample);
      sum += h.value;
    }
    REQUIRE(!starts.empty());
    CHECK(starts.front() == at);
    CHECK(sum == 3.);
  }
  SECTION("On the bar")
  {
    f.start();
    f.play_buffer(first);
    f.scene(2, 1.);
    f.launcher->request({.rate = 1., .clip = 2, .kind = launcher_request::press});
    const int64_t next = (f.st->samples_since_start + bar - 1) / bar * bar;
    bool small = true;
    while(f.st->samples_since_start < 12000)
      f.play_buffer(std::exchange(small, !small) ? second : first);
    const auto h = f.heard();
    REQUIRE(!h.empty());
    CHECK(h.front().sample >= next);
    CHECK(h.back().sample <= next + 1);
  }
}

TEST_CASE("launcher: a note does not ring while the time goes back", "[launcher][notes]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& c = f.add(0, 1, 1, once(40000), 40000, 100);
  nodes::note_data n;
  n.start = at(100);
  n.duration = at(20000);
  n.pitch = 60;
  n.velocity = 100;
  f.add_notes(c, {n});
  f.start();
  f.play_to(6400);
  f.press(1);
  f.play(1280);
  REQUIRE(f.midi_out->events.size() == 1);
  const auto position = f.status(0).position;

  f.root->set_speed(-1.);
  f.play(640);
  REQUIRE(f.midi_out->events.size() == 2);
  CHECK(f.midi_out->events[1].value == -60.);
  CHECK(f.midi_out->events[1].sample <= 7680 + bs);

  f.root->set_speed(1.);
  const auto heard = f.heard().size();
  f.play(640);
  CHECK(f.midi_out->events.size() == 2);
  CHECK(f.heard().size() > heard);
  CHECK(f.status(0).position == position + at(640).impl);
}

TEST_CASE("launcher: many clips fade out in a lane", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  for(int i = 1; i <= 12; i++)
  {
    auto s = once(40000);
    s.fade_in = at(500);
    // The first one stays the loudest
    s.fade_out = at(i == 1 ? 38000 : 8000);
    f.add(0, 1, i, s, 40000, 1).settings.gain = 1. / i;
  }
  f.start();
  for(int i = 1; i <= 12; i++)
  {
    f.press(i, 7);
    f.play(320);
    if(i == 1)
      f.play(960);
  }
  f.play(6400);
  double worst = 0.;
  const auto& out = f.out->samples;
  for(std::size_t i = 1; i < out.size(); i++)
    worst = std::max(worst, std::abs(out[i] - out[i - 1]));
  CHECK(worst < 0.05);
  // The long fade was not the one to go
  CHECK(out.back() > 0.5);
}

TEST_CASE("launcher: a stop without room, then an edit", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400), 400, 1);
  f.start();
  f.press(1);
  f.play(256);
  REQUIRE(f.status(0).playing == 1);
  for(std::size_t i = 0; i < ossia::launcher::max_requests; i++)
    f.stop_lane(1);
  f.stop_lane(0);
  f.publish();
  f.play(256);
  CHECK(f.status(0).playing == -1);
}

TEST_CASE("launcher: no message waits for the evaluation of another", "[launcher][trigger]")
{
  struct state
  {
    std::atomic_bool holds{}, held{};
  } slow;
  struct slow_expression final : expressions::expression_generic_base
  {
    state& slow;
    explicit slow_expression(state& s)
        : slow{s}
    {
    }
    void update() override { }
    bool evaluate() const override
    {
      if(slow.holds.exchange(false))
      {
        slow.held = true;
        slow.held.notify_all();
        slow.held.wait(true);
      }
      return false;
    }
    void on_first_callback_added(expressions::expression_generic&) override { }
    void on_removing_last_callback(expressions::expression_generic&) override { }
  };
  surface s;
  launch_trigger t;
  constexpr auto either = expressions::binary_operator::OR;
  // The addresses are read, then it holds
  t.listen(s.both(
      s.both(s.above(s.pad), either, s.above(s.other)), either,
      expressions::make_expression_generic<slow_expression>(slow)));
  slow.holds = true;
  std::thread message{[&] { s.other.push_value(0); }};
  slow.held.wait(false);
  std::atomic_bool returned{};
  std::thread audio{[&] {
    s.pad.push_value(1);
    returned = true;
  }};
  for(int i = 0; i < 2000 && !returned; i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(returned);
  slow.held = false;
  slow.held.notify_all();
  message.join();
  audio.join();
  CHECK(t.take().pressed);
  t.listen({});
}

TEST_CASE("launcher: a lane that ends while something waits", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  const int size = GENERATE(17, 64, 512, 4096);
  INFO("buffers of " << size);
  // What is asked, each at its sample
  struct asked
  {
    int64_t at;
    launcher_request::kind_t kind;
    int32_t what;
    double rate;
  };
  const auto play = [&](std::initializer_list<asked> all) {
    f.start();
    auto it = all.begin();
    for(int64_t date = 0; date < 5000; date += size)
    {
      for(; it != all.end() && it->at < date + size; ++it)
        f.launcher->request(
            {.rate = it->rate,
             .clip = it->what,
             .lane = it->what,
             .sample = int(it->at - date),
             .kind = it->kind});
      f.play_buffer(size);
    }
  };
  // It fades out in its last buffer
  const auto last = [&](double id) {
    int64_t res = -1;
    for(auto& h : f.heard())
      if(h.value <= id)
        res = h.sample;
    return res;
  };
  const auto first = [&](double id) {
    for(auto& h : f.heard())
      if(h.value == id)
        return h.sample;
    return int64_t{-1};
  };
  using enum launcher_request::kind_t;

  SECTION("By itself, just before the bar where it was to stop")
  {
    f.add(0, 1, 1, once(1990), 2000);
    play({{0, press, 1, 0.}, {1500, stop_lane, 0, 1.}});
    CHECK(last(1) == 1900);
    CHECK(f.status(0).playing == -1);
    CHECK(f.status(0).waiting == -1);
    CHECK(f.status(0).waits == lane_status::nothing);
  }
  SECTION("By itself, just before the bar of the next clip")
  {
    f.add(0, 1, 1, once(1990), 2000);
    f.add(0, 2, 2, looped(400));
    play({{0, press, 1, 0.}, {1500, press, 2, 1.}});
    CHECK(last(1) == 1900);
    CHECK(first(2) == 2000);
    CHECK(f.status(0).playing == 2);
  }
  SECTION("Released just before the bar of the next clip")
  {
    const bool on_the_bar = GENERATE(false, true);
    auto& c = f.add(0, 1, 1, looped(400));
    c.launch.mode = launch_mode::gate;
    c.launch.rate = on_the_bar ? 1. : 0.;
    f.add(0, 2, 2, looped(400));
    play({{0, press, 1, 0.}, {1546, press, 2, 1.}, {1836, release, 1, -1.}});
    CHECK(last(1) == (on_the_bar ? 1900 : 1800));
    CHECK(first(2) == 2000);
    CHECK(f.status(0).playing == 2);
  }
  SECTION("Released while the next clip waits for its end")
  {
    auto& c = f.add(0, 1, 1, looped(1000));
    c.launch.mode = launch_mode::gate;
    f.add(0, 2, 2, looped(400)).launch.at_clip_end = true;
    play({{0, press, 1, 0.}, {1546, press, 2, -1.}, {1836, release, 1, -1.}});
    CHECK(first(2) == 1836);
  }
  SECTION("Stopped while a clip waits for the bar: it does not start")
  {
    f.add(0, 1, 1, looped(400));
    f.add(0, 2, 2, looped(400));
    play({{0, press, 1, 0.}, {1546, press, 2, 1.}, {1980, stop_lane, 0, 0.}});
    CHECK(last(1) == 1900);
    CHECK(first(2) == -1);
    CHECK(f.status(0).playing == -1);
    CHECK(f.status(0).waits == lane_status::nothing);
  }
}

TEST_CASE("launcher: what follows a clip leaves what was asked", "[launcher][buffers]")
{
  using enum launcher_request::kind_t;
  const int size = GENERATE(1, 17, 64, 512, 4096);
  INFO("buffers of " << size);
  auto ptr = make();
  auto& f = *ptr;
  // `ask` at a sample, then up to 3000. The bar is at 2000.
  const auto play = [&](int64_t at, const std::function<void(int)>& ask) {
    f.start();
    f.press(1, 0);
    for(int64_t date = 0; date < 3000; date += size)
    {
      if(at >= date && at < date + size)
        ask(int(at - date));
      f.play_buffer(size);
      if(date > at && date + size < 1990)
      {
        INFO("told at " << date + size);
        CHECK(f.status(0).waits != lane_status::nothing);
      }
    }
  };
  const auto lane = [&](launcher_request::kind_t kind, int32_t what) {
    return [&f, kind, what](int sample) {
      f.launcher->request(
          {.rate = 1., .clip = what, .lane = what, .sample = sample, .kind = kind});
    };
  };
  const auto first = [&](double id) {
    for(auto& h : f.heard())
      if(h.value == id)
        return h.sample;
    return int64_t{-1};
  };
  // It fades out in its last buffer
  const auto last = [&](double id) {
    int64_t res = -1;
    for(auto& h : f.heard())
      if(h.value <= id)
        res = h.sample;
    return res;
  };

  SECTION("in its lane")
  {
    enum
    {
      Once,
      Loops,
      Itself
    };
    const int how = GENERATE(Once, Loops, Itself);
    auto& c = how == Once    ? f.add(0, 1, 1, once(1500), 1500)
              : how == Loops ? f.add(0, 1, 1, looped(500), 500)
                             : f.add(0, 1, 1, once(500), 500);
    c.launch.follow = follow_kind::clip;
    c.launch.follow_clip = how == Itself ? 1 : 2;
    c.launch.follow_loops = how == Loops ? 3 : 1;
    f.add(0, 2, 2, looped(400));
    f.add(0, 3, 3, looped(400));
    const int64_t until = how == Once ? 1400 : 1900;
    INFO("clip " << how);

    SECTION("a stop")
    {
      const bool all = GENERATE(false, true);
      f.start();
      f.press(1, 0);
      for(int64_t date = 0; date < 3000; date += size)
      {
        if(1210 >= date && 1210 < date + size)
          lane(all ? stop_all : stop_lane, 0)(int(1210 - date));
        f.play_buffer(size);
        // Once the clip has ended there is nothing left to stop.
        if(date > 1210 && date + size < 1490)
          CHECK(f.status(0).waits == lane_status::stop);
      }
      CHECK(first(2) == -1);
      CHECK(last(1) == until);
      CHECK(f.status(0).playing == -1);
      CHECK(f.status(0).waits == lane_status::nothing);
    }
    SECTION("a clip")
    {
      play(1210, lane(press, 3));
      CHECK(first(2) == -1);
      CHECK(last(1) == until);
      CHECK(first(3) == 2000);
    }
    SECTION("a scene")
    {
      play(1210, [&](int sample) { f.scene(3, 1., sample); });
      CHECK(first(2) == -1);
      CHECK(last(1) == until);
      CHECK(first(3) == 2000);
    }
    SECTION("a scene that stops the lane")
    {
      f.clips.pop_back();
      f.start();
      f.press(1, 0);
      for(int64_t date = 0; date < 3000; date += size)
      {
        if(1210 >= date && 1210 < date + size)
          f.scene(3, 1., int(1210 - date));
        f.play_buffer(size);
      }
      CHECK(first(2) == -1);
      CHECK(last(1) == until);
      CHECK(f.status(0).playing == -1);
    }
    SECTION("but not what is asked after it")
    {
      const bool scene = GENERATE(false, true);
      if(scene)
        play(1700, [&](int sample) { f.scene(3, 1., sample); });
      else
        play(1700, lane(press, 3));
      if(how != Itself)
        CHECK(first(2) == 1500);
      CHECK(first(3) == 2000);
    }
  }
  SECTION("a scene that does nothing in the lane")
  {
    auto& c = f.add(0, 1, 1, once(1500), 1500);
    c.launch.follow = follow_kind::next;
    f.add(0, 2, 2, looped(400));
    f.kept.push_back({0, 3});
    f.start();
    f.press(1, 0);
    for(int64_t date = 0; date < 3000; date += size)
    {
      if(1210 >= date && 1210 < date + size)
        f.scene(3, 1., int(1210 - date));
      f.play_buffer(size);
    }
    CHECK(first(2) == 1500);
    CHECK(f.status(0).playing == 2);
  }
  SECTION("in another lane")
  {
    auto& c = f.add(0, 1, 1, once(1500), 1500);
    c.launch.follow = follow_kind::clip;
    c.launch.follow_clip = 4;
    f.add(1, 1, 4, looped(400));
    f.add(1, 2, 5, looped(400));
    f.start();
    f.press(1, 0);
    f.press(5, 0);
    for(int64_t date = 0; date < 3000; date += size)
    {
      if(1210 >= date && 1210 < date + size)
        lane(stop_lane, 1)(int(1210 - date));
      f.play_buffer(size);
    }
    CHECK(f.out->samples[1600] == 5.);
    CHECK(f.heard().back().sample == 1900);
  }
}

TEST_CASE("launcher: the same at every buffer size", "[launcher][buffers]")
{
  constexpr int64_t end = 24000;
  const int size = GENERATE(17, 37, 64, 480, 2048, 4096);
  const int seed = GENERATE(range(0, 60));
  INFO("buffers of " << size << ", seed " << seed);

  const auto play = [&](int frames) {
    std::mt19937 random(seed);
    const auto pick = [&](int n) { return int(random() % n); };
    auto ptr = make();
    auto& f = *ptr;
    f.default_rate = 1.;
    for(int l = 0; l < 2; l++)
      for(int s = 1; s <= 3; s++)
      {
        const int content = 200 * (1 + pick(4));
        auto settings = once(content * (1 + pick(3)) - pick(2) * 10);
        settings.end = clip_end_mode(pick(3));
        auto& c = f.add(l, s, l * 10 + s, settings, content);
        c.launch.mode = launch_mode(pick(4));
        c.launch.rate = pick(2);
        c.launch.at_clip_end = pick(4) == 0;
        if(pick(2))
          c.launch.follow = follow_kind(1 + pick(5));
      }
    f.start();

    std::vector<std::pair<int64_t, std::variant<launcher_request, scene_request>>> asked;
    for(int64_t t = pick(2000); t < end; t += 1 + pick(1500))
    {
      const int s = 1 + pick(3), l = pick(2);
      if(pick(4) == 0)
        asked.emplace_back(
            t, scene_request{
                   .rate = double(pick(2)), .scene = s, .source = scene_source::launcher});
      else
        asked.emplace_back(
            t, launcher_request{
                   .rate = double(pick(3) - 1),
                   .clip = l * 10 + s,
                   .lane = l,
                   .kind = launcher_request::kind_t(pick(5))});
    }
    auto it = asked.begin();
    for(int64_t date = 0; date < end; date += frames)
    {
      for(; it != asked.end() && it->first < date + frames; ++it)
        std::visit(
            [&]<typename T>(T& r) {
              r.sample = int(it->first - date);
              if constexpr(std::is_same_v<T, scene_request>)
                f.clock->request(r);
              else
                f.launcher->request(r);
            },
            it->second);
      f.play_buffer(frames);
    }
    auto heard = f.heard();
    std::erase_if(heard, [](auto& h) { return h.sample >= end; });
    // How a stop without fade ends its buffer depends on the size
    for(auto& h : heard)
      h.value = 0.;
    return heard;
  };
  CHECK(play(size) == play(512));
}

TEST_CASE("launcher: the last request of a lane wins", "[launcher][scenes][buffers]")
{
  using enum launcher_request::kind_t;
  const int size = GENERATE(1, 17, 64, 512, 4096);
  // In bars. The launches wait for the same one, or not.
  const int scene_bars = GENERATE(2, 4), lane_bars = GENERATE(2, 4);
  INFO("buffers of " << size << ", the scenes each " << scene_bars
                     << " bars, the lanes each " << lane_bars);
  auto ptr = make();
  auto& f = *ptr;
  // Lane 0: 1, 2, 3; lane 1: 11, 12, 13
  for(int l = 0; l < 2; l++)
    for(int s = 1; s <= 3; s++)
      f.add(l, s, 10 * l + s, looped(400), 400, 1);
  f.start();

  using asked = std::function<void(int sample)>;
  const auto scene = [&](int32_t id) -> asked {
    return [&, id](int sample) { f.scene(id, 1. / scene_bars, sample); };
  };
  const auto lane = [&](launcher_request::kind_t kind, int32_t what) -> asked {
    return [&, kind, what](int sample) {
      f.launcher->request(
          {.rate = 1. / lane_bars,
           .clip = what,
           .lane = what,
           .sample = sample,
           .kind = kind});
    };
  };

  // The scene 1 plays from the beginning.
  constexpr int64_t from = 4200, to = 8600;
  f.scene(1);
  struct told
  {
    int64_t date;
    lane_status lanes[2];
    int32_t scene;
  };
  std::vector<told> said;
  const auto play = [&](const asked& first, const asked& second) {
    for(int64_t date = 0; date < to; date += size)
    {
      if(4100 >= date && 4100 < date + size)
        first(int(4100 - date));
      if(from >= date && from < date + size)
        second(int(from - date));
      f.play_buffer(size);
      if(date > from)
        said.push_back(
            {date + size, {f.status(0), f.status(1)}, f.clock->pending()});
    }
  };
  const int64_t scene_at = scene_bars == 2 ? 6000 : 8000;
  const int64_t lane_at = lane_bars == 2 ? 6000 : 8000;

  // From a date, the clip of each lane. -1: none
  struct playing
  {
    int64_t date;
    int32_t lanes[2];
  };
  std::vector<playing> expected{{from, {1, 11}}};
  int32_t last_scene = 2;
  SECTION("a scene, then a clip")
  {
    play(scene(2), lane(press, 3));
    if(scene_at < lane_at)
      expected.push_back({scene_at, {1, 12}});
    else if(lane_at < scene_at)
      expected.push_back({lane_at, {3, 11}});
    expected.push_back({std::max(scene_at, lane_at), {3, 12}});
  }
  SECTION("a clip, then a scene")
  {
    play(lane(press, 3), scene(2));
    if(lane_at < scene_at)
      expected.push_back({lane_at, {3, 11}});
    expected.push_back({scene_at, {2, 12}});
  }
  SECTION("a scene, then all the lanes stop")
  {
    play(scene(2), lane(stop_all, -1));
    last_scene = 1;
    expected.push_back({lane_at, {-1, -1}});
  }
  SECTION("a scene, then a lane stops")
  {
    play(scene(2), lane(stop_lane, 0));
    if(scene_at < lane_at)
      expected.push_back({scene_at, {1, 12}});
    else if(lane_at < scene_at)
      expected.push_back({lane_at, {-1, 11}});
    expected.push_back({std::max(scene_at, lane_at), {-1, 12}});
  }
  SECTION("all the lanes stop, then a scene")
  {
    play(lane(stop_all, -1), scene(2));
    if(lane_at < scene_at)
      expected.push_back({lane_at, {-1, -1}});
    expected.push_back({scene_at, {2, 12}});
  }

  CHECK(f.clock->current() == last_scene);
  for(auto [date, lanes] : expected)
  {
    INFO("at " << date);
    const double sum = std::max(lanes[0], 0) + std::max(lanes[1], 0);
    CHECK(std::abs(f.out->samples[date + 200] - sum) < 1e-6);
  }

  // What is said to wait is what comes next, when it is said to
  for(const auto& t : said)
  {
    // On the point itself, the rounding of a sample decides
    if(std::abs(t.date - scene_at) <= 1 || std::abs(t.date - lane_at) <= 1)
      continue;
    INFO("told at " << t.date);
    CHECK(t.scene == (last_scene == 2 && t.date < scene_at ? 2 : -1));
    for(int l = 0; l < 2; l++)
    {
      INFO("lane " << l);
      int32_t now = -1, then = -1;
      int64_t next = -1;
      for(const auto& e : expected)
      {
        if(e.date <= t.date)
          now = e.lanes[l];
        else if(next < 0 && e.lanes[l] != now)
        {
          next = e.date;
          then = e.lanes[l];
        }
      }
      CHECK(t.lanes[l].playing == now);
      CHECK(t.lanes[l].waiting == then);
      CHECK(
          t.lanes[l].waits
          == (next < 0   ? lane_status::nothing
              : then < 0 ? lane_status::stop
                         : lane_status::start));
      if(next >= 0)
        CHECK(std::abs(t.lanes[l].wait - at(double(next - t.date)).impl) <= at(1).impl);
    }
  }
}

TEST_CASE("launcher: a launch taken back leaves the scene that waits", "[launcher][scenes]")
{
  using enum launcher_request::kind_t;
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400), 400, 1);
  f.add(0, 2, 2, looped(400), 400, 1);
  auto& c = f.add(0, 3, 3, looped(400), 400, 1);
  const auto mode = GENERATE(launch_mode::toggle, launch_mode::gate);
  c.launch.mode = mode;
  f.start();
  f.scene(1);
  f.play(256);
  f.scene(2, 1.);
  f.play(64);
  f.ask(press, 3, -1, 1.);
  f.play(64);
  CHECK(f.status(0).waiting == 3);
  f.ask(mode == launch_mode::gate ? release : press, 3, -1, 1.);
  f.play(64);
  CHECK(f.status(0).waiting == 2);
  f.play(1000);
  CHECK(f.status(0).playing == 2);
}

TEST_CASE("launcher: stops without room win over the scene that waits", "[launcher][scenes]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(400), 400, 1);
  f.add(0, 2, 2, looped(400), 400, 1);
  f.start();
  f.scene(1);
  f.play(256);
  f.scene(2, 1.);
  f.play(64);
  const bool all = GENERATE(false, true);
  for(std::size_t i = 0; i < ossia::launcher::max_requests; i++)
    f.stop_lane(1);
  f.launcher->request(
      {.lane = 0, .kind = all ? launcher_request::stop_all : launcher_request::stop_lane});
  f.play(64);
  CHECK(f.status(0).playing == -1);
  CHECK(f.status(0).waits == lane_status::nothing);
  CHECK(f.clock->pending() == (all ? -1 : 2));
  f.play(1500);
  CHECK(f.status(0).playing == -1);
}

TEST_CASE("launcher: a stop after a clip has its chance too", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto s = looped(100);
  s.end = GENERATE(clip_end_mode::loop, clip_end_mode::hold);
  auto& c = f.add(0, 1, 1, s, 100, 100);
  c.launch.follow = follow_kind::stop;
  c.launch.follow_chance = GENERATE(0., 1., 0.25);
  f.start();
  f.press(1, 3);
  f.play_to(1000);
  if(c.launch.follow_chance == 0.)
    CHECK(f.status(0).playing == 1);
  else if(c.launch.follow_chance == 1.)
    CHECK(f.status(0).playing == -1);
  else if(s.end == clip_end_mode::loop)
  {
    int passes = 0;
    for(int i = 0; i < 1000; i++)
    {
      f.stop_lane(0);
      f.play(128);
      const auto from = int64_t(f.out->samples.size());
      f.press(1);
      f.play(6400);
      passes += int(f.heard(from).size());
    }
    CHECK(passes / 1000. == Catch::Approx(4.).margin(0.5));
  }
}

namespace
{
//! Writes down the values of its inlet, at their sample of the whole.
struct value_sink final : nonowning_graph_node
{
  value_inlet in;
  hits got;
  int64_t buffer{};
  value_sink() { m_inlets.push_back(&in); }
  std::string label() const noexcept override { return "value_sink"; }
  void run(const token_request&, exec_state_facade e) noexcept override
  {
    for(const auto& v : in->get_data())
      got.push_back({buffer + v.timestamp, ossia::convert<double>(v.value)});
    buffer += e.bufferSize();
  }
};

std::shared_ptr<value_sink> add_value_sink(fixture& f)
{
  auto n = std::make_shared<value_sink>();
  f.g.add_node(n);
  f.root->add_time_process(std::make_shared<node_process>(n));
  return n;
}

void write_at(fixture& f, time_event& ev, const std::shared_ptr<value_sink>& to, float v)
{
  auto n = std::make_shared<nodes::state_writer>();
  n->execution = f.st;
  n->inlets.push_back({{to, &to->in}, v});
  f.g.add_node(n);
  ev.add_time_process(std::make_shared<nodes::state_process>(n));
}

//! The same constant signal, to compare envelopes.
launcher_clip& add_constant(fixture& f, int32_t scene, int32_t id, clip_settings s)
{
  return f.add(0, scene, id, s, 40000, 1);
}
}

TEST_CASE("launcher: the end state is sent where the clip is cut", "[launcher][state]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& a = f.add(0, 1, 1, looped(4000), 4000);
  auto& b = f.add(0, 2, 2, looped(4000), 4000);
  auto sink = add_value_sink(f);
  write_at(f, *a.player->start_event(), sink, 1.f);
  write_at(f, *a.player->end_event(), sink, 2.f);
  write_at(f, *b.player->start_event(), sink, 3.f);
  f.start();
  f.press(1, 10);
  f.play_buffer();
  f.play_buffer();

  SECTION("stopped")
  {
    f.stop_lane(0, 40);
    f.play_buffer();
    CHECK(sink->got == hits{{10, 1.}, {168, 2.}});
  }
  SECTION("replaced")
  {
    f.press(2, 40);
    f.play_buffer();
    CHECK(sink->got == hits{{10, 1.}, {168, 2.}, {168, 3.}});
  }
  SECTION("by the grid")
  {
    f.ask(launcher_request::stop, 1, -1, 1.);
    f.play_to(1100);
    CHECK(sink->got == hits{{10, 1.}, {1000, 2.}});
  }
}

TEST_CASE("launcher: a clip that got to its end ends once", "[launcher][state]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto s = once(128);
  s.fade_out = at(32);
  auto& a = f.add(0, 1, 1, s, 400, 1);
  auto& b = f.add(0, 2, 2, looped(4000), 4000, 4000);
  auto sink = add_value_sink(f);
  write_at(f, *a.player->end_event(), sink, 2.f);
  write_at(f, *b.player->start_event(), sink, 3.f);
  f.start();
  // Inside of a buffer, then on the seam of two
  const int start = GENERATE(20, 0);
  f.press(1, start);
  f.play_buffer();
  f.play_buffer();
  const int64_t end = start + 128;

  SECTION("replaced there")
  {
    f.press(2, start);
    f.play_buffer();
    f.play_buffer();
    CHECK(sink->got.size() == 2);
    CHECK(sink->got.back() == hit{end, 3.});
    CHECK(f.heard(end) == hits{{end, 2.}});
  }
  SECTION("stopped there")
  {
    f.stop_lane(0, start);
    f.play_buffer();
    f.play_buffer();
    CHECK(sink->got.size() == 1);
    CHECK(f.heard(end).empty());
  }
  SECTION("paused there")
  {
    if(start == 0)
      for(int i = 0; i < 3; i++)
      {
        f.st->begin_tick();
        f.root->tick(ossia::time_value{}, f.token(0));
        f.g.state(*f.st);
        f.st->commit();
        f.st->samples_since_start += bs;
      }
    f.play_buffer();
    CHECK(sink->got.size() == 1);
  }
  SECTION("and once more each time it is launched")
  {
    a.launch.mode = launch_mode::retrigger;
    f.publish();
    f.press(1, start);
    f.play(256);
    CHECK(sink->got.size() == 2);
  }
}

TEST_CASE("launcher: each launch and pass has its own fades", "[launcher][buffers]")
{
  const int kind = GENERATE(0, 1, 2, 3);
  const auto play = [&](int size) {
    auto ptr = make();
    auto& f = *ptr;
    auto s = looped(320);
    s.content_start = at(100);
    s.fade_in = at(64);
    if(kind == 1)
      s = {.length = at(40000), .fade_in = at(64), .fade_out = at(100)};
    if(kind == 2)
    {
      s.content_start = ossia::time_value{};
      s.fade_out = at(8);
    }
    if(kind == 3)
      s.gain = 0.5;
    add_constant(f, 1, 1, s);
    f.start();
    const std::vector<std::pair<int, launcher_request::kind_t>> asked
        = kind == 1 ? std::vector<std::pair<int, launcher_request::kind_t>>{
                          {10, launcher_request::press},
                          {150, launcher_request::stop},
                          {200, launcher_request::press},
                          {350, launcher_request::stop}}
          : kind == 2
              ? std::vector<std::pair<int, launcher_request::kind_t>>{
                    {10, launcher_request::press}, {100, launcher_request::stop},
                    {120, launcher_request::press}}
              : std::vector<std::pair<int, launcher_request::kind_t>>{
                    {10, launcher_request::press}};
    for(int64_t at = 0; at < 1024; at += size)
    {
      for(auto [date, what] : asked)
        if(date >= at && date < at + size)
          f.ask(what, 1, int(date - at));
      f.play_buffer(size);
    }
    return f.out->samples;
  };
  const auto whole = play(512);
  const auto cut = play(64);
  REQUIRE(whole.size() == cut.size());
  int64_t wrong = -1;
  for(std::size_t i = 0; i < whole.size() && wrong < 0; i++)
    if(std::abs(whole[i] - cut[i]) > 0.03)
      wrong = int64_t(i);
  CAPTURE(kind);
  CHECK(wrong == -1);
  const double gain = kind == 3 ? 0.5 : 1.;
  CHECK(whole[10 + 16] == Catch::Approx(gain * 0.25).margin(0.03));
  CHECK(whole[10 + 64] == Catch::Approx(gain).margin(0.03));
}

TEST_CASE("launcher: a clip made shorter than what was played ends", "[launcher][state]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& a = f.add(0, 1, 1, once(1000), 4000, 1);
  auto sink = add_value_sink(f);
  write_at(f, *a.player->end_event(), sink, 2.f);
  f.start();
  f.press(1);
  f.play(256);
  a.settings.length = at(200);
  f.publish();
  f.play(256);
  CHECK(sink->got == hits{{256, 2.}});
  CHECK(f.status(0).playing == -1);
}

namespace
{
struct midi_input_protocol final
    : net::protocol_base
    , net::midi::midi_stream
{
  midi_input_protocol()
      : protocol_base{flags{}}
  {
  }
  bool pull(net::parameter_base&) override { return false; }
  bool push(const net::parameter_base&, const ossia::value&) override { return false; }
  bool push_raw(const net::full_parameter_data&) override { return false; }
  bool observe(net::parameter_base&, bool) override { return false; }
  bool update(net::node_base&) override { return false; }
  libremidi::midi_in* midi_in() const noexcept override { return input.get(); }
  void enable_registration() override { }
  void push_value(const libremidi::ump&) override { }
  void push_value(const libremidi::message&) override { }
  std::optional<int> stream_channel(const net::node_base&) const noexcept override
  {
    return std::nullopt;
  }

  std::unique_ptr<libremidi::midi_in> input = std::make_unique<libremidi::midi_in>(
      libremidi::input_configuration{
          .on_message = [](auto&&...) {}, .on_warning = [](auto&&...) {}},
      libremidi::dummy_configuration{});
};
}

TEST_CASE("launcher: the address of the notes can be off", "[launcher][notes]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 2, 2, looped(400));
  auto proto = std::make_unique<midi_input_protocol>();
  auto& stream = *proto;
  net::generic_device dev{std::move(proto), "midi"};
  auto& in = f.launcher->inputs()->notes;
  in.address = dev.get_root_node().create_parameter(val_type::INT);
  f.st->register_device(&dev);
  f.st->apply_device_changes();
  f.st->register_port(in);
  f.start();
  f.play_buffer();
  const auto send = [&] {
    REQUIRE(stream.receive_ump(libremidi::from_midi1::note_on(1, 37, 100)));
  };

  f.st->set_address_use(in, inlet::address_off);
  send();
  f.play(256);
  CHECK(f.clock->current() == -1);
  CHECK(f.status(0).playing == -1);

  f.st->set_address_use(in, inlet::address_default);
  send();
  f.play(256);
  CHECK(f.clock->current() == 2);
  CHECK(f.status(0).playing == 2);
  f.st->unregister_port(in);
}

TEST_CASE("launcher: a full queue keeps the release of what it holds", "[launcher]")
{
  using enum launcher_request::kind_t;
  auto ptr = make();
  auto& f = *ptr;
  auto& a = f.add(0, 1, 1, looped(4000), 4000, 1);
  a.launch.mode = launch_mode::gate;
  auto& b = f.add(1, 1, 2, looped(4000), 4000, 1);
  b.launch.mode = launch_mode::gate;
  f.add(0, 2, 3, looped(4000), 4000, 1);
  f.start();
  f.play_buffer();
  const auto fill = [&](std::size_t n) {
    for(std::size_t i = 0; i < n; i++)
      CHECK(f.ask(release, 2, 0));
  };
  constexpr auto room = ossia::launcher::max_requests;

  SECTION("a gate, at once")
  {
    CHECK(f.ask(press, 1, 3));
    fill(room - 1);
    CHECK(f.ask(release, 1, 20));
    f.play(256);
    CHECK(f.status(0).playing == -1);
    CHECK(f.status(0).waits == lane_status::nothing);
  }
  SECTION("a gate that waits for the bar")
  {
    CHECK(f.ask(press, 1, 3, 1.));
    fill(room - 1);
    CHECK(f.ask(release, 1, 20));
    f.play(1500);
    CHECK(f.status(0).playing == -1);
    CHECK(f.status(0).waits == lane_status::nothing);
  }
  SECTION("a stop")
  {
    CHECK(f.ask(start, 3, 3));
    fill(room - 1);
    CHECK(f.ask(stop, 3, 20));
    f.play(256);
    CHECK(f.status(0).playing == -1);
  }
  SECTION("pressed in a later part of the buffer")
  {
    CHECK(f.ask(press, 1, 40));
    fill(room - 1);
    CHECK(f.ask(release, 1, 50));
    f.st->begin_tick();
    for(int i = 0; i < 2; i++)
    {
      auto tok = f.token();
      tok.start_sample = i * bs / 2;
      tok.length_sample = bs / 2;
      f.root->tick(at(bs / 2), tok);
    }
    f.g.state(*f.st);
    f.st->commit();
    f.st->samples_since_start += bs;
    f.play(256);
    CHECK(f.status(0).playing == -1);
  }
  SECTION("with an edit before it plays")
  {
    CHECK(f.ask(press, 1, 3));
    fill(room - 1);
    CHECK(f.ask(release, 1, 20));
    f.publish();
    f.play(256);
    CHECK(f.status(0).playing == -1);
  }
  SECTION("what is asked after it stays")
  {
    CHECK(f.ask(press, 1, 3));
    fill(room - 1);
    CHECK(f.ask(release, 1, 20));
    f.scene(2, 0., 30);
    f.play(256);
    CHECK(f.status(0).playing == 3);
    CHECK(f.status(0).waits == lane_status::nothing);
  }
  SECTION("pressed again, it plays")
  {
    CHECK(f.ask(press, 1, 3));
    fill(room - 1);
    CHECK(f.ask(release, 1, 20));
    f.play_buffer();
    CHECK(f.ask(press, 1, 3));
    f.play(256);
    CHECK(f.status(0).playing == 1);
    CHECK(f.ask(release, 1));
    f.play(256);
    CHECK(f.status(0).playing == -1);
  }
  SECTION("a release that ends nothing leaves the others")
  {
    CHECK(f.ask(start, 3, 3));
    fill(room - 1);
    CHECK(f.ask(release, 1, 20));
    f.play(256);
    CHECK(f.status(0).playing == 3);
  }
}

TEST_CASE("launcher: a lane stopped without room, then launched", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(4000), 4000, 1);
  f.add(0, 2, 2, looped(4000), 4000, 1);
  f.start();
  f.press(1);
  f.play(256);
  for(std::size_t i = 0; i < ossia::launcher::max_requests; i++)
    f.stop_lane(1);
  f.stop_lane(0, 10);
  const double r = GENERATE(0., 1.);
  f.scene(2, r, 30);
  f.play_buffer();
  f.play_buffer();
  CHECK(f.status(0).playing == (r > 0. ? -1 : 2));
  f.play(1100);
  CHECK(f.status(0).playing == 2);
}

TEST_CASE("launcher: a clip that stops at the end of its pass", "[launcher]")
{
  // The rate that was chosen before is still there, and must not count
  const double hidden = GENERATE(0., 1., 8.);
  auto ptr = make();
  auto& f = *ptr;
  auto& a = f.add(0, 1, 1, looped(400));
  a.launch.at_clip_end = true;
  a.launch.rate = hidden;

  SECTION("a toggle")
  {
    a.launch.mode = launch_mode::toggle;
    f.start();
    f.press(1, 10);
    f.play_to(576);
    f.press(1, 4);
    f.play_to(640);
    CHECK(f.status(0).playing == 1);
    CHECK(f.status(0).waits == lane_status::stop);
    CHECK(f.status(0).wait == 170 * flicks);
    f.play_to(1600);
    CHECK(f.status(0).playing == -1);
    CHECK(f.heard().back().sample < 810);
    CHECK(f.heard().back().sample >= 710);
  }
  SECTION("a toggle, taken back")
  {
    a.launch.mode = launch_mode::toggle;
    f.start();
    f.press(1, 10);
    f.play_to(576);
    f.press(1, 4);
    f.play_buffer();
    f.press(1, 4);
    f.play_to(1600);
    CHECK(f.status(0).playing == 1);
  }
  SECTION("a gate")
  {
    a.launch.mode = launch_mode::gate;
    f.start();
    f.press(1, 10);
    f.play_to(576);
    f.ask(launcher_request::release, 1, 4);
    f.play_to(768);
    CHECK(f.status(0).playing == 1);
    f.play_to(1600);
    CHECK(f.status(0).playing == -1);
    CHECK(f.heard().back().sample < 810);
  }
  SECTION("asked to stop at once, it does")
  {
    f.start();
    f.press(1, 10);
    f.play_to(576);
    f.ask(launcher_request::stop, 1, 4, 0.);
    f.play_buffer();
    CHECK(f.status(0).playing == -1);
  }
  SECTION("without an end, at once")
  {
    a.launch.mode = launch_mode::gate;
    a.settings = {.end = clip_end_mode::stop};
    f.start();
    f.press(1, 10);
    f.play_to(576);
    f.ask(launcher_request::release, 1, 4);
    f.play_buffer();
    CHECK(f.status(0).playing == -1);
  }
}

TEST_CASE("launcher: a clip that is launched again, with legato", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& a = f.add(0, 1, 1, looped(400));
  a.launch.legato = true;
  a.launch.mode = launch_mode::retrigger;
  a.launch.rate = GENERATE(0., 8.);
  f.start();
  f.press(1);
  f.play_to(640);

  SECTION("by a press")
  {
    f.press(1, 5);
    f.play_buffer();
    f.play_buffer();
    CHECK(f.status(0).playing == 1);
    CHECK(f.status(0).position == (a.launch.rate > 0. ? 768 - 750 : 768 - 645) * flicks);
  }
  SECTION("by its scene, it goes on")
  {
    f.scene(1);
    f.play_buffer();
    CHECK(f.status(0).position == 304 * flicks);
  }
}

TEST_CASE("launcher: what comes in or out of the clips is handed over in each buffer", "[launcher]")
{
  const auto handed
      = GENERATE(&ossia::launcher::clip_inputs, &ossia::launcher::clip_outputs);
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

  auto& node = f.launcher.get()->*handed;
  node = in;
  f.play(4 * bs);
  CHECK(std::ranges::count(f.out->samples, 1.) == 4 * bs);

  node = {};
  f.play(4 * bs);
  CHECK(std::ranges::count(f.out->samples, 1.) == 4 * bs);
}

TEST_CASE("launcher: the level of the fades follows a stop", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& c = add_constant(
      f, 1, 1, {.length = at(40000), .fade_in = at(200), .fade_out = at(200), .gain = 0.5});
  auto level = std::make_shared<nodes::fade_level_node>();
  auto sink = std::make_shared<level_sink>();
  f.g.add_node(level);
  f.g.add_node(sink);
  f.root->add_time_process(std::make_shared<node_process>(sink));
  f.connect(&level->level_out, &sink->in, level, sink);
  c.player->fade_level = level;
  f.start();
  f.press(1);
  f.play_to(640);
  f.ask(launcher_request::stop, 1, 0);
  f.play_to(1280);

  REQUIRE(sink->values.size() > 12);
  CHECK(std::ranges::count(sink->values, 1.f, &std::pair<int64_t, float>::second) >= 6);
  CHECK(sink->values.back().second == Catch::Approx(0.).margin(1e-5));
  CHECK(sink->values.back().first < 1000);
  for(const auto& [sample, value] : sink->values)
  {
    CAPTURE(sample);
    const auto next = (sample / bs + 1) * bs;
    CHECK(value == Catch::Approx(f.out->samples[next] / 0.5).margin(0.01));
  }
}

TEST_CASE("launcher: a clip whose condition is false does not start", "[launcher][condition]")
{
  surface s;
  auto ptr = make();
  auto& f = *ptr;
  for(int i = 1; i <= 3; i++)
    f.add(0, i, i, looped(100), 100, 100);
  f.add(1, 2, 4, looped(100), 100, 100);
  auto clip = [&](int i) -> launcher_clip& { return f.clips[i - 1].second; };
  const auto ends = [&](int i) -> clip_ends& {
    auto& e = clip(i).ends;
    if(!e)
      e = std::make_shared<clip_ends>();
    return *e;
  };
  ends(2).start->set_expression(s.above(s.pad));
  auto played = [&](int64_t from = 0) {
    std::vector<int> res;
    for(auto& h : f.heard(from))
      res.push_back(int(h.value));
    return res;
  };

  SECTION("a launch does nothing")
  {
    f.start();
    f.press(1, 0);
    f.play_to(128);
    f.press(2, 0);
    f.play_to(256);
    CHECK(played() == std::vector{1, 1, 1});
    CHECK(f.status(0).playing == 1);
    CHECK(f.status(0).waits == lane_status::nothing);

    s.pad.push_value(1);
    f.press(2, 0);
    f.play_to(320);
    CHECK(f.status(0).playing == 2);
    // It is only asked as it starts
    s.pad.push_value(0);
    f.play_to(640);
    CHECK(f.status(0).playing == 2);
  }
  SECTION("the condition is the one of when it starts")
  {
    clip(2).launch.rate = 1.;
    f.start();
    s.pad.push_value(1);
    f.play_to(128);
    f.press(2, 0);
    f.play_to(192);
    CHECK(f.status(0).waits == lane_status::start);
    s.pad.push_value(0);
    f.play_to(1280);
    CHECK(f.heard().empty());
    CHECK(f.status(0).waits == lane_status::nothing);
  }
  SECTION("in a scene, as if it was not there")
  {
    f.start();
    f.press(1, 0);
    f.play_to(128);
    f.scene(2);
    f.play_to(256);
    CHECK(f.status(0).playing == -1);
    CHECK(f.status(1).playing == 4);
  }
  SECTION("nothing follows then")
  {
    const auto follow = GENERATE(follow_kind::next, follow_kind::clip);
    for(int i = 1; i <= 3; i++)
      clip(i).launch.follow = follow;
    clip(1).launch.follow_clip = 2;
    f.start();
    f.press(1, 0);
    f.play_to(384);
    CHECK(played() == std::vector{1});
    CHECK(f.status(0).playing == -1);
  }
  SECTION("a clip that follows itself ends")
  {
    clip(2).launch.follow = follow_kind::clip;
    clip(2).launch.follow_clip = 2;
    s.pad.push_value(1);
    f.start();
    f.press(2, 0);
    f.play_to(256);
    CHECK(played() == std::vector{2, 2, 2});
    s.pad.push_value(0);
    f.play_to(512);
    CHECK(played() == std::vector{2, 2, 2});
    CHECK(f.status(0).playing == -1);
  }
  SECTION("what follows waits for the condition at the end of a loop")
  {
    ends(1).end->set_expression(s.above(s.other));
    clip(1).launch.follow = follow_kind::clip;
    clip(1).launch.follow_clip = 3;
    f.start();
    f.press(1, 0);
    f.play_to(256);
    CHECK(played() == std::vector{1, 1, 1});
    s.other.push_value(1);
    f.play_to(512);
    CHECK(played() == std::vector{1, 1, 1, 3, 3, 3});
  }
  SECTION("the condition at the end of a clip that does not loop")
  {
    ends(1).end->set_expression(s.above(s.other));
    clip(1).settings = once(100);
    clip(1).launch.follow = follow_kind::clip;
    clip(1).launch.follow_clip = 3;
    const bool goes = GENERATE(false, true);
    s.other.push_value(goes);
    f.start();
    f.press(1, 0);
    f.play_to(256);
    CHECK(played() == (goes ? std::vector{1, 3, 3} : std::vector{1}));
    CHECK(f.status(0).playing == (goes ? 3 : -1));
  }
  SECTION("nothing waits forever at the end of a clip")
  {
    clip(2).launch.at_clip_end = true;
    f.start();
    f.press(1, 0);
    f.play_to(64);
    f.press(2, 0);
    f.play_to(256);
    CHECK(played() == std::vector{1, 1, 1});
    CHECK(f.status(0).waits == lane_status::nothing);
  }
}

TEST_CASE("launcher: the conditions decide what is sent", "[launcher][condition][states]")
{
  surface s;
  auto& level = *net::create_node(s.dev, "/level").create_parameter(val_type::FLOAT);
  std::vector<float> got;
  level.add_callback([&](const ossia::value& v) { got.push_back(v.get<float>()); });
  auto ptr = make();
  auto& f = *ptr;
  const bool loops = GENERATE(false, true);
  auto& c = f.add(0, 1, 1, loops ? looped(100) : once(100), 100, 100);
  for(int i : {0, 1})
  {
    ossia::state st;
    st.add(message{{level}, float(i + 1)});
    auto n = std::make_shared<nodes::state_writer>(st);
    f.g.add_node(n);
    (i ? c.player->end_event() : c.player->start_event())
        ->add_time_process(std::make_shared<node_process>(n));
  }
  c.ends = std::make_shared<clip_ends>();
  c.ends->start->set_expression(s.above(s.pad));
  c.ends->end->set_expression(s.above(s.other));
  const int on_start = GENERATE(0, 1);
  const int on_end = GENERATE(0, 1);
  CAPTURE(loops, on_start, on_end);
  s.pad.push_value(on_start);
  s.other.push_value(on_end);

  f.start();
  f.press(1, 0);
  f.play_to(64);
  s.pad.push_value(0);
  f.play_to(320);
  f.ask(launcher_request::stop, 1, 0);
  f.play_to(448);
  using floats = std::vector<float>;
  CHECK(got == (!on_start ? floats{} : on_end ? floats{1.f, 2.f} : floats{1.f}));
  CHECK(f.status(0).playing == -1);
}

namespace
{
//! A clip which is launched at 80, and the same box in a scenario, for 130.
struct launch_and_box : surface
{
  using sent = hits;
  std::unique_ptr<fixture> f = make();
  std::shared_ptr<ossia::scenario> scenario = std::make_shared<ossia::scenario>();
  std::vector<std::shared_ptr<time_sync>> syncs;
  std::shared_ptr<time_interval> before, content;
  std::shared_ptr<clip_ends> ends = std::make_shared<clip_ends>();
  sent box, launched;
  launcher_clip* clip{};

  std::shared_ptr<nodes::state_writer> writer(sent& to, const std::string& name, float v)
  {
    auto& p = *net::create_node(dev, name).create_parameter(val_type::FLOAT);
    p.add_callback([this, &to](const ossia::value& v) {
      to.push_back({int64_t(f->out->samples.size()), v.get<float>()});
    });
    ossia::state st;
    st.add(message{{p}, v});
    auto n = std::make_shared<nodes::state_writer>(st);
    f->g.add_node(n);
    return n;
  }

  launch_and_box()
  {
    f->root->add_time_process(scenario);
    f->g.add_node(scenario->node);
    const auto sync = [&](const std::string& name, float v) {
      auto s = std::make_shared<time_sync>();
      auto ev = *s->emplace(s->get_time_events().begin(), {}, {});
      ev->add_time_process(std::make_shared<node_process>(writer(box, name, v)));
      scenario->add_time_sync(s);
      syncs.push_back(s);
      return ev.get();
    };
    const auto interval = [&](time_event& a, time_event& b, double length) {
      auto itv = time_interval::create({}, a, b, at(length), at(length), at(length));
      scenario->add_time_interval(itv);
      f->g.add_node(itv->node);
      return itv;
    };
    auto& first = *scenario->get_start_time_sync();
    first.emplace(first.get_time_events().begin(), {}, {});
    const auto start = sync("/box_start", 1.f);
    const auto end = sync("/box_end", 2.f);
    before = interval(*first.get_time_events().front(), *start, 80);
    content = interval(*start, *end, 130);

    clip = &f->add(0, 1, 1, once(130), 130, 10);
    clip->player->start_event()->add_time_process(
        std::make_shared<node_process>(writer(launched, "/clip_start", 1.f)));
    clip->player->end_event()->add_time_process(
        std::make_shared<node_process>(writer(launched, "/clip_end", 2.f)));
    clip->ends = ends;
  }

  static expression_ptr never() { return expressions::make_expression_false(); }
  void start_trigger()
  {
    before->set_max_duration(Infinite);
    each(0, [](time_sync& s) { s.set_expression(never()); });
  }
  void end_trigger(double min, double max)
  {
    const auto until = max > 0 ? at(max) : ossia::time_value{Infinite};
    content->set_min_duration(at(min));
    content->set_max_duration(until);
    clip->settings.min_length = at(min);
    clip->settings.max_length = until;
    each(1, [](time_sync& s) { s.set_expression(never()); });
  }
  void each(int end, auto fun)
  {
    fun(*syncs[end]);
    fun(end ? *ends->end_sync : *ends->start_sync);
  }
  void fire(int end)
  {
    each(end, [](time_sync& s) { s.start_trigger_request(); });
  }
  void launch()
  {
    f->start();
    f->play_to(64);
    f->press(1, 16);
  }
};
}

TEST_CASE("launcher: a trigger at the start is the one of a scenario", "[launcher][trigger]")
{
  auto ptr = std::make_unique<launch_and_box>();
  auto& b = *ptr;
  auto& f = *b.f;
  b.start_trigger();

  SECTION("a launch waits for it")
  {
    const int when = GENERATE(128, 192, 320);
    const bool latched = GENERATE(false, true);
    CAPTURE(when, latched);
    b.each(0, [&](time_sync& s) { s.set_trigger_latched(latched); });
    b.launch();
    f.play_to(when);
    CHECK(f.status(0).waits == lane_status::start);
    CHECK(f.status(0).waiting == 1);
    CHECK(f.status(0).playing == -1);
    b.fire(0);
    f.play_to(640);
    CHECK(b.launched == b.box);
    REQUIRE(b.launched.size() == 2);
    CHECK(f.status(0).waits == lane_status::nothing);
  }
  SECTION("on an expression")
  {
    b.each(0, [&](time_sync& s) { s.set_expression(b.above(b.pad)); });
    b.launch();
    f.play_to(256);
    CHECK(b.launched.empty());
    b.pad.push_value(1);
    f.play_to(640);
    CHECK(b.launched == b.box);
    CHECK(b.launched.size() == 2);
    // From its beginning
    CHECK(f.heard().front() == hit{320, 1.});
  }
  SECTION("then its condition")
  {
    const int on = GENERATE(0, 1);
    b.syncs[0]->get_time_events().front()->set_expression(b.above(b.pad));
    b.ends->start->set_expression(b.above(b.pad));
    b.launch();
    f.play_to(192);
    b.pad.push_value(on);
    b.fire(0);
    f.play_to(256);
    b.pad.push_value(1 - on);
    b.fire(0);
    f.play_to(640);
    CHECK(b.launched == b.box);
    CHECK(b.launched.size() == (on ? 2 : 0));
    CHECK(f.status(0).playing == -1);
    CHECK(f.status(0).waits == lane_status::nothing);
  }
  SECTION("quantized")
  {
    b.each(0, [](time_sync& s) { s.set_sync_rate(4.); });
    b.launch();
    f.play_to(128);
    b.fire(0);
    f.play_to(640);
    CHECK(b.launched == b.box);
    CHECK(f.heard().front() == hit{250, 1.});
  }
  SECTION("after the quantization of the launch")
  {
    b.clip->launch.rate = 4.;
    b.launch();
    f.play_to(128);
    b.ends->start_sync->start_trigger_request();
    f.play_to(320);
    CHECK(f.heard().empty());
    CHECK(f.status(0).waits == lane_status::start);
    b.ends->start_sync->start_trigger_request();
    f.play_to(640);
    CHECK(f.heard().front() == hit{384, 1.});
  }
  SECTION("a launch which is taken back")
  {
    b.launch();
    f.play_to(128);
    f.stop_lane(0, 0);
    f.play_to(192);
    CHECK(f.status(0).waits == lane_status::nothing);
    CHECK_FALSE(b.ends->start_sync->is_evaluating());
    b.ends->start_sync->start_trigger_request();
    f.play_to(640);
    CHECK(b.launched.empty());
  }
  SECTION("what plays goes on until it comes")
  {
    f.add(0, 2, 2, looped(100), 100, 100);
    f.start();
    f.press(2, 0);
    f.play_to(64);
    f.press(1, 0);
    f.play_to(256);
    CHECK(f.heard() == hits{{0, 2.}, {100, 2.}, {200, 2.}});
    CHECK(f.status(0).playing == 2);
    CHECK(f.status(0).waiting == 1);
    b.ends->start_sync->start_trigger_request();
    f.play_to(400);
    CHECK(f.status(0).playing == 1);
    CHECK(f.heard(301).front() == hit{320, 1.});
  }
  SECTION("what is launched instead takes its place")
  {
    f.add(0, 2, 2, looped(100), 100, 100);
    b.launch();
    f.play_to(128);
    f.press(2, 0);
    f.play_to(192);
    CHECK(f.status(0).playing == 2);
    b.ends->start_sync->start_trigger_request();
    f.play_to(640);
    CHECK(b.launched.empty());
  }
}

TEST_CASE("launcher: a trigger at the end is the one of a scenario", "[launcher][trigger]")
{
  auto ptr = std::make_unique<launch_and_box>();
  auto& b = *ptr;
  auto& f = *b.f;
  const std::pair<double, double> bounds
      = GENERATE(std::pair{0., 0.}, std::pair{60., 0.}, std::pair{0., 200.},
                 std::pair{70., 200.}, std::pair{130., 130.});
  const bool loops = GENERATE(false, true);
  CAPTURE(bounds.first, bounds.second, loops);
  b.end_trigger(bounds.first, bounds.second);
  if(loops)
    b.clip->settings.end = clip_end_mode::loop;

  SECTION("not asked for")
  {
    b.launch();
    f.play_to(960);
    CHECK(b.launched == b.box);
    CHECK((f.status(0).playing == 1) == (bounds.second == 0));
  }
  SECTION("asked for")
  {
    const int when = GENERATE(128, 192, 256, 320);
    const bool latched = GENERATE(false, true);
    CAPTURE(when, latched);
    b.each(1, [&](time_sync& s) { s.set_trigger_latched(latched); });
    b.launch();
    f.play_to(when);
    b.fire(1);
    f.play_to(960);
    CHECK(b.launched == b.box);
  }
  SECTION("quantized")
  {
    b.each(1, [](time_sync& s) { s.set_sync_rate(4.); });
    b.launch();
    f.play_to(192);
    b.fire(1);
    f.play_to(960);
    CHECK(b.launched == b.box);
  }
  SECTION("what follows happens there")
  {
    f.add(0, 2, 2, looped(100), 100, 100);
    b.clip->launch.follow = follow_kind::next;
    b.clip->launch.follow_loops = 3;
    const int on = GENERATE(0, 1);
    b.other.push_value(on);
    b.syncs[1]->get_time_events().front()->set_expression(b.above(b.other));
    b.ends->end->set_expression(b.above(b.other));
    b.launch();
    f.play_to(256);
    b.fire(1);
    f.play_to(960);
    CHECK(b.launched == b.box);
    CHECK(f.status(0).playing == (on ? 2 : -1));
    if(on)
    {
      REQUIRE(b.launched.size() == 2);
      const auto heard = f.heard();
      const auto next = ossia::find_if(heard, [](auto& h) { return h.value == 2.; });
      REQUIRE(next != heard.end());
      // At the end of the buffer where it fires, but at its maximum on its sample
      CHECK(next->sample == (bounds.second > 0 ? 80 + bounds.second : 320));
    }
  }
  SECTION("stopped before")
  {
    b.launch();
    f.play_to(128);
    f.stop_lane(0, 0);
    f.play_to(192);
    CHECK(f.status(0).playing == -1);
    CHECK_FALSE(b.ends->end_sync->is_evaluating());
  }
}

TEST_CASE("launcher: a trigger is asked once in a buffer played in parts", "[launcher][trigger]")
{
  using namespace played_in_parts;
  const int end = GENERATE(0, 1);
  const double rate = GENERATE(0., 4.);
  const std::size_t yes = rate > 0. ? GENERATE(2, 100) : GENERATE(1, 2, 3, 100);
  CAPTURE(end, rate, yes);
  auto ptr = std::make_unique<launch_and_box>();
  auto& b = *ptr;
  auto& f = *b.f;
  if(end)
    b.end_trigger(60., 0.);
  else
    b.start_trigger();
  std::vector<int64_t> box, clip;
  const auto now = [&] { return int64_t(f.out->samples.size()); };
  const auto listen = [&](time_sync& s, std::vector<int64_t>& at) {
    s.set_expression(expressions::make_expression_generic<asked>(now, at, yes));
    s.set_sync_rate(rate);
  };
  listen(*b.syncs[end], box);
  listen(end ? *b.ends->end_sync : *b.ends->start_sync, clip);
  holder parts{f.g, *f.root, at(bs), 15, {b.scenario, f.launcher}};

  f.start();
  parts.cut();
  f.play_to(64);
  f.press(1, 16);
  f.play_to(960);
  CAPTURE(box, clip);
  // A quantized one is looked at before and after what a part plays
  CHECK(times_in_a_buffer(box) <= (rate > 0. ? 2 : 1));
  CHECK(clip == box);
  CHECK(b.launched == b.box);
  CHECK(b.box.size() == (yes < 100 ? 2 : end));
}

TEST_CASE("launcher: edits do not move the end of a clip with a trigger", "[launcher][trigger]")
{
  auto ptr = std::make_unique<launch_and_box>();
  auto& b = *ptr;
  auto& f = *b.f;
  b.end_trigger(100., 200.);
  if(GENERATE(false, true))
    b.clip->settings.end = clip_end_mode::loop;
  const bool since_start = GENERATE(false, true);
  const bool fires = GENERATE(false, true);
  CAPTURE(since_start, fires);
  const auto ends = b.clip->ends;
  if(!since_start)
    b.clip->ends = nullptr;
  b.launch();
  for(int edit = 0; edit < 3; edit++)
  {
    f.play(64);
    b.clip->ends = ends;
    f.publish();
  }
  if(fires)
    b.fire(1);
  f.play_to(960);
  CHECK(b.launched == b.box);
}

TEST_CASE("launcher: the end asked for before the launch", "[launcher][trigger]")
{
  auto ptr = std::make_unique<launch_and_box>();
  auto& b = *ptr;
  auto& f = *b.f;
  b.end_trigger(100., 0.);
  b.clip->settings.end = clip_end_mode::loop;
  const bool latched = GENERATE(false, true);
  const int when = GENERATE(0, 64, 128);
  CAPTURE(latched, when);
  b.each(1, [&](time_sync& s) { s.set_trigger_latched(latched); });
  f.start();
  f.play_to(std::min(when, 64));
  if(when <= 64)
    b.fire(1);
  f.play_to(64);
  f.press(1, 16);
  if(when > 64)
  {
    f.play_to(when);
    b.fire(1);
  }
  f.play_to(960);
  CHECK(b.launched == b.box);
  CHECK(b.box.size() == (latched ? 2 : 1));
}

TEST_CASE("launcher: a scene whose clip is refused when its trigger comes", "[launcher][condition]")
{
  surface s;
  auto ptr = make();
  auto& f = *ptr;
  f.add(0, 1, 1, looped(100), 100, 100);
  auto& c = f.add(0, 2, 2, looped(100), 100, 100);
  c.ends = std::make_shared<clip_ends>();
  c.ends->start->set_expression(s.above(s.pad));
  c.ends->start_sync->set_expression(expressions::make_expression_false());
  const bool scene = GENERATE(false, true);
  const bool edited = GENERATE(false, true);
  CAPTURE(scene, edited);

  f.start();
  f.press(1, 0);
  f.play_to(128);
  if(scene)
    f.scene(2);
  else
    f.press(2, 0);
  f.play_to(256);
  CHECK(f.status(0).playing == 1);
  if(edited)
    f.publish();
  c.ends->start_sync->start_trigger_request();
  f.play_to(640);
  CHECK(f.status(0).playing == (scene ? -1 : 1));
  CHECK(f.status(0).waits == lane_status::nothing);
}

TEST_CASE("launcher: a gate released while another clip waits", "[launcher]")
{
  surface s;
  auto ptr = make();
  auto& f = *ptr;
  auto& a = f.add(0, 1, 1, looped(100), 100, 100);
  a.launch.mode = launch_mode::gate;
  auto& b = f.add(0, 2, 2, looped(100), 100, 100);
  f.default_rate = 1.;
  const bool released_first = GENERATE(false, true);
  const bool edited = GENERATE(false, true);
  CAPTURE(released_first, edited);

  const auto last_of = [&](double v) {
    int64_t res = -1;
    for(auto& h : f.heard())
      if(h.value == v)
        res = h.sample;
    return res;
  };
  const auto ask = [&] {
    f.ask(launcher_request::start, 1, 0, 0.);
    f.play_to(256);
    if(released_first)
      f.ask(launcher_request::release, 1, 0);
    f.press(2, 0);
    f.play(64);
    if(!released_first)
      f.ask(launcher_request::release, 1, 0);
    f.play(64);
    if(edited)
      f.publish();
  };

  SECTION("which has a trigger at its start")
  {
    a.launch.rate = 1.;
    b.ends = std::make_shared<clip_ends>();
    b.ends->start_sync->set_expression(expressions::make_expression_false());
    f.start();
    ask();
    CHECK(f.status(0).waiting == 2);
    f.play_to(2560);
    CHECK(last_of(1.) == 900);
    CHECK(f.status(0).playing == -1);
    CHECK(f.status(0).waits == lane_status::start);
    b.ends->start_sync->start_trigger_request();
    f.play(128);
    CHECK(f.status(0).playing == 2);
  }
  SECTION("which waits longer")
  {
    a.launch.rate = 1.;
    b.launch.rate = 0.5;
    f.start();
    ask();
    f.play_to(2560);
    CHECK(last_of(1.) == 900);
    CHECK(f.heard(1000).front() == hit{2000, 2.});
  }
  SECTION("which waits for its end")
  {
    a.launch.rate = 1.;
    a.settings = looped(2300);
    b.launch.at_clip_end = true;
    f.start();
    ask();
    f.play_to(2560);
    CHECK(last_of(1.) == 900);
    CHECK(f.heard(901).front() == hit{1000, 2.});
  }
  SECTION("at the end of its loop")
  {
    a.launch.at_clip_end = true;
    b.launch.rate = 1.;
    f.start();
    ask();
    f.play_to(1280);
    CHECK(last_of(1.) == (released_first ? 200 : 300));
    CHECK(f.heard(301).front() == hit{1000, 2.});
  }
  SECTION("which is taken back")
  {
    a.launch.rate = 1.;
    b.launch.rate = 0.5;
    b.launch.mode = launch_mode::toggle;
    f.start();
    ask();
    f.press(2, 0);
    f.play(64);
    CHECK(f.status(0).waits == lane_status::stop);
    f.play_to(2560);
    CHECK(last_of(1.) == 900);
    CHECK(last_of(2.) == -1);
  }
  SECTION("whose condition is false")
  {
    a.launch.rate = 0.5;
    b.launch.rate = 1.;
    b.ends = std::make_shared<clip_ends>();
    b.ends->start->set_expression(s.above(s.pad));
    f.start();
    ask();
    f.play_to(2560);
    CHECK(last_of(1.) == 1900);
    CHECK(last_of(2.) == -1);
  }
  SECTION("held again")
  {
    a.launch.rate = 1.;
    b.launch.rate = 0.5;
    f.start();
    ask();
    f.press(1, 0);
    f.play_to(2560);
    CHECK(last_of(1.) == 2500);
    CHECK(last_of(2.) == -1);
  }
}

TEST_CASE("launcher: a stop goes on with the fade that has begun", "[launcher]")
{
  auto ptr = make();
  auto& f = *ptr;
  auto& c = f.add(0, 1, 1, once(480), 960, 1);
  c.settings.fade_out = at(GENERATE(96, 480));
  c.settings.fade_out_power = GENERATE(1., 2.);
  c.settings.fade_out_left = at(GENERATE(0, 50));
  c.settings.fade_in = at(GENERATE(0, 460));
  const int stop = GENERATE(400, 432, 470);
  CAPTURE(
      c.settings.fade_out.impl / flicks, c.settings.fade_out_power,
      c.settings.fade_out_left.impl / flicks, c.settings.fade_in.impl / flicks, stop);
  nodes::interval::envelope_t whole{
      .length = c.settings.length.impl,
      .fade_in = c.settings.fade_in.impl,
      .fade_out = c.settings.fade_out.impl,
      .fade_out_left = c.settings.fade_out_left.impl,
      .fade_out_power = c.settings.fade_out_power};
  f.start();
  f.press(1, 0);
  f.play_to(stop);
  f.stop_lane(0, stop % bs);
  f.play_to(640);
  for(int i = 0; i < 480; i++)
  {
    CAPTURE(i);
    REQUIRE(f.out->samples[i] == Catch::Approx(whole.at(at(i).impl)).margin(1e-6));
  }
  for(int i = 480; i < 600; i++)
    REQUIRE(f.out->samples[i] == 0.);
}
