// A bypassed node gives its input exactly, for each type of port, and the
// switch in either direction neither jumps, leaves a note held nor makes the
// node forget anything.

#include <ossia/detail/config.hpp>

#include <ossia/dataflow/bypass.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_static.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#if defined(OSSIA_PROTOCOL_MIDI)
#include <ossia/network/base/protocol.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/protocols/midi/midi_stream.hpp>

#include <libremidi/libremidi.hpp>
#endif
#include <libremidi/message.hpp>

#include "include_catch.hpp"

#include <cmath>
#include <functional>
#include <numbers>

using namespace ossia;

namespace
{
constexpr int rate = 48000;
constexpr int fade_frames = 480;

using ump_list = std::vector<libremidi::ump>;

libremidi::ump note(bool on, int pitch, int64_t ts)
{
  libremidi::ump m;
  m.data[0] = (2u << 28) | ((on ? 0x9u : 0x8u) << 20) | (uint32_t(pitch) << 8) | 100u;
  m.timestamp = ts;
  return m;
}

// What the test hands it, in ports of every type.
struct source_node final : graph_node
{
  audio_outlet* audio = new audio_outlet;
  midi_outlet* midi = new midi_outlet;
  value_outlet* value = new value_outlet;
  audio_outlet* side = new audio_outlet;
  int channels{2};
  int64_t frame{};
  ump_list notes;
  std::vector<ossia::timed_value> values;

  source_node()
  {
    for(outlet* o : std::initializer_list<outlet*>{audio, midi, value, side})
      m_outlets.push_back(o);
  }
  std::string label() const noexcept override { return "source"; }

  static double sample(int c, int64_t i)
  {
    return (c + 1) * 0.25 * std::sin(2. * std::numbers::pi * 220. * double(i) / rate);
  }

  void run(const token_request& t, exec_state_facade e) noexcept override
  {
    const auto [start, n] = e.timings(t);
    for(audio_outlet* o : {audio, side})
    {
      o->data.set_channels(channels);
      for(int c = 0; c < channels; c++)
      {
        o->data.channel(c).resize(e.bufferSize());
        for(int64_t i = start; i < start + n; i++)
          o->data.channel(c)[i] = sample(c, frame + i - start);
      }
    }
    frame += n;
    midi->data.messages.assign(notes.begin(), notes.end());
    notes.clear();
    for(auto& v : values)
      value->data.write_value(v.value, v.timestamp);
    values.clear();
  }
};

// An effect: a one-second delay added to its inverted input, a transposer,
// and a synth, in one. It writes in its inputs.
struct effect_node final : graph_node
{
  audio_inlet* audio_in = new audio_inlet;
  midi_inlet* midi_in = new midi_inlet;
  value_inlet* value_in = new value_inlet;
  audio_inlet* side_in = new audio_inlet;
  audio_outlet* audio_out = new audio_outlet;
  midi_outlet* midi_out = new midi_outlet;
  value_outlet* value_out = new value_outlet;
  audio_outlet* other_out = new audio_outlet;

  int channels_out{2};
  int runs{};
  std::vector<double> memory;
  std::vector<ossia::value> given;
  midi_note_tracker playing;

  effect_node()
  {
    memory.reserve(rate * 4);
    for(inlet* i : std::initializer_list<inlet*>{audio_in, midi_in, value_in, side_in})
      m_inlets.push_back(i);
    for(outlet* o :
        std::initializer_list<outlet*>{audio_out, midi_out, value_out, other_out})
      m_outlets.push_back(o);
  }
  std::string label() const noexcept override { return "effect"; }
  void run(const token_request& t, exec_state_facade e) noexcept override
  {
    runs++;
    const auto [start, n] = e.timings(t);
    auto& in = audio_in->data;
    for(audio_outlet* o : {audio_out, other_out})
    {
      o->data.set_channels(channels_out);
      for(int c = 0; c < channels_out; c++)
      {
        o->data.channel(c).resize(e.bufferSize());
        for(int64_t i = start; i < start + n; i++)
          o->data.channel(c)[i]
              = c < int(in.channels()) && i < int64_t(in.channel(c).size())
                    ? -0.5 * in.channel(c)[i]
                    : 0.;
      }
    }
    if(in.channels() > 0)
      for(int64_t i = start; i < start + n; i++)
        memory.push_back(in.channel(0)[i]);
    for(auto& chan : in)
      for(auto& s : chan)
        s = 1000.;

    for(auto m : midi_in->data.messages)
    {
      playing.track(m);
      m.data[0] += 12u << 8;
      midi_out->data.messages.push_back(m);
    }
    for(auto& v : value_in->data.get_data())
    {
      given.push_back(v.value);
      value_out->data.write_value(ossia::convert<float>(v.value) + 1.f, v.timestamp);
    }
  }
};

struct sink_node final : graph_node
{
  audio_inlet* audio = new audio_inlet;
  midi_inlet* midi = new midi_inlet;
  value_inlet* value = new value_inlet;
  audio_inlet* side = new audio_inlet;

