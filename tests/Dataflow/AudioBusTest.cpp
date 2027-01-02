// A bus of the audio device sums what the graph writes to it. It can start
// each tick from inputs of the sound card, and be added to some of its outputs
// once the tick is done.

#include <ossia/detail/config.hpp>

#include <ossia/audio/audio_parameter.hpp>
#include <ossia/audio/audio_protocol.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/graph/graph_utils.hpp>
#include <ossia/dataflow/graph_edge_helpers.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/telemetry.hpp>
#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/generic/generic_device.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <span>

namespace
{
constexpr int frames = 8;
constexpr int channels = 4;

struct Card
{
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev;

  std::array<std::array<float, frames>, channels> in_buffers{};
  std::array<std::array<float, frames>, channels> out_buffers{};
  std::array<float*, channels> inputs{};
  std::array<float*, channels> outputs{};

  Card()
      : dev{[this] {
        auto p = std::make_unique<ossia::audio_protocol>();
        proto = p.get();
        return p;
      }(), "audio"}
  {
    for(int c = 0; c < channels; c++)
    {
      inputs[c] = in_buffers[c].data();
      outputs[c] = out_buffers[c].data();
    }
    proto->set_max_frames(frames);
    proto->setup_tree(channels, channels);
  }

  ossia::virtual_audio_parameter& bus(const std::string& name, int chans)
  {
    auto& node = ossia::net::create_node(dev.get_root_node(), name);
    node.set_parameter(std::make_unique<ossia::virtual_audio_parameter>(chans, node));
    return static_cast<ossia::virtual_audio_parameter&>(*node.get_parameter());
  }

  ossia::audio_tick_state state()
  {
    return {
        .inputs = inputs.data(),
        .outputs = outputs.data(),
        .n_in = channels,
        .n_out = channels,
        .frames = frames};
  }

  static ossia::audio_port constant(std::size_t chans, double v, std::size_t n = frames)
  {
    ossia::audio_port p;
    p.set_channels(chans);
    for(std::size_t c = 0; c < chans; c++)
      p.channel(c).assign(n, v);
    return p;
  }

  // One audio callback, as score runs it.
  void tick(const std::function<void()>& graph = {})
  {
    auto st = state();
    proto->setup_buffers(st);
    if(graph)
      graph();
    proto->finish_tick(st);
    proto->apply_main_gain(st);
  }

  // What a process reading the bus gets.
  static ossia::audio_vector read(const ossia::virtual_audio_parameter& p)
  {
    ossia::audio_vector v;
    p.read_tick(v, nullptr, false);
    return v;
  }
};

bool all(const std::array<float, frames>& chan, float v)
{
  for(float s : chan)
    if(s != Catch::Approx(v))
      return false;
  return true;
}
}

TEST_CASE("A bus is sent to the card outputs it is mapped to", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 2);
  bus.output_mapping = {2, 3};

  c.tick([&] { bus.push_value(Card::constant(2, 0.5)); });
  CHECK(all(c.out_buffers[0], 0.f));
  CHECK(all(c.out_buffers[1], 0.f));
  CHECK(all(c.out_buffers[2], 0.5f));
  CHECK(all(c.out_buffers[3], 0.5f));

  SECTION("after its gain, and under the channel and master faders")
  {
    bus.set_value(0.5f);
    c.proto->audio_outs[2]->set_value(0.5f);
    c.proto->reset_main_gain_ramp();
    c.tick([&] { bus.push_value(Card::constant(2, 0.5)); });
    CHECK(all(c.out_buffers[2], 0.125f));
    CHECK(all(c.out_buffers[3], 0.25f));
  }

  SECTION("a channel past the card is left out")
  {
    bus.output_mapping = {std::numeric_limits<int>::max(), 0};
    c.tick([&] { bus.push_value(Card::constant(2, 0.5)); });
    CHECK(all(c.out_buffers[0], 0.5f));
    CHECK(all(c.out_buffers[2], 0.f));
  }
}

TEST_CASE("A bus nothing writes to is silent", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};

  c.tick([&] { bus.push_value(Card::constant(1, 0.5)); });
  CHECK(all(c.out_buffers[0], 0.5f));

  ossia::audio_vector seen;
  c.tick([&] { seen = Card::read(bus); });
  CHECK(all(c.out_buffers[0], 0.f));
  CHECK(seen[0][0] == Catch::Approx(0.));
}

TEST_CASE("What a tick does not write to a bus is silent", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/quad", 4);
  bus.output_mapping = {0, 1, 2, 3};
  c.tick([&] { bus.push_value(Card::constant(4, 0.5)); });
  REQUIRE(all(c.out_buffers[3], 0.5f));

  SECTION("the channels a stereo writer leaves out")
  {
    c.tick([&] { bus.push_value(Card::constant(2, 0.25)); });
    CHECK(all(c.out_buffers[0], 0.25f));
    CHECK(all(c.out_buffers[1], 0.25f));
    CHECK(all(c.out_buffers[2], 0.f));
    CHECK(all(c.out_buffers[3], 0.f));
  }

  SECTION("the end of a shorter buffer")
  {
    c.tick([&] { bus.push_value(Card::constant(4, 0.25, frames / 2)); });
    CHECK(c.out_buffers[0][0] == Catch::Approx(0.25));
    CHECK(c.out_buffers[0][frames - 1] == Catch::Approx(0.));
  }
}

