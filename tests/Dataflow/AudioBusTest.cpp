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
#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/generic/generic_device.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <functional>
#include <limits>
#include <memory>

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