  std::vector<std::vector<double>> heard;
  std::vector<double> heard_side;
  std::vector<int> channels;
  std::vector<std::pair<int64_t, uint32_t>> messages;
  std::vector<std::pair<int64_t, ossia::value>> values;
  midi_note_tracker sounding;

  sink_node()
  {
    for(inlet* i : std::initializer_list<inlet*>{audio, midi, value, side})
      m_inlets.push_back(i);
    heard.resize(8);
  }
  std::string label() const noexcept override { return "sink"; }
  void run(const token_request& t, exec_state_facade e) noexcept override
  {
    const auto [start, n] = e.timings(t);
    channels.push_back(int(audio->data.channels()));
    for(std::size_t c = 0; c < heard.size(); c++)
      for(int64_t i = start; i < start + n; i++)
        heard[c].push_back(
            c < audio->data.channels() ? audio->data.channel(c)[i] : 0.);
    for(int64_t i = start; i < start + n; i++)
      heard_side.push_back(side->data.channels() ? side->data.channel(0)[i] : 0.);
    for(auto& m : midi->data.messages)
    {
      messages.emplace_back(m.timestamp, m.data[0]);
      sounding.track(m);
    }
    for(auto& v : value->data.get_data())
      values.emplace_back(v.timestamp, v.value);
  }
};

struct chain
{
  std::unique_ptr<tc_graph> graph = std::make_unique<tc_graph>();
  tc_graph& g = *graph;
  execution_state e;
  std::shared_ptr<source_node> src = std::make_shared<source_node>();
  std::shared_ptr<effect_node> fx = std::make_shared<effect_node>();
  std::shared_ptr<sink_node> sink = std::make_shared<sink_node>();
  int64_t date{};

  explicit chain(int buffer_size = 64, connection side = immediate_glutton_connection{})
  {
    e.sampleRate = rate;
    e.bufferSize = buffer_size;
    e.modelToSamplesRatio = 1.;
    e.samplesToModelRatio = 1.;
    for(node_ptr n : std::initializer_list<node_ptr>{src, fx, sink})
    {
      n->prepare(e);
      g.add_node(n);
    }
    connect(src->audio, fx->audio_in, src, fx);
    connect(src->midi, fx->midi_in, src, fx);
    connect(src->value, fx->value_in, src, fx);
    connect(src->side, fx->side_in, src, fx, side);
    connect(fx->audio_out, sink->audio, fx, sink);
    connect(fx->midi_out, sink->midi, fx, sink);
    connect(fx->value_out, sink->value, fx, sink);
    connect(fx->other_out, sink->side, fx, sink);
  }
  ~chain() { g.clear(); }

  void connect(
      outlet* o, inlet* i, node_ptr a, node_ptr b,
      connection c = immediate_glutton_connection{})
  {
    g.connect(g.allocate_edge(c, o, i, a, b));
  }

  void request(graph_node& n, int from, int to)
  {
    token_request tk;
    tk.prev_date = ossia::time_value{date + from};
    tk.date = ossia::time_value{date + to};
    tk.parent_duration = ossia::time_value{int64_t(1) << 40};
    tk.start_sample = from;
    tk.length_sample = to - from;
    n.request(tk);
  }

  void tick(int count = 1)
  {
    for(int k = 0; k < count; k++)
      tick_with([this] {
        for(graph_node* n : std::initializer_list<graph_node*>{src.get(), fx.get(), sink.get()})
          request(*n, 0, e.bufferSize);
      });
  }

  template <typename F>
  void tick_with(F f)
  {
    f();
    e.begin_tick();
    g.state(e);
    e.commit();
    date += e.bufferSize;
  }