TEST_CASE("A bus starts from the card inputs it is mapped to", "[audio][bus]")
{
  Card c;
  c.in_buffers[0].fill(0.25f);
  c.in_buffers[1].fill(0.75f);
  auto& bus = c.bus("/mic", 2);
  bus.input_mapping = {1, 0};

  SECTION("scaled by the bus, /in/main and /in/N, as a mapped input is")
  {
    bus.set_value(0.5f);
    c.proto->main_audio_in->set_value(0.5f);
    c.proto->audio_ins[0]->set_value(0.5f);
    ossia::audio_vector seen;
    c.tick([&] { seen = Card::read(bus); });
    CHECK(seen[0][0] == Catch::Approx(0.75 * 0.25));
    CHECK(seen[1][0] == Catch::Approx(0.25 * 0.125));
    // Not sent anywhere.
    for(auto& out : c.out_buffers)
      CHECK(all(out, 0.f));
  }

  SECTION("and can be monitored: sent to card outputs as well")
  {
    bus.output_mapping = {0, 1};
    bus.set_value(0.5f);
    c.tick();
    CHECK(all(c.out_buffers[0], 0.375f));
    CHECK(all(c.out_buffers[1], 0.125f));

    // What the graph writes to it is added to the inputs.
    c.tick([&] { bus.push_value(Card::constant(2, 0.5)); });
    CHECK(all(c.out_buffers[0], 0.625f));
    CHECK(all(c.out_buffers[1], 0.375f));
  }
}

TEST_CASE("A tick without frames leaves the gains where they were", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};
  c.tick([&] { bus.push_value(Card::constant(1, 1.)); });

  bus.set_value(0.f);
  auto st = c.state();
  st.frames = 0;
  c.proto->setup_buffers(st);
  ossia::execution_state exec;
  exec.register_device(&c.dev);
  exec.apply_device_changes();
  exec.bufferSize = 0;
  exec.begin_tick();
  c.proto->finish_tick(st);
  c.proto->apply_main_gain(st);

  ossia::audio_vector read;
  c.tick([&] {
    bus.push_value(Card::constant(1, 1.));
    read = Card::read(bus);
  });
  CHECK(read[0][0] == Catch::Approx(1. - 1. / frames));
  CHECK(c.out_buffers[0][0] == Catch::Approx(1. - 1. / frames));
  CHECK(c.out_buffers[0][frames - 1] == Catch::Approx(0.).margin(1e-6));
}

TEST_CASE("A bus ignores a gain that is not a number", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};
  const auto tick = [&] { c.tick([&] { bus.push_value(Card::constant(1, 1.)); }); };
  bus.set_value(0.5f);
  tick();
  bus.set_value(std::numeric_limits<float>::quiet_NaN());
  tick();
  CHECK(all(c.out_buffers[0], 0.5f));

  bus.set_value(1.f);
  tick();
  CHECK(c.out_buffers[0][0] == Catch::Approx(0.5 + 0.5 / frames));
  CHECK(c.out_buffers[0][frames - 1] == Catch::Approx(1.));
}

TEST_CASE("A driver asking for longer ticks than announced", "[audio][bus]")
{
  Card c;
  c.proto->set_max_frames(frames / 2);
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};
  c.tick([&] { bus.push_value(Card::constant(1, 0.5)); });
  CHECK(all(c.out_buffers[0], 0.5f));
  CHECK(c.proto->max_frames() == frames);
  CHECK(bus.make_channels(1).max_frames == frames);
}

TEST_CASE("A tick split in two writes each part of a bus at its place", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};

  auto st = c.state();
  c.proto->setup_buffers(st);
  bus.push_value(Card::constant(1, 1., frames / 2));
  c.proto->advance_tick(frames / 2);
  bus.push_value(Card::constant(1, 2., frames / 2));
  c.proto->finish_tick(st);
  c.proto->apply_main_gain(st);

  for(int f = 0; f < frames / 2; f++)
    CHECK(c.out_buffers[0][f] == Catch::Approx(1.));
  for(int f = frames / 2; f < frames; f++)
    CHECK(c.out_buffers[0][f] == Catch::Approx(2.));
}

namespace
{
//! Adds the value of its cable or bus input, times `through`, to a constant.
struct Node final : ossia::graph_node
{
  double constant{}, through{};
  double seen{};
  ossia::audio_inlet* in{new ossia::audio_inlet};
  ossia::audio_outlet* out{new ossia::audio_outlet};

  Node(double c, double t, ossia::audio_parameter* from, ossia::audio_parameter* to)
      : constant{c}
      , through{t}
  {
    if(from)
      in->address = from;
    if(to)
      out->address = to;
    m_inlets.push_back(in);
    m_outlets.push_back(out);
  }

  std::string label() const noexcept override { return "node"; }
  void run(const ossia::token_request&, ossia::exec_state_facade st) noexcept override
  {
    auto& i = *in;
    auto& o = *out;
    seen = i->channels() > 0 && !i->channel(0).empty() ? i->channel(0)[0] : 0.;
    o->set_channels(1);
    o->channel(0).assign(st.bufferSize(), constant + through * seen);
  }
};

struct Engine
{
  Card& c;
  ossia::execution_state st;
  std::shared_ptr<ossia::graph_interface> graph;
  std::vector<std::shared_ptr<Node>> nodes;

  explicit Engine(
      Card& card, bool parallel = false,
      ossia::tick_setup_options commit = {.commit = ossia::tick_setup_options::Merged},
      decltype(ossia::graph_setup_options::scheduling) scheduling
      = ossia::graph_setup_options::StaticFixed)
      : c{card}
  {
    st.set_policy(commit);
    st.register_device(&c.dev);
    st.apply_device_changes();
    st.bufferSize = frames;
    ossia::graph_setup_options opt;
    opt.scheduling = scheduling;
    opt.parallel = parallel;
    opt.parallel_threads = 2;
    graph = ossia::make_graph(opt);
  }
  ~Engine() { graph->clear(); }

  void add(std::vector<std::shared_ptr<Node>> n)
  {
    nodes = std::move(n);
    for(auto& node : nodes)
      graph->add_node(node);
  }

  void tick()
  {
    c.tick([&] {
      st.begin_tick();
      for(auto& n : nodes)
        n->request(ossia::token_request{});
      graph->state(st);
      st.commit();
    });
  }
};
}

TEST_CASE("A node reads the whole of a bus, whatever the order of the nodes", "[audio][bus]")
{
  const bool parallel = GENERATE(false, true);
  const ossia::tick_setup_options commit{
      .commit = GENERATE(
          ossia::tick_setup_options::Merged, ossia::tick_setup_options::Ordered,
          ossia::tick_setup_options::DirectThreaded)};
  const auto order = GENERATE(
      std::array{0, 1, 2}, std::array{0, 2, 1}, std::array{1, 0, 2}, std::array{1, 2, 0},
      std::array{2, 0, 1}, std::array{2, 1, 0});
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.set_value(0.5f);

  SECTION("what the nodes send, after the fader")
  {
    Engine e{c, parallel, commit};
    auto w1 = std::make_shared<Node>(0.5, 0., nullptr, &bus);
    auto w2 = std::make_shared<Node>(0.25, 0., nullptr, &bus);
    auto r = std::make_shared<Node>(0., 0., &bus, nullptr);
    std::array all{w1, w2, r};
    e.add({all[order[0]], all[order[1]], all[order[2]]});
    for(int i = 0; i < 3; i++)
    {
      e.tick();
      CHECK(r->seen == Catch::Approx(0.375));
    }

    bus.set_value(0.f);
    e.tick();
    CHECK(r->seen == Catch::Approx(0.375 * (1. - 1. / frames)));
    e.tick();
    CHECK(r->seen == Catch::Approx(0.));
  }

  SECTION("with the card inputs it takes")
  {
    c.in_buffers[1].fill(0.5f);
    bus.input_mapping = {1};
    Engine e{c, parallel, commit};
    auto w1 = std::make_shared<Node>(0.5, 0., nullptr, &bus);
    auto w2 = std::make_shared<Node>(0.25, 0., nullptr, &bus);
    auto r = std::make_shared<Node>(0., 0., &bus, nullptr);
    std::array all{w1, w2, r};
    e.add({all[order[0]], all[order[1]], all[order[2]]});
    for(int i = 0; i < 3; i++)
    {
      e.tick();
      CHECK(r->seen == Catch::Approx(0.625));
    }
  }
}

TEST_CASE("The order of a former routing does not remain", "[audio][bus]")
{
  Card c;
  auto& fx = c.bus("/fx", 1);
  auto& send = c.bus("/send", 1);
  Engine e{c};
  std::vector<std::shared_ptr<Node>> writers;
  for(int i = 0; i < 5; i++)
    writers.push_back(std::make_shared<Node>(1., 0., nullptr, &fx));
  auto r = std::make_shared<Node>(0.5, 0., &fx, nullptr);
  auto all = writers;
  all.push_back(r);
  e.add(all);
  e.tick();
  CHECK(r->seen == Catch::Approx(5.));

  // The node that read what the others write now writes what they read.
  r->in->address = {};
  r->out->address = &send;
  for(auto& w : writers)
  {
    w->in->address = &send;
    w->out->address = {};
  }
  e.graph->mark_dirty();
  for(int i = 0; i < 2; i++)
  {
    r->constant += 1.;
    e.tick();
    for(auto& w : writers)
      CHECK(w->seen == Catch::Approx(r->constant));
  }
}

TEST_CASE("The order follows what a cable or a port starts to read", "[audio][bus]")
{
  const bool parallel = GENERATE(false, true);
  Card c;
  auto& bus = c.bus("/fx", 1);
  Engine e{c, parallel};
  auto r = std::make_shared<Node>(0., 0., &bus, nullptr);
  auto other = std::make_shared<Node>(2., 0., nullptr, nullptr);
  auto w = std::make_shared<Node>(0.5, 0., nullptr, &bus);
  e.add({r, other, w});

  SECTION("a cable that is turned off leaves the inlet its address")
  {
    auto cable = e.graph->allocate_edge(
        ossia::delayed_glutton_connection{}, other->out, r->in, other, r);
    e.graph->connect(cable);
    for(int i = 0; i < 2; i++)
    {
      cable->set_enabled(true);
      e.tick();
      e.tick();
      CHECK(r->seen == Catch::Approx(2.));
      cable->set_enabled(false);
      e.tick();
      CHECK(r->seen == Catch::Approx(0.5));
    }
  }

  SECTION("an inlet that takes its address again")
  {
    e.st.set_address_use(*r->in, ossia::inlet::address_off);
    e.tick();
    CHECK(r->seen == Catch::Approx(0.));
    e.st.set_address_use(*r->in, ossia::inlet::address_default);
    e.tick();
    CHECK(r->seen == Catch::Approx(0.5));
  }
}