  void bypass(bool b, int16_t port = 0)
  {
    auto buffers = std::make_unique<bypass_buffers>(8, e.bufferSize, 2);
    fx->set_bypass_buffers(buffers);
    fx->set_bypass(b, {port, port});
  }
};

double largest_step(const std::vector<double>& v, std::size_t from = 0)
{
  double m = 0.;
  for(std::size_t i = std::max<std::size_t>(from, 1); i < v.size(); i++)
    m = std::max(m, std::abs(v[i] - v[i - 1]));
  return m;
}

// The steepest step of the sine, and what one frame of the fade can add to it
double allowed_step(int channel, double wet_gain)
{
  const double amplitude = (channel + 1) * 0.25;
  return amplitude * (2. * std::numbers::pi * 220. / rate)
         + amplitude * (1. + std::abs(wet_gain)) / fade_frames + 1e-9;
}
}

TEST_CASE("A node bypassed before it plays gives its input at once", "[bypass]")
{
  chain c;
  c.bypass(true);
  REQUIRE(c.fx->state() == node_state::bypassed);
  c.tick(20);

  CHECK(c.fx->runs == 0);
  for(int ch = 0; ch < 2; ch++)
    for(int i = 0; i < 64 * 20; i++)
      REQUIRE(c.sink->heard[ch][i] == source_node::sample(ch, i));
  for(double s : c.sink->heard_side)
    REQUIRE(s == 0.);
}

TEST_CASE("The number of channels is that of the input", "[bypass]")
{
  for(int channels : {1, 2, 6})
  {
    INFO(channels << " channels");
    chain c;
    c.src->channels = channels;
    c.tick(4);
    c.bypass(true);
    c.tick(20);
    CHECK(c.sink->channels.back() == channels);
    for(int ch = 0; ch < channels; ch++)
      for(int i = 64 * 14; i < 64 * 24; i++)
        REQUIRE(c.sink->heard[ch][i] == source_node::sample(ch, i));
  }
}

TEST_CASE("The sound never jumps when the bypass is switched", "[bypass]")
{
  for(int buffer : {16, 64, 480, 1024})
  {
    INFO("buffers of " << buffer);
    chain c{buffer};
    const int many = 2000 / buffer + 2;
    c.tick(many);
    c.bypass(true);
    c.tick(many);
    const int total = c.sink->heard[0].size();
    for(int i = many * buffer + fade_frames; i < total; i++)
      REQUIRE(c.sink->heard[0][i] == source_node::sample(0, i));

    c.bypass(false);
    c.tick(many);
    for(int i = total + fade_frames; i < int(c.sink->heard[0].size()); i++)
      REQUIRE(c.sink->heard[0][i] == -0.5 * source_node::sample(0, i));

    for(int ch = 0; ch < 2; ch++)
      CHECK(largest_step(c.sink->heard[ch]) <= allowed_step(ch, -0.5));
    CHECK(largest_step(c.sink->heard_side) <= allowed_step(0, -0.5));
  }
}

TEST_CASE("The fade is that of its frames, across buffers", "[bypass]")
{
  chain c{64};
  c.tick(2);
  c.bypass(true);
  c.tick(10);
  for(int k = 0; k < fade_frames; k++)
  {
    const double dry = double(k + 1) / fade_frames;
    const double in = source_node::sample(0, 128 + k);
    REQUIRE(
        c.sink->heard[0][128 + k]
        == Catch::Approx(in * dry - 0.5 * in * (1. - dry)).margin(1e-12));
  }
  // It ran for the fade, and not after: 480 frames are 7.5 buffers.
  CHECK(c.fx->runs == 2 + 8);
}

TEST_CASE("A fade can be turned back midway", "[bypass]")
{
  chain c{64};
  c.tick(10);
  c.bypass(true);
  c.tick(3);
  c.bypass(false);
  c.tick(1);
  c.bypass(true);
  c.tick(2);
  c.bypass(false);
  c.tick(20);
  CHECK(largest_step(c.sink->heard[0]) <= allowed_step(0, -0.5));
  // 3 buffers one way, 1 back, 2 again, and so 4 to return.
  for(int i = 64 * 20; i < 64 * 36; i++)
    REQUIRE(c.sink->heard[0][i] == -0.5 * source_node::sample(0, i));
  CHECK_FALSE(c.fx->bypass_state().engaged);
}

TEST_CASE("Only the frames the node is asked to play are passed", "[bypass]")
{
  chain c{64};
  c.bypass(true);
  c.tick_with([&] {
    c.request(*c.src, 0, 64);
    c.request(*c.fx, 10, 20);
    c.request(*c.fx, 30, 40);
    c.request(*c.sink, 0, 64);
  });
  for(int i = 0; i < 64; i++)
  {
    const bool in = (i >= 10 && i < 20) || (i >= 30 && i < 40);
    REQUIRE(c.sink->heard[0][i] == (in ? source_node::sample(0, i) : 0.));
  }
}