TEST_CASE("A loop through a bus is delayed by the engine's buffer", "[audio][bus]")
{
  using options = ossia::graph_setup_options;
  const auto scheduling
      = GENERATE(options::StaticFixed, options::StaticBFS, options::StaticTC);
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};
  const ossia::tick_setup_options merged{.commit = ossia::tick_setup_options::Merged};

  SECTION("a node reading what it writes, and what another one sends")
  {
    const bool source_first = GENERATE(true, false);
    Engine e{c, GENERATE(false, true), merged, scheduling};
    auto source = std::make_shared<Node>(1., 0., nullptr, &bus);
    auto loop = std::make_shared<Node>(0., 0.5, &bus, &bus);
    if(source_first)
      e.add({source, loop});
    else
      e.add({loop, source});
    // y[n] = 0.5 * (1 + y[n - 1])
    double y = 0.;
    for(int i = 0; i < 4; i++)
    {
      e.tick();
      CHECK(loop->seen == Catch::Approx(1. + y));
      y = 0.5 * (1. + y);
      CHECK(all(c.out_buffers[0], float(1. + y)));
    }
  }

  SECTION("two nodes on the same bus hear each other once")
  {
    const bool swapped = GENERATE(false, true);
    const ossia::tick_setup_options commit{
        .commit = GENERATE(
            ossia::tick_setup_options::Merged, ossia::tick_setup_options::Ordered,
            ossia::tick_setup_options::DirectThreaded)};
    Engine e{c, GENERATE(false, true), commit, scheduling};
    auto a = std::make_shared<Node>(1., 0.25, &bus, &bus);
    auto b = std::make_shared<Node>(0., 0.25, &bus, &bus);
    if(swapped)
      e.add({b, a});
    else
      e.add({a, b});
    double y = 0.;
    for(int i = 0; i < 6; i++)
    {
      e.tick();
      CHECK(a->seen == Catch::Approx(y));
      CHECK(b->seen == Catch::Approx(y));
      y = 1. + 0.5 * y;
      CHECK(all(c.out_buffers[0], float(y)));
    }
  }

  SECTION("two buses feeding each other")
  {
    auto& back = c.bus("/back", 1);
    Engine e{c, false, merged, scheduling};
    auto a = std::make_shared<Node>(1., 0.5, &back, &bus);
    auto b = std::make_shared<Node>(0., 1., &bus, &back);
    e.add({a, b});
    double y = 0.;
    for(int i = 0; i < 4; i++)
    {
      e.tick();
      CHECK(a->seen == Catch::Approx(y));
      y = 1. + 0.5 * y;
      CHECK(b->seen == Catch::Approx(y));
    }
  }

  SECTION("a node which stops sending is not heard again")
  {
    Engine e{c};
    auto source = std::make_shared<Node>(1., 0., nullptr, &bus);
    auto reader = std::make_shared<Node>(0., 0., &bus, nullptr);
    e.add({source, reader});
    e.tick();
    CHECK(reader->seen == Catch::Approx(1.));
    e.nodes = {reader};
    e.tick();
    CHECK(reader->seen == Catch::Approx(0.));
  }
}

TEST_CASE("The delay of a loop does not depend on the size of the ticks", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  double written = 0., read = 1. - frames;
  for(int n : {8, 3, 8, 1, 5, 8, 8})
  {
    auto st = c.state();
    st.frames = n;
    c.proto->setup_buffers(st);
    ossia::audio_vector v;
    bus.read_tick(v, nullptr, true);
    REQUIRE(v[0].size() == std::size_t(n));
    for(double x : v[0])
      CHECK(x == Catch::Approx(std::max(read++, 0.)));

    ossia::audio_port p;
    p.set_channels(1);
    for(int i = 0; i < n; i++)
      p.channel(0).push_back(++written);
    bus.push_feedback(p);
    c.proto->finish_tick(st);
  }
}

TEST_CASE("A bus written to late in a tick is silent before", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};
  c.tick([&] { bus.push_value(Card::constant(1, 1.)); });

  c.tick([&] {
    c.proto->advance_tick(frames / 2);
    bus.push_value(Card::constant(1, 0.25, frames / 2));
  });
  for(int f = 0; f < frames; f++)
    CHECK(c.out_buffers[0][f] == Catch::Approx(f < frames / 2 ? 0. : 0.25));
}

TEST_CASE("The values pushed to a bus one after the other are summed", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};
  c.tick([&] {
    bus.push_value(Card::constant(1, 0.25));
    bus.push_value(Card::constant(1, 0.5));
  });
  CHECK(all(c.out_buffers[0], 0.75f));
}

namespace
{
bool climbs(std::span<const float> s, float from, float to)
{
  const float step = (to - from) / float(s.size());
  for(std::size_t i = 0; i < s.size(); i++)
    if(s[i] != Catch::Approx(from + step * float(i + 1)))
      return false;
  return true;
}
}

TEST_CASE("The gain of a bus changes over a tick", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};
  const auto play = [&] { c.tick([&] { bus.push_value(Card::constant(1, 1.)); }); };

  play();
  CHECK(all(c.out_buffers[0], 1.f));
  bus.set_value(0.5f);

  SECTION("then holds")
  {
    play();
    CHECK(climbs(c.out_buffers[0], 1.f, 0.5f));
    play();
    CHECK(all(c.out_buffers[0], 0.5f));
  }

  SECTION("over the whole of it when the tick is split")
  {
    auto st = c.state();
    c.proto->setup_buffers(st);
    bus.push_value(Card::constant(1, 1., frames / 2));
    c.proto->advance_tick(frames / 2);
    bus.push_value(Card::constant(1, 1., frames / 2));
    c.proto->finish_tick(st);
    c.proto->apply_main_gain(st);
    const std::span<const float> out{c.out_buffers[0]};
    CHECK(climbs(out, 1.f, 0.5f));
  }

  SECTION("over the part it was made in when the graph changes it")
  {
    bus.set_value(1.f);
    auto st = c.state();
    c.proto->setup_buffers(st);
    bus.push_value(Card::constant(1, 1., frames / 2));
    c.proto->advance_tick(frames / 2);
    bus.set_value(0.5f);
    bus.push_value(Card::constant(1, 1., frames / 2));
    c.proto->finish_tick(st);
    c.proto->apply_main_gain(st);
    const std::span<const float> out{c.out_buffers[0]};
    for(float v : out.first(frames / 2))
      CHECK(v == Catch::Approx(1.));
    CHECK(climbs(out.last(frames / 2), 1.f, 0.5f));
  }

  SECTION("directly when playback starts")
  {
    c.proto->reset_main_gain_ramp();
    play();
    CHECK(all(c.out_buffers[0], 0.5f));
  }
}

TEST_CASE("The gains of the card inputs change over a tick", "[audio][bus]")
{
  Card c;
  c.in_buffers[1].fill(1.f);
  auto& bus = c.bus("/fx", 1);
  bus.input_mapping = {1};
  bus.output_mapping = {0};

  ossia::audio_vector read;
  const auto play = [&] {
    read.clear();
    c.tick([&] { c.proto->audio_ins[1]->clone_value(read); });
  };
  play();
  c.proto->audio_ins[1]->set_value(0.5f);
  c.proto->main_audio_in->set_value(0.5f);
  play();

  CHECK(climbs(c.out_buffers[0], 1.f, 0.25f));
  REQUIRE(read.size() == 1);
  REQUIRE(read[0].size() == frames);
  for(int f = 0; f < frames; f++)
    CHECK(read[0][f] == Catch::Approx(1. - 0.75 * (f + 1) / frames));

  play();
  CHECK(all(c.out_buffers[0], 0.25f));
}

TEST_CASE("The buffers of a bus are swapped without allocating", "[audio][bus]")
{
  const auto [from, to]
      = GENERATE(std::pair{2, 16}, std::pair{16, 2}, std::pair{2, 4}, std::pair{16, 32});
  Card card;
  auto& bus = card.bus("/bus", from);
  auto next = bus.make_channels(to);
  const auto* const spans = next.spans.data();
  const auto* const previous = bus.audio.data();
  bus.swap_channels(next);
  // The storage changed hands: nothing was copied to another one.
  CHECK(bus.audio.data() == spans);
  CHECK(next.spans.data() == previous);
  CHECK(bus.audio.size() == std::size_t(to));
}

TEST_CASE("A bus is silent once nothing writes to it any more", "[audio][bus]")
{
  Card card;
  auto& bus = card.bus("/bus", 2);
  bus.output_mapping = {0, 1};
  auto tap = std::make_shared<ossia::telemetry::meter_tap>();
  bus.meter = tap.get();

  card.tick([&] { bus.push_value(Card::constant(2, 0.5)); });
  CHECK(all(card.out_buffers[1], 0.5f));

  tap->pending.clear();
  for(int i = 0; i < 2; i++)
  {
    card.tick();
    CHECK(all(card.out_buffers[0], 0.f));
    CHECK(all(card.out_buffers[1], 0.f));
    for(float s : bus.audio[1])
      CHECK(s == 0.f);
  }
  CHECK(tap->pending.channels == 2);
  CHECK(tap->pending.peak[1] == 0.f);
  CHECK(tap->pending.frames == 2 * frames);
  CHECK(tap->pending.channel_frames[1] == 2 * frames);

  // Narrower than before: nothing is left on the other channel.
  card.tick([&] { bus.push_value(Card::constant(1, 0.25)); });
  CHECK(all(card.out_buffers[0], 0.25f));
  CHECK(all(card.out_buffers[1], 0.f));
  bus.meter = nullptr;
}

namespace
{
//! Without ports, as the states of a scenario: it runs before the others.
struct State final : ossia::graph_node
{
  std::function<void(int64_t)> f;
  int64_t runs{};
  std::string label() const noexcept override { return "state"; }
  void run(const ossia::token_request&, ossia::exec_state_facade) noexcept override
  {
    f(runs++);
  }
};
}

TEST_CASE("A state changes the gains of the tick it is in", "[audio][bus]")
{
  const bool parallel = GENERATE(false, true);
  Card c;
  c.in_buffers[0].fill(0.5f);
  auto& bus = c.bus("/fx", 1);
  auto& mic = c.bus("/mic", 1);
  bus.output_mapping = {1};
  mic.input_mapping = {0};
  Engine e{c, parallel};
  auto w = std::make_shared<Node>(1., 0., nullptr, &bus);
  auto r = std::make_shared<Node>(0., 0., &bus, nullptr);
  auto m = std::make_shared<Node>(0., 0., &mic, nullptr);
  auto s = std::make_shared<State>();
  s->f = [&](int64_t tick) {
    if(tick == 0)
    {
      bus.set_value(0.f);
      c.proto->audio_ins[0]->set_value(0.f);
    }
  };
  e.add({r, w, m});
  e.graph->add_node(s);
  s->request(ossia::token_request{});
  e.tick();

  // Muted from the first sample of the playback on
  CHECK(all(c.out_buffers[1], 0.f));
  CHECK(r->seen == 0.);
  CHECK(m->seen == 0.);
}

TEST_CASE("A gain changed by the graph at a sample applies from it", "[audio][bus]")
{
  Card c;
  c.in_buffers[0].fill(1.f);
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {1};
  ossia::execution_state st;
  st.register_device(&c.dev);
  st.apply_device_changes();
  st.bufferSize = 1;

  std::vector<double> read_bus, read_in;
  const auto play = [&](auto&& gains) {
    read_bus.clear();
    read_in.clear();
    c.tick([&] {
      for(int i = 0; i < frames; i++)
      {
        st.begin_tick();
        gains(i);
        st.apply_states();
        ossia::audio_vector v;
        const auto sent = Card::constant(1, 1., 1);
        bus.read_tick(v, &sent, false);
        read_bus.push_back(v[0][0]);
        CHECK(v[0].size() == 1);
        v.clear();
        c.proto->audio_ins[0]->clone_value(v);
        CHECK(v[0].size() == 1);
        read_in.push_back(v[0][0]);
        bus.push_value(sent);
        st.commit();
        st.advance_tick(1);
      }
    });
  };
  play([](int) { });
  play([&](int i) {
    const float g = i == 2 || i == 3 ? 0.f : 1.f;
    bus.set_value(g);
    c.proto->audio_ins[0]->set_value(g);
  });
  for(int i = 0; i < frames; i++)
  {
    INFO(i);
    const double g = i == 2 || i == 3 ? 0. : 1.;
    CHECK(c.out_buffers[1][i] == Catch::Approx(g));
    CHECK(read_bus[i] == Catch::Approx(g));
    CHECK(read_in[i] == Catch::Approx(g));
  }
}