TEST_CASE("Messages keep their position in the buffer", "[bypass][midi]")
{
  chain c{64};
  c.bypass(true, 1);
  c.src->notes = {note(true, 60, 5), note(true, 64, 17), note(false, 60, 63)};
  c.tick();
  REQUIRE(c.sink->messages.size() == 3);
  CHECK(c.sink->messages[0] == std::pair{int64_t(5), note(true, 60, 0).data[0]});
  CHECK(c.sink->messages[1] == std::pair{int64_t(17), note(true, 64, 0).data[0]});
  CHECK(c.sink->messages[2] == std::pair{int64_t(63), note(false, 60, 0).data[0]});
}

TEST_CASE("No note starts where the node is not asked to play", "[bypass][midi]")
{
  chain c{64};
  c.bypass(true, 1);
  c.src->notes = {note(true, 72, 3)};
  c.tick();
  c.sink->messages.clear();
  // What ends where nothing plays does so on the last sample that was played
  c.src->notes
      = {note(true, 60, 5), note(false, 72, 6), note(true, 62, 12), note(true, 64, 25),
         note(false, 64, 27), note(false, 62, 28), note(true, 65, 35), note(false, 65, 50)};
  c.tick_with([&] {
    c.request(*c.src, 0, 64);
    c.request(*c.fx, 10, 20);
    c.request(*c.fx, 20, 20);
    c.request(*c.fx, 30, 40);
    c.request(*c.fx, 60, 60);
    c.request(*c.sink, 0, 64);
  });
  std::vector<std::pair<int64_t, int>> heard;
  for(auto& [t, m] : c.sink->messages)
    heard.emplace_back(t, int((m >> 16) & 0xF0) == 0x90 ? int((m >> 8) & 0x7F)
                                                        : -int((m >> 8) & 0x7F));
  CHECK(
      heard
      == std::vector<std::pair<int64_t, int>>{
          {10, -72}, {12, 62}, {19, -64}, {19, -62}, {35, 65}, {39, -65}});
  CHECK(c.sink->sounding.empty());
}

TEST_CASE("Values keep their position in the buffer", "[bypass][value]")
{
  chain c{64};
  c.tick();
  c.bypass(true, 2);
  c.src->values = {
      timed_value{ossia::value{0.5f}, 3}, timed_value{ossia::value{"text"}, 3},
      timed_value{ossia::value{ossia::make_vec(1.f, 2.f)}, 60}};
  c.tick();
  REQUIRE(c.sink->values.size() == 3);
  CHECK(c.sink->values[0] == std::pair{int64_t(3), ossia::value{0.5f}});
  CHECK(c.sink->values[1] == std::pair{int64_t(3), ossia::value{"text"}});
  CHECK(
      c.sink->values[2]
      == std::pair{int64_t(60), ossia::value{ossia::make_vec(1.f, 2.f)}});
}

TEST_CASE("A node that was bypassed gets the last value it was given", "[bypass][value]")
{
  chain c{64};
  c.tick();
  c.bypass(true);
  // The node still runs during the fade: it has this one
  c.fx->value_in->data.write_value(1.f, 0);
  c.tick(20);
  CHECK(c.fx->given == std::vector<ossia::value>{1.f});
  c.fx->given.clear();

  SECTION("from the interface")
  {
    c.fx->value_in->data.write_value(2.f, 0);
    c.tick();
    c.fx->value_in->data.write_value(3.f, 0);
  }
  SECTION("from a cable")
  {
    c.src->values = {
        timed_value{ossia::value{2.f}, 3}, timed_value{ossia::value{3.f}, 60}};
  }
  SECTION("then a trigger, which is not kept")
  {
    c.src->values = {
        timed_value{ossia::value{3.f}, 3}, timed_value{ossia::value{impulse{}}, 60}};
    c.tick();
    c.src->values = {timed_value{ossia::value{impulse{}}, 5}};
  }
  c.tick(3);
  // What makes room for a change of ports keeps it
  c.bypass(true);
  c.tick(3);
  CHECK(c.fx->given.empty());
  CHECK(c.sink->values.empty());

  c.bypass(false);
  c.src->values = {timed_value{ossia::value{4.f}, 10}};
  c.tick();
  CHECK(
      c.sink->values
      == std::vector<std::pair<int64_t, ossia::value>>{{0, 4.f}, {10, 5.f}});
  c.tick(20);
  CHECK(c.sink->values.size() == 2);
}