namespace
{
//! One callback in ticks of one frame, as the Precise mode runs it.
void precise(Card& c, ossia::execution_state& st, const std::function<void(int)>& frame)
{
  c.tick([&] {
    for(int i = 0; i < frames; i++)
    {
      st.begin_tick();
      frame(i);
      st.commit();
      st.advance_tick(1);
    }
  });
}
}

TEST_CASE("The buses go through the master in ticks of one frame", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {1};
  ossia::execution_state st;
  st.register_device(&c.dev);
  st.apply_device_changes();
  st.bufferSize = 1;
  const auto send = [&](int) { bus.push_value(Card::constant(1, 1., 1)); };

  precise(c, st, send);
  CHECK(all(c.out_buffers[1], 1.f));

  c.proto->audio_outs[1]->set_value(0.5f);
  precise(c, st, send);
  CHECK(climbs(c.out_buffers[1], 1.f, 0.5f));

  c.proto->main_audio_out->set_value(0.f);
  precise(c, st, send);
  CHECK(climbs(c.out_buffers[1], 0.5f, 0.f));
  precise(c, st, send);
  CHECK(all(c.out_buffers[1], 0.f));
}

TEST_CASE("A fader moved between two buffers ramps in ticks of one frame", "[audio][bus]")
{
  Card c;
  c.in_buffers[0].fill(1.f);
  c.in_buffers[1].fill(1.f);
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {1};
  auto& mic = c.bus("/mic", 1);
  mic.input_mapping = {0};
  mic.output_mapping = {2};
  ossia::execution_state st;
  st.register_device(&c.dev);
  st.apply_device_changes();
  st.bufferSize = 1;

  std::array<float, frames> read_bus{}, read_in{};
  const auto play = [&] {
    precise(c, st, [&](int i) {
      ossia::audio_vector v;
      const auto sent = Card::constant(1, 1., 1);
      bus.read_tick(v, &sent, false);
      read_bus[i] = v[0][0];
      v.clear();
      c.proto->audio_ins[1]->clone_value(v);
      read_in[i] = v[0][0];
      bus.push_value(sent);
    });
  };
  play();
  bus.set_value(0.f);
  c.proto->audio_ins[0]->set_value(0.f);
  c.proto->audio_ins[1]->set_value(0.f);
  play();
  CHECK(climbs(c.out_buffers[1], 1.f, 0.f));
  CHECK(climbs(c.out_buffers[2], 1.f, 0.f));
  CHECK(climbs(read_bus, 1.f, 0.f));
  CHECK(climbs(read_in, 1.f, 0.f));
}

TEST_CASE("A mute that goes from a gain of the inputs to another stays silent", "[audio][bus]")
{
  Card c;
  c.in_buffers[0].fill(1.f);
  auto& mic = c.bus("/mic", 1);
  mic.input_mapping = {0};
  mic.output_mapping = {2};
  ossia::execution_state st;
  st.register_device(&c.dev);
  st.apply_device_changes();
  st.bufferSize = 1;
  auto& main = *c.proto->main_audio_in;
  auto& first = *c.proto->audio_ins[0];

  const bool one_part = GENERATE(false, true);
  float loudest{};
  const auto listen = [&] {
    for(const ossia::audio_parameter* p :
        std::initializer_list<ossia::audio_parameter*>{&main, &first, &mic})
    {
      ossia::audio_vector v;
      p->clone_value(v);
      for(double s : v[0])
        loudest = std::max(loudest, float(std::abs(s)));
    }
  };
  const auto play = [&] {
    if(one_part)
      c.tick(listen);
    else
      precise(c, st, [&](int) { listen(); });
  };
  main.set_value(0.f);
  play();
  main.set_value(1.f);
  first.set_value(0.f);
  loudest = 0.f;
  play();
  CHECK(loudest == 0.f);
  CHECK(all(c.out_buffers[2], 0.f));
  first.set_value(1.f);
  play();
  play();
  CHECK(loudest == 1.f);
}

TEST_CASE("An input gain written by the graph reaches its monitoring at once", "[audio][bus]")
{
  Card c;
  c.in_buffers[0].fill(1.f);
  auto& mic = c.bus("/mic", 1);
  mic.input_mapping = {0};
  mic.output_mapping = {1};
  auto& in = GENERATE(false, true) ? *c.proto->main_audio_in : *c.proto->audio_ins[0];
  ossia::execution_state st;
  st.register_device(&c.dev);
  st.apply_device_changes();
  const auto write = [&](float v) {
    ossia::value_port p;
    p.write_value(v, 0);
    st.insert(in, p);
  };

  SECTION("in one buffer")
  {
    st.bufferSize = frames;
    const auto play = [&](bool mute) {
      c.tick([&] {
        st.begin_tick();
        if(mute)
          write(0.f);
        st.commit();
      });
    };
    play(false);
    CHECK(all(c.out_buffers[1], 1.f));
    play(true);
    CHECK(climbs(c.out_buffers[1], 1.f, 0.f));
    play(false);
    CHECK(all(c.out_buffers[1], 0.f));
  }

  SECTION("in ticks of one frame")
  {
    st.bufferSize = 1;
    precise(c, st, [](int) { });
    precise(c, st, [&](int i) { write(i == 2 || i == 3 ? 0.f : 1.f); });
    for(int i = 0; i < frames; i++)
      CHECK(c.out_buffers[1][i] == Catch::Approx(i == 2 || i == 3 ? 0. : 1.));
  }
}

TEST_CASE("A shorter buffer leaves nothing in the next ones", "[audio][bus]")
{
  Card c;
  c.in_buffers[0].fill(1.f);
  auto& bus = c.bus("/fx", 1);
  bus.input_mapping = {0};
  bus.output_mapping = {1};
  const auto play = [&](int n, bool write) {
    auto st = c.state();
    st.frames = n;
    c.proto->setup_buffers(st);
    if(write)
      bus.push_value(Card::constant(1, 0., n));
    c.proto->finish_tick(st);
    c.proto->apply_main_gain(st);
  };
  play(frames, false);
  CHECK(all(c.out_buffers[1], 1.f));
  c.in_buffers[0].fill(0.f);
  play(frames / 2, false);
  play(frames, true);
  CHECK(all(c.out_buffers[1], 0.f));
}

TEST_CASE("A node only reads the frames that it runs", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  ossia::execution_state st;
  st.register_device(&c.dev);
  st.apply_device_changes();
  st.bufferSize = 1;
  precise(c, st, [&](int) {
    bus.push_value(Card::constant(1, 1., 1));
    CHECK(Card::read(bus)[0].size() == 1);
  });
}

TEST_CASE("The gains ramp without any card output", "[audio][bus]")
{
  Card c;
  c.in_buffers[0].fill(1.f);
  ossia::audio_vector v;
  const auto play = [&] {
    v.clear();
    auto st = c.state();
    st.n_out = 0;
    c.proto->setup_buffers(st);
    c.proto->audio_ins[0]->clone_value(v);
    c.proto->finish_tick(st);
  };
  play();
  c.proto->audio_ins[0]->set_value(0.f);
  play();
  CHECK(v[0][0] == Catch::Approx(1. - 1. / frames));
  play();
  CHECK(v[0][0] == Catch::Approx(0.));
}

TEST_CASE("Two parallel nodes joined by a bus and a delayed cable", "[audio][bus]")
{
  const bool swapped = GENERATE(false, true);
  Card c;
  auto& bus = c.bus("/fx", 1);
  Engine e{c, true};
  auto a = std::make_shared<Node>(1., 0., nullptr, &bus);
  auto b = std::make_shared<Node>(0., 1., &bus, nullptr);
  if(swapped)
    e.add({b, a});
  else
    e.add({a, b});
  // Back from the reader of the bus to its writer
  e.graph->connect(e.graph->allocate_edge(
      ossia::delayed_glutton_connection{ossia::audio_delay_line{}}, b->out, a->in, b, a));
  for(int i = 0; i < 4; i++)
  {
    e.tick();
    CHECK(b->seen == Catch::Approx(1.));
  }
}

TEST_CASE("Sorting by the buses leaves the cables as they are", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  Engine e{c};
  std::vector<std::shared_ptr<Node>> all;
  auto source = std::make_shared<Node>(0.5, 0., nullptr, nullptr);
  auto r = std::make_shared<Node>(0., 0., nullptr, nullptr);
  auto listen = new ossia::audio_inlet{bus};
  r->root_inputs().push_back(listen);
  all = {source, r};
  for(int i = 0; i < 20; i++)
    all.push_back(std::make_shared<Node>(1., 0., nullptr, &bus));
  e.add(all);
  auto cable = e.graph->allocate_edge(
      ossia::immediate_glutton_connection{}, source->out, r->in, source, r);
  e.graph->connect(cable);
  e.tick();
  CHECK(r->seen == Catch::Approx(0.5));

  e.graph->disconnect(cable);
  e.tick();
  CHECK(r->seen == Catch::Approx(0.));
  auto* graph = dynamic_cast<ossia::graph_base*>(e.graph.get());
  REQUIRE(graph);
  CHECK(boost::num_edges(graph->m_graph) == 0);
}

TEST_CASE("The nodes that only send to the device are mixed as the others", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};
  const ossia::tick_setup_options commit{
      .commit = GENERATE(
          ossia::tick_setup_options::Merged, ossia::tick_setup_options::DirectThreaded)};
  Engine e{c, true, commit};
  std::vector<std::shared_ptr<Node>> all;
  for(int i = 0; i < 16; i++)
  {
    all.push_back(std::make_shared<Node>(0.25, 0., nullptr, &bus));
    if(i % 2)
      all.back()->out->scope = ossia::port::scope_t::global;
  }
  auto r = std::make_shared<Node>(0., 0., &bus, nullptr);
  all.push_back(r);
  e.add(all);
  for(int i = 0; i < 20; i++)
  {
    e.tick();
    CHECK(r->seen == Catch::Approx(4.));
    CHECK(::all(c.out_buffers[0], 4.f));
  }
}

TEST_CASE("An address that a cable replaces does not order the nodes", "[audio][bus]")
{
  Card c;
  auto& x = c.bus("/x", 1);
  auto& y = c.bus("/y", 1);
  Engine e{c};
  auto a = std::make_shared<Node>(0., 1., &x, &y);
  auto b = std::make_shared<Node>(0., 1., &y, &x);
  auto source = std::make_shared<Node>(1., 0., nullptr, nullptr);
  e.add({a, b, source});
  e.graph->connect(e.graph->allocate_edge(
      ossia::immediate_strict_connection{}, source->out, b->in, source, b));
  e.tick();
  CHECK(b->seen == Catch::Approx(1.));
  CHECK(a->seen == Catch::Approx(1.));
}

TEST_CASE("An address read when a cable has no source orders the nodes", "[audio][bus]")
{
  const bool swapped = GENERATE(false, true);
  Card c;
  auto& bus = c.bus("/fx", 1);
  Engine e{c};
  auto w = std::make_shared<Node>(1., 0., nullptr, &bus);
  auto r = std::make_shared<Node>(0., 0., &bus, nullptr);
  auto strict = std::make_shared<Node>(0.5, 0., nullptr, nullptr);
  auto off = std::make_shared<Node>(4., 0., nullptr, nullptr);
  if(swapped)
    e.add({r, w, strict});
  else
    e.add({w, r, strict});
  e.graph->add_node(off);
  e.graph->connect(e.graph->allocate_edge(
      ossia::immediate_strict_connection{}, strict->out, r->in, strict, r));
  e.graph->connect(e.graph->allocate_edge(
      ossia::immediate_glutton_connection{}, off->out, r->in, off, r));
  for(int i = 0; i < 2; i++)
  {
    e.tick();
    CHECK(r->seen == Catch::Approx(1.5));
  }
}