TEST_CASE("A value that goes through a bypassed node is not given to it later", "[bypass][value]")
{
  chain c{64};
  c.tick();
  c.bypass(true, 2);
  c.tick(20);
  c.src->values = {timed_value{ossia::value{2.f}, 3}};
  c.tick(5);
  CHECK(c.sink->values.size() == 1);
  c.bypass(false, 2);
  c.tick(5);
  CHECK(c.fx->given.empty());
}

TEST_CASE("No note is left held by a switch", "[bypass][midi]")
{
  // The MIDI goes through (1), or only the sound does and the notes play (0).
  for(int16_t port : {0, 1})
  {
    INFO("route " << port);
    chain c{64};
    c.src->notes = {note(true, 60, 0), note(true, 64, 0)};
    c.tick();
    REQUIRE(c.sink->sounding.count() == 2);
    REQUIRE(c.fx->playing.count() == 2);

    c.bypass(true, port);
    c.src->notes = {note(true, 67, 9)};
    c.tick();
    // The transposed notes stopped, for the effect as for what follows it;
    // the new one goes as is, or nowhere.
    CHECK(c.fx->playing.empty());
    CHECK(c.sink->sounding.count() == (port == 1 ? 1 : 0));
    // The end of the notes the effect knew of is not its to hear any more.
    c.src->notes = {note(false, 60, 0), note(false, 64, 0)};
    c.tick(20);

    c.bypass(false, port);
    c.tick();
    CHECK(c.sink->sounding.empty());
    c.src->notes = {note(true, 40, 0)};
    c.tick();
    CHECK(c.sink->sounding.count() == 1);
    c.src->notes = {note(false, 40, 0)};
    c.tick();
    CHECK(c.sink->sounding.empty());
    CHECK(c.fx->playing.empty());
  }
}

TEST_CASE("A process that stops in a buffer stops what goes through", "[bypass][midi]")
{
  chain c{64};
  c.bypass(true, 1);
  c.src->notes = {note(true, 60, 0)};
  c.tick();
  REQUIRE(c.sink->sounding.count() == 1);
  c.src->notes = {};
  c.sink->messages.clear();

  c.tick_with([&] {
    c.request(*c.src, 0, 64);
    c.request(*c.sink, 0, 64);
    c.request(*c.fx, 0, 20);
    c.fx->request_note_release();
    c.request(*c.fx, 20, 64);
  });
  CHECK(c.sink->sounding.empty());
  REQUIRE(c.sink->messages.size() == 1);
  CHECK(c.sink->messages[0].first == 20);

  // With nothing left to run
  c.src->notes = {note(true, 60, 0)};
  c.tick();
  REQUIRE(c.sink->sounding.count() == 1);
  c.src->notes = {};
  c.tick_with([&] {
    c.request(*c.src, 0, 64);
    c.request(*c.sink, 0, 64);
    c.request(*c.fx, 0, 64);
    c.fx->request_note_release();
  });
  c.tick();
  CHECK(c.sink->sounding.empty());
}

#if defined(OSSIA_PROTOCOL_MIDI)
namespace
{
struct keyboard final
    : net::protocol_base
    , net::midi::midi_stream
{
  keyboard()
      : protocol_base{flags{}}
  {
  }
  bool pull(net::parameter_base&) override { return false; }
  bool push(const net::parameter_base&, const ossia::value&) override { return false; }
  bool push_raw(const net::full_parameter_data&) override { return false; }
  bool observe(net::parameter_base&, bool) override { return false; }
  bool update(net::node_base&) override { return false; }

  // Without an input, what arrives is not read.
  libremidi::midi_in* midi_in() const noexcept override { return input.get(); }
  void enable_registration() override { }
  void push_value(const libremidi::ump&) override { }
  void push_value(const libremidi::message&) override { }

  std::unique_ptr<libremidi::midi_in> input = std::make_unique<libremidi::midi_in>(
      libremidi::input_configuration{
          .on_message = [](auto&&...) { }, .on_warning = [](auto&&...) { }},
      libremidi::dummy_configuration{});
};
}

TEST_CASE("The notes held on a device are stopped by a switch", "[bypass][midi][devices]")
{
  for(int16_t port : {0, 1})
  {
    INFO("route " << port);
    net::generic_device dev{std::make_unique<keyboard>(), "keyboard"};
    auto& keys = static_cast<keyboard&>(dev.get_protocol());
    chain c{64};
    c.e.register_device(&dev);
    c.e.apply_device_changes();
    c.g.disconnect(c.fx->midi_in->sources[0]);
    c.fx->midi_in->address = dev.get_root_node().create_parameter(val_type::INT);
    c.e.register_port(*c.fx->midi_in);

    REQUIRE(keys.receive_ump(note(true, 60, 0)));
    c.tick();
    REQUIRE(c.fx->playing.count() == 1);
    REQUIRE(c.sink->sounding.count() == 1);

    c.bypass(true, port);
    c.tick();
    CHECK(c.fx->playing.empty());
    CHECK(c.sink->sounding.empty());

    // Pressed while the node is bypassed: heard only if notes go through
    REQUIRE(keys.receive_ump(note(true, 64, 0)));
    c.tick(20);
    CHECK(c.fx->playing.empty());
    CHECK(c.sink->sounding.count() == (port == 1 ? 1 : 0));

    c.bypass(false, port);
    c.tick();
    CHECK(c.sink->sounding.empty());
    REQUIRE(keys.receive_ump(note(false, 60, 0)));
    REQUIRE(keys.receive_ump(note(false, 64, 0)));
    REQUIRE(keys.receive_ump(note(true, 67, 0)));
    c.tick();
    CHECK(c.fx->playing.count() == 1);
    CHECK(c.sink->sounding.count() == 1);
    REQUIRE(keys.receive_ump(note(false, 67, 0)));
    c.tick();
    CHECK(c.fx->playing.empty());
    CHECK(c.sink->sounding.empty());
    c.e.unregister_port(*c.fx->midi_in);
  }
}
#endif

TEST_CASE("A note stopped over a delayed cable as the node switches is not left held", "[bypass][midi]")
{
  chain c{64};
  auto late = std::make_shared<source_node>();
  late->prepare(c.e);
  c.g.add_node(late);
  c.connect(late->midi, c.fx->midi_in, late, c.fx, delayed_glutton_connection{});
  const auto tick = [&] {
    c.tick_with([&] {
      for(graph_node* n : std::initializer_list<graph_node*>{
              c.src.get(), c.fx.get(), c.sink.get(), late.get()})
        c.request(*n, 0, 64);
    });
  };
  tick();
  late->notes = {note(true, 50, 3)};
  tick();
  tick();
  REQUIRE_FALSE(c.fx->playing.empty());
  c.bypass(true, 1);
  late->notes = {note(false, 50, 5)};
  tick();
  tick();
  tick();
  CHECK(c.fx->playing.empty());
  CHECK(c.sink->sounding.empty());
}

TEST_CASE("A route between ports that do not match gives nothing", "[bypass]")
{
  for(bypass_route route : {bypass_route{}, bypass_route{1, 0}, bypass_route{12, 0}})
  {
    chain c{64};
    c.tick(4);
    auto buffers = std::make_unique<bypass_buffers>(8, 64, 2);
    c.fx->set_bypass_buffers(buffers);
    c.fx->set_bypass(true, route);
    c.tick(20);
    for(int i = 64 * 4 + fade_frames; i < 64 * 24; i++)
      REQUIRE(c.sink->heard[0][i] == 0.);
    CHECK(largest_step(c.sink->heard[0]) <= allowed_step(0, 0.));
    CHECK(c.fx->runs == 4 + 8);
  }
}

TEST_CASE("Several routes, an input to several outputs", "[bypass][routes]")
{
  // The second input alone to an output of its own, or the first to both
  const bool copied = GENERATE(false, true);
  const int buffer = GENERATE(64, 1024);
  CAPTURE(copied, buffer);
  chain c{buffer};
  c.src->channels = 1;
  const auto set = [&](bool b) {
    auto buffers = std::make_unique<bypass_buffers>(8, buffer, 2);
    buffers->more = {
        {1, 1}, {2, 2}, {int16_t(copied ? 0 : 3), 3},
        // An output has one input
        {int16_t(copied ? 3 : 0), 3}};
    c.fx->set_bypass_buffers(buffers);
    c.fx->set_bypass(b, {0, 0});
  };
  const auto ticks = 2048 / buffer;
  c.tick(ticks);
  set(true);
  c.tick(ticks);
  c.src->notes = {note(true, 60, 3), note(false, 60, 9)};
  c.src->values = {timed_value{ossia::value{2.f}, 5}};
  c.sink->messages.clear();
  c.sink->values.clear();
  c.tick();
  CHECK(c.sink->messages.size() == 2);
  REQUIRE(c.sink->values.size() == 1);
  CHECK(c.sink->values[0] == std::pair{int64_t(5), ossia::value{2.f}});
  const auto end = c.sink->heard[0].size();
  for(std::size_t i = 2048 + fade_frames; i < end; i++)
  {
    REQUIRE(c.sink->heard[0][i] == source_node::sample(0, i));
    REQUIRE(c.sink->heard_side[i] == source_node::sample(0, i));
  }
  set(false);
  c.tick(ticks);
  for(std::size_t i = end + fade_frames; i < c.sink->heard[0].size(); i++)
    REQUIRE(c.sink->heard_side[i] == -0.5 * source_node::sample(0, i));
  CHECK(largest_step(c.sink->heard[0]) <= allowed_step(0, 0.5));
  CHECK(largest_step(c.sink->heard_side) <= allowed_step(0, 0.5));
}