TEST_CASE("An outlet that never writes to its address makes no loop", "[audio][bus]")
{
  Card c;
  auto& x = c.bus("/x", 1);
  auto& y = c.bus("/y", 1);
  Engine e{c};
  auto a = std::make_shared<Node>(0., 1., &x, &y);
  auto b = std::make_shared<Node>(1., 1., &y, &x);
  auto sink = std::make_shared<Node>(0., 1., nullptr, nullptr);
  e.add({a, b, sink});
  e.graph->connect(e.graph->allocate_edge(
      ossia::immediate_strict_connection{}, a->out, sink->in, a, sink));
  for(int i = 0; i < 2; i++)
  {
    e.tick();
    CHECK(b->seen == Catch::Approx(0.));
    CHECK(a->seen == Catch::Approx(1.));
    CHECK(sink->seen == Catch::Approx(1.));
  }
}

TEST_CASE("A bus that comes to match an address orders the nodes", "[audio][bus]")
{
  const bool swapped = GENERATE(false, true);
  const bool deferred = GENERATE(false, true);
  const bool renamed = GENERATE(false, true);
  const ossia::tick_setup_options commit{
      .commit = GENERATE(
          ossia::tick_setup_options::Merged, ossia::tick_setup_options::DirectThreaded)};
  Card c;
  c.proto->defer_port_changes(deferred);
  Engine e{c, GENERATE(false, true), commit};
  auto path = ossia::traversal::make_path("audio:/send.*");
  REQUIRE(path);
  auto w = std::make_shared<Node>(1., 0., nullptr, nullptr);
  w->out->address = *path;
  auto r = std::make_shared<Node>(0., 0., nullptr, nullptr);
  r->in->address = *path;
  if(swapped)
    e.add({r, w});
  else
    e.add({w, r});
  auto& bus = c.bus("/fx", 1);
  auto ports = c.proto->current_ports();
  c.proto->swap_ports(ports);
  e.tick();
  CHECK(r->seen == Catch::Approx(0.));

  if(renamed)
  {
    bus.get_node().set_name("send.1");
  }
  else
  {
    c.bus("/send.1", 1);
    ports = c.proto->current_ports();
    c.proto->swap_ports(ports);
  }
  for(int i = 0; i < 2; i++)
  {
    e.tick();
    CHECK(r->seen == Catch::Approx(1.));
  }
}

TEST_CASE("A pattern that also matches a value reads the buses", "[audio][bus]")
{
  Card c;
  Engine e{c, false, {.commit = ossia::tick_setup_options::Merged}};
  auto& bus = c.bus("/send.1", 1);
  ossia::net::create_node(c.dev.get_root_node(), "/send.2")
      .create_parameter(ossia::val_type::FLOAT);
  auto path = ossia::traversal::make_path("audio:/send.*");
  REQUIRE(path);
  const bool written = GENERATE(false, true);
  auto w = std::make_shared<Node>(1., 0., nullptr, written ? &bus : nullptr);
  auto r = std::make_shared<Node>(0., 0., nullptr, nullptr);
  r->in->address = *path;
  e.add({r, w});
  e.tick();
  CHECK(r->seen == Catch::Approx(written ? 1. : 0.));
}

TEST_CASE("Only the looped bus of a port that sends to several is delayed", "[audio][bus]")
{
  Card c;
  auto& x = c.bus("/send.1", 1);
  auto& y = c.bus("/send.2", 1);
  x.output_mapping = {0};
  Engine e{c};
  auto a = std::make_shared<Node>(1., 0., &x, nullptr);
  auto path = ossia::traversal::make_path("audio:/send.*");
  REQUIRE(path);
  a->out->address = *path;
  // Its own loop is on the other bus
  auto b = std::make_shared<Node>(0., 0., &y, &y);
  e.add({a, b});
  e.tick();
  REQUIRE(all(c.out_buffers[0], 1.f));
  CHECK(b->seen == Catch::Approx(1.));
}

TEST_CASE("A bus removed while the audio runs is no longer walked", "[audio][bus]")
{
  Card c;
  auto& kept = c.bus("/kept", 1);
  kept.output_mapping = {0};
  c.proto->defer_port_changes(true);
  auto& gone = c.bus("/gone", 1);
  gone.output_mapping = {1};
  auto ports = c.proto->current_ports();
  c.proto->swap_ports(ports);
  const auto play = [&](bool both) {
    c.tick([&] {
      kept.push_value(Card::constant(1, 1.));
      if(both)
        gone.push_value(Card::constant(1, 1.));
    });
  };
  play(true);
  CHECK(all(c.out_buffers[1], 1.f));

  // Off the list first, still there for the callback until the swap
  c.proto->unregister_parameter(gone);
  play(true);
  CHECK(all(c.out_buffers[1], 1.f));
  ports = c.proto->current_ports();
  c.proto->swap_ports(ports);
  c.dev.get_root_node().remove_child("gone");
  play(false);
  CHECK(all(c.out_buffers[0], 1.f));
  CHECK(all(c.out_buffers[1], 0.f));
}

TEST_CASE("A loop does not go on in the next playback", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  {
    Engine e{c};
    e.add({std::make_shared<Node>(1., 0.5, &bus, &bus)});
    e.tick();
    e.tick();
    CHECK(e.nodes[0]->seen != 0.);
  }
  c.proto->reset_main_gain_ramp();
  Engine e{c};
  e.add({std::make_shared<Node>(0., 0.5, &bus, &bus)});
  for(int i = 0; i < 4; i++)
  {
    e.tick();
    CHECK(e.nodes[0]->seen == 0.);
  }
}