TEST_CASE("Notes and values go to several outputs", "[bypass][routes]")
{
  struct two_outs final : graph_node
  {
    two_outs()
    {
      m_inlets.push_back(new midi_inlet);
      m_inlets.push_back(new value_inlet);
      for(int i = 0; i < 2; i++)
        m_outlets.push_back(new midi_outlet);
      for(int i = 0; i < 2; i++)
        m_outlets.push_back(new value_outlet);
    }
    std::string label() const noexcept override { return "two_outs"; }
  };
  chain c{64};
  auto fx = std::make_shared<two_outs>();
  auto other = std::make_shared<sink_node>();
  for(node_ptr n : std::initializer_list<node_ptr>{fx, other})
  {
    n->prepare(c.e);
    c.g.add_node(n);
  }
  auto sink = std::make_shared<sink_node>();
  sink->prepare(c.e);
  c.g.add_node(sink);
  c.connect(c.src->midi, fx->root_inputs()[0], c.src, fx);
  c.connect(c.src->value, fx->root_inputs()[1], c.src, fx);
  c.connect(fx->root_outputs()[0], sink->midi, fx, sink);
  c.connect(fx->root_outputs()[1], other->midi, fx, other);
  c.connect(fx->root_outputs()[2], sink->value, fx, sink);
  c.connect(fx->root_outputs()[3], other->value, fx, other);
  auto buffers = std::make_unique<bypass_buffers>(0, 64, 3);
  buffers->more = {{0, 1}, {1, 2}, {1, 3}};
  fx->set_bypass_buffers(buffers);
  fx->set_bypass(true, {0, 0});
  const auto tick = [&] {
    c.tick_with([&] {
      for(graph_node* n : std::initializer_list<graph_node*>{
              c.src.get(), fx.get(), sink.get(), other.get()})
        c.request(*n, 0, 64);
    });
  };
  for(int i = 0; i < 3; i++)
  {
    c.src->notes = {note(true, 60, 3), note(false, 60, 9)};
    c.src->values = {
        timed_value{ossia::value{2.f}, 5}, timed_value{ossia::value{3.f}, 7}};
    tick();
    REQUIRE(sink->messages.size() == std::size_t(2 * (i + 1)));
    CHECK(sink->messages == other->messages);
    REQUIRE(sink->values.size() == std::size_t(2 * (i + 1)));
    CHECK(sink->values == other->values);
  }
}

TEST_CASE("The node keeps its memory while bypassed", "[bypass]")
{
  chain c{64};
  c.tick(10);
  c.bypass(true);
  c.tick(100);
  const auto kept = c.fx->memory;
  REQUIRE(kept.size() == 64 * 18);
  c.bypass(false);
  c.tick();
  REQUIRE(c.fx->memory.size() == kept.size() + 64);
  CHECK(std::equal(kept.begin(), kept.end(), c.fx->memory.begin()));
}

TEST_CASE("A strict cable into an ignored inlet does not stop the node", "[bypass]")
{
  chain c{64, immediate_strict_connection{}};
  auto other = std::make_shared<source_node>();
  other->prepare(c.e);
  c.g.add_node(other);
  c.connect(other->audio, c.fx->side_in, other, c.fx, immediate_strict_connection{});

  // `other` is never asked to play. Nor does the source, whose own strict
  // cable goes to a node that does not run.
  c.tick();
  CHECK(c.fx->runs == 0);
  CHECK(c.sink->heard[0].back() == 0.);

  c.bypass(true);
  c.tick(2);
  for(int i = 64; i < 192; i++)
    REQUIRE(c.sink->heard[0][i] == source_node::sample(0, i - 64));
}

TEST_CASE("A strict cable that is off only stops a node that uses it", "[bypass][cables_off]")
{
  chain c{64};
  auto other = std::make_shared<source_node>();
  other->prepare(c.e);
  c.g.add_node(other);
  auto cable = c.g.allocate_edge(
      immediate_strict_connection{}, other->audio, c.fx->side_in, other, c.fx);
  cable->off = true;
  c.g.connect(cable);
  c.tick(2);
  CHECK(c.fx->runs == 0);

  c.bypass(true);
  c.tick(2);
  for(int i = 128; i < 256; i++)
    REQUIRE(c.sink->heard[0][i] == source_node::sample(0, i));

  c.bypass(false);
  c.tick(2);
  CHECK(c.fx->runs == 0);
}

TEST_CASE("Mute goes before bypass", "[bypass]")
{
  chain c{64};
  c.tick(4);
  c.bypass(true);
  c.fx->set_mute(true);
  CHECK(c.fx->state() == node_state::muted);
  c.tick(4);
  for(int i = 64 * 4; i < 64 * 8; i++)
    REQUIRE(c.sink->heard[0][i] == 0.);
  c.fx->set_mute(false);
  CHECK(c.fx->state() == node_state::bypassed);
}

namespace
{
struct test_process final : node_process
{
  using node_process::node_process;
};
}

TEST_CASE("A bypassed scenario passes its input and silences its content", "[bypass]")
{
  auto graph = std::make_unique<tc_graph>();
  tc_graph& g = *graph;
  execution_state e;
  e.sampleRate = rate;
  e.bufferSize = 64;
  e.modelToSamplesRatio = 1.;
  e.samplesToModelRatio = 1.;

  auto outer_source = std::make_shared<source_node>();
  auto inner_source = std::make_shared<source_node>();
  auto sink = std::make_shared<sink_node>();
  scenario s;
  s.node = std::make_shared<nodes::scenario>();

  auto start = s.get_start_time_sync();
  auto end = std::make_shared<time_sync>();
  auto itv = time_interval::create(
      {}, **start->emplace(start->get_time_events().begin(), {}),
      **end->emplace(end->get_time_events().begin(), {}), 1000000_tv, 1000000_tv,
      1000000_tv);
  s.add_time_interval(itv);
  auto inner = std::make_shared<test_process>(inner_source);
  itv->add_time_process(inner);

  for(node_ptr n : std::initializer_list<node_ptr>{
          outer_source, inner_source, sink, s.node, itv->node})
  {
    n->prepare(e);
    g.add_node(n);
  }
  auto connect = [&](outlet* o, inlet* i, node_ptr a, node_ptr b) {
    g.connect(g.allocate_edge(immediate_glutton_connection{}, o, i, a, b));
  };
  connect(outer_source->audio, s.node->root_inputs()[0], outer_source, s.node);
  connect(inner_source->audio, itv->node->root_inputs()[0], inner_source, itv->node);
  connect(itv->node->root_outputs()[0], s.node->root_inputs()[0], itv->node, s.node);
  connect(s.node->root_outputs()[0], sink->audio, s.node, sink);

  int64_t date = 0;
  auto tick = [&](int count) {
    for(int k = 0; k < count; k++)
    {
      token_request tk;
      tk.prev_date = ossia::time_value{date};
      tk.date = ossia::time_value{date + 64};
      tk.parent_duration = 1000000_tv;
      tk.start_sample = 0;
      tk.length_sample = 64;
      outer_source->request(tk);
      s.state(tk);
      sink->request(tk);
      e.begin_tick();
      g.state(e);
      e.commit();
      date += 64;
    }
  };

  s.start();
  tick(20);
  const auto before = inner_source->frame;
  REQUIRE(before > 0);

  auto buffers = std::make_unique<bypass_buffers>(2, 64);
  s.node->set_bypass_buffers(buffers);
  s.bypass(true, {0, 0});
  CHECK(inner->bypassed());
  CHECK(inner->unmuted());
  tick(20);
  CHECK(inner_source->frame == before + 64 * 8);
  for(int i = 64 * 30; i < 64 * 40; i++)
    REQUIRE(sink->heard[0][i] == source_node::sample(0, i));

  // A process added meanwhile is silent too.
  auto late = std::make_shared<test_process>(std::make_shared<source_node>());
  itv->add_time_process(late);
  CHECK(late->bypassed());

  // Its own state is found again when the scenario plays.
  late->bypass(true);
  s.bypass(false);
  CHECK(late->bypassed());
  CHECK_FALSE(inner->bypassed());
  tick(20);
  CHECK(inner_source->frame > before + 64 * 8);

  // Both play twice the sine at most, and the interval's fade and that of its
  // process add up.
  const double steepest = 0.25 * 2. * (2. * std::numbers::pi * 220. / rate);
  CHECK(largest_step(sink->heard[0], 64) <= steepest + 2. * 0.25 / fade_frames);
  g.clear();
}
