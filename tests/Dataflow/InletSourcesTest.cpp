// What feeds an inlet: cables, its address, and what the scenes write in it.
// Each can be turned off, and those that are on are read together.

#include "../Network/TestUtils.hpp"

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph.hpp>
#include <ossia/dataflow/graph/graph_static.hpp>
#include <ossia/dataflow/graph_edge_helpers.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/inlet_watch.hpp>
#include <ossia/dataflow/port.hpp>

#include "include_catch.hpp"

#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <libremidi/ump_events.hpp>

#include <atomic>

using namespace ossia;

namespace
{
using values = std::vector<std::pair<int64_t, float>>;

struct source final : graph_node
{
  value_outlet* out = new value_outlet;
  values to_send;
  source() { m_outlets.push_back(out); }
  std::string label() const noexcept override { return "source"; }
  void run(const token_request&, exec_state_facade) noexcept override
  {
    for(auto [t, v] : to_send)
      out->data.write_value(v, t);
    to_send.clear();
  }
};

struct sink final : graph_node
{
  value_inlet* in = new value_inlet;
  values received;
  sink() { m_inlets.push_back(in); }
  std::string label() const noexcept override { return "sink"; }
  void run(const token_request&, exec_state_facade) noexcept override
  {
    for(const auto& v : in->data.get_data())
      received.emplace_back(v.timestamp, ossia::convert<float>(v.value));
  }
};

struct rig
{
  TestDevice dev;
  execution_state st;
  std::shared_ptr<graph_interface> g = make_graph({});
  std::shared_ptr<source> a = std::make_shared<source>(), b = std::make_shared<source>();
  std::shared_ptr<sink> s = std::make_shared<sink>();
  edge_ptr ca, cb;
  bool a_runs = true, s_runs = true;

  rig()
  {
    st.register_device(&dev.device);
    st.bufferSize = 64;
    st.apply_device_changes();
    g->add_node(a);
    g->add_node(b);
    g->add_node(s);
  }
  ~rig() { g->clear(); }

  void cable_a() { g->connect(ca = make_glutton_edge(*g, 0, 0, a, s)); }
  void cable_b() { g->connect(cb = make_glutton_edge(*g, 0, 0, b, s)); }

  void address(uint8_t flags)
  {
    s->in->address = dev.float_addr;
    st.set_address_use(*s->in, flags);
  }

  static constexpr uint8_t mixed = inlet::address_mixed | inlet::address_listened;

  values tick(std::optional<float> scene = {}, int64_t scene_date = 0)
  {
    st.begin_tick();
    st.samples_since_start += 64;
    if(scene)
      s->in->data.write_direct(*scene, scene_date, st.samples_since_start);
    token_request tok{0_tv, 64_tv, 0_tv, 0_tv, 1., {}, 120.};
    if(a_runs)
      a->request(tok);
    b->request(tok);
    if(s_runs)
      s->request(tok);
    s->received.clear();
    g->state(st);
    for(auto n : g->get_nodes())
      n->disable();
    st.commit();
    return s->received;
  }
};
}

TEST_CASE("Each source alone", "[inlet_sources]")
{
  rig r;
  SECTION("a cable")
  {
    r.cable_a();
    r.a->to_send = {{3, 1.f}};
    CHECK(r.tick() == values{{3, 1.f}});
  }
  SECTION("an address: its value, in each buffer")
  {
    r.address(inlet::address_default);
    r.dev.float_addr->push_value(2.f);
    CHECK(r.tick() == values{{0, 2.f}});
    CHECK(r.tick() == values{{0, 2.f}});
  }
  SECTION("the scenes")
  {
    CHECK(r.tick(3.f, 7) == values{{7, 3.f}});
    CHECK(r.tick() == values{});
  }
}

TEST_CASE("A cable and an address", "[inlet_sources]")
{
  rig r;
  r.cable_a();
  SECTION("By default the address is read while the source does not run")
  {
    r.address(inlet::address_default);
    r.dev.float_addr->push_value(2.f);
    r.a->to_send = {{3, 1.f}};
    CHECK(r.tick() == values{{3, 1.f}});
    CHECK(r.tick() == values{});
    r.a_runs = false;
    CHECK(r.tick() == values{{0, 2.f}});
  }
  SECTION("Mixed, the most recent value comes last")
  {
    r.address(rig::mixed);
    CHECK(r.tick().size() == 1);
    r.a->to_send = {{3, 1.f}};
    CHECK(r.tick() == values{{3, 1.f}});
    r.dev.float_addr->push_value(2.f);
    CHECK(r.tick() == values{{0, 2.f}});
    CHECK(r.tick() == values{});
    // Also when it is the same as before
    r.a->to_send = {{3, 1.f}};
    r.tick();
    r.dev.float_addr->push_value(2.f);
    CHECK(r.tick() == values{{0, 2.f}});
  }
  SECTION("Mixed, at the same sample the cable comes last")
  {
    r.address(rig::mixed);
    r.tick();
    r.a->to_send = {{0, 1.f}};
    r.dev.float_addr->push_value(2.f);
    CHECK(r.tick() == values{{0, 2.f}, {0, 1.f}});
  }
  SECTION("Mixed, what the score writes to the address is not received twice")
  {
    r.address(rig::mixed);
    r.b->out->address = r.dev.float_addr;
    r.tick();
    r.b->to_send = {{5, 4.f}};
    r.a->to_send = {{9, 1.f}};
    CHECK(r.tick() == values{{5, 4.f}, {9, 1.f}});
    CHECK(r.tick() == values{});
    r.dev.float_addr->push_value(6.f);
    CHECK(r.tick() == values{{0, 6.f}});
  }
  SECTION("Turned off and on")
  {
    r.address(rig::mixed);
    r.tick();
    r.st.set_address_use(*r.s->in, rig::mixed | inlet::address_off);
    r.dev.float_addr->push_value(2.f);
    r.a->to_send = {{3, 1.f}};
    CHECK(r.tick() == values{{3, 1.f}});
    r.dev.float_addr->push_value(5.f);
    CHECK(r.tick() == values{});
    // Its value now, not those it missed
    r.st.set_address_use(*r.s->in, rig::mixed);
    CHECK(r.tick() == values{{0, 5.f}});
  }
}

TEST_CASE("The scenes with the others", "[inlet_sources]")
{
  rig r;
  SECTION("and an address")
  {
    r.address(rig::mixed);
    r.tick();
    CHECK(r.tick(3.f, 7) == values{{7, 3.f}});
    CHECK(r.tick() == values{});
    r.dev.float_addr->push_value(2.f);
    CHECK(r.tick(3.f, 7) == values{{0, 2.f}, {7, 3.f}});
    r.dev.float_addr->push_value(2.f);
    CHECK(r.tick(3.f, 0) == values{{0, 3.f}, {0, 2.f}});
  }
  SECTION("and a cable")
  {
    r.cable_a();
    r.a->to_send = {{7, 1.f}, {20, 2.f}};
    CHECK(r.tick(3.f, 7) == values{{7, 3.f}, {7, 1.f}, {20, 2.f}});
  }
}

TEST_CASE("Cables turned off and on", "[inlet_sources]")
{
  rig r;
  r.cable_a();
  r.cable_b();
  auto send = [&] {
    r.a->to_send = {{3, 1.f}};
    r.b->to_send = {{3, 2.f}};
    return r.tick();
  };
  CHECK(send() == values{{3, 1.f}, {3, 2.f}});
  r.cb->set_enabled(false);
  CHECK(send() == values{{3, 1.f}});
  r.cb->set_enabled(true);
  r.ca->set_enabled(false);
  CHECK(send() == values{{3, 2.f}});
  r.cb->set_enabled(false);
  CHECK(send() == values{});

  SECTION("The address is read when none is on")
  {
    r.address(inlet::address_default);
    r.dev.float_addr->push_value(8.f);
    CHECK(r.tick() == values{{0, 8.f}});
  }
  SECTION("The outlet writes to its address again")
  {
    r.a->out->address = r.dev.f1;
    send();
    CHECK(r.dev.f1->value() == ossia::value{1.f});
  }
  SECTION("They keep their order")
  {
    r.ca->set_order(1);
    r.cb->set_enabled(true);
    r.ca->set_enabled(true);
    CHECK(send() == values{{3, 2.f}, {3, 1.f}});
  }
  SECTION("Ports made anew keep them")
  {
    auto in = new value_inlet;
    recabler{r.s, r.g, {in}, {}}();
    r.s->in = in;
    r.ca->set_enabled(true);
    CHECK(send() == values{{3, 1.f}});
  }
  SECTION("Ports that go take them away")
  {
    recabler{r.s, r.g, {}, {}}();
    CHECK(r.g->edges_off(*r.s).empty());
    CHECK(!r.ca->in);
    // Too late
    r.ca->set_enabled(true);
    CHECK(r.a->out->targets.empty());
  }
  SECTION("Some ports go")
  {
    disconnect_off(*r.g, *r.a, [&](const port* p) { return p == r.s->in; });
    CHECK(r.g->edges_off(*r.s).size() == 2);
    disconnect_off(*r.g, *r.a, [&](const port* p) { return p == r.a->out; });
    CHECK(r.g->edges_off(*r.s) == decltype(r.g->edges_off(*r.s)){r.cb.get()});
  }
  SECTION("Of equal order, they take their place again")
  {
    r.ca->rank = 1;
    r.cb->rank = 2;
    r.cb->set_enabled(true);
    r.ca->set_enabled(true);
    CHECK(send() == values{{3, 1.f}, {3, 2.f}});
  }
  SECTION("Removed while off")
  {
    r.g->disconnect(r.ca);
    r.g->remove_node(r.b);
    CHECK(!r.cb->in);
    CHECK(r.tick() == values{});
  }
}

TEST_CASE("What a cable that is off does to the nodes depends on its type", "[inlet_sources][cables_off]")
{
  using strict = immediate_strict_connection;
  struct type
  {
    connection con;
    int late;
    bool source_runs, sink_runs;
  };
  const type types[]{
      {immediate_glutton_connection{}, 0, true, true},
      {delayed_glutton_connection{}, 0, true, true},
      {strict{}, 0, false, false},
      {strict{strict::inbound}, 0, false, true},
      {strict{strict::outbound}, 0, true, false},
      {delayed_strict_connection{}, 1, true, false}};
  const int i = GENERATE(range(0, 6));
  const bool before = GENERATE(true, false);
  CAPTURE(i, before);
  const auto& t = types[i];
  rig r;
  r.a->out->address = r.dev.f1;
  r.dev.f1->push_value(0.f);
  r.ca = r.g->allocate_edge(connection{t.con}, r.a->out, r.s->in, r.a, r.s);
  r.ca->off = before;
  r.g->connect(r.ca);
  r.cable_b();

  float value = 0.f;
  const auto send = [&] {
    value += 1.f;
    r.a->to_send = {{3, value}};
    r.b->to_send = {{5, 100.f}};
    return r.tick();
  };
  const auto written = [&] { return r.dev.f1->value() == ossia::value{value}; };
  const auto check_on = [&] {
    // A delayed strict cable needs something in its buffer to start
    if(t.late)
      send();
    const auto actual = send();
    CHECK(actual == values{{3, value - float(t.late)}, {5, 100.f}});
    CHECK(r.a->to_send.empty());
    CHECK(!written());
  };
  const auto check_off = [&] {
    for(int k = 0; k < 3; k++)
    {
      CHECK(send() == (t.sink_runs ? values{{5, 100.f}} : values{}));
      CHECK(r.a->to_send.empty() == t.source_runs);
      CHECK(written() == t.source_runs);
    }
  };
  if(!before)
    check_on();
  for(int k = 0; k < 2; k++)
  {
    r.ca->set_enabled(false);
    check_off();
    r.ca->set_enabled(true);
    check_on();
  }

  SECTION("with another cable on")
  {
    auto other = std::make_shared<sink>();
    r.g->add_node(other);
    r.g->connect(make_glutton_edge(*r.g, 0, 0, r.a, other));
    r.ca->set_enabled(false);
    const auto tick = [&] {
      other->received.clear();
      other->request(token_request{0_tv, 64_tv, 0_tv, 0_tv, 1., {}, 120.});
      return send();
    };
    CHECK(tick() == (t.sink_runs ? values{{5, 100.f}} : values{}));
    CHECK(other->received == (t.source_runs ? values{{3, value}} : values{}));
    CHECK(!written());
  }
  SECTION("ports made anew")
  {
    r.ca->set_enabled(false);
    auto in = new value_inlet;
    recabler{r.s, r.g, {in}, {}}();
    r.s->in = in;
    auto out = new value_outlet;
    out->address = r.dev.f1;
    recabler{r.a, r.g, {}, {out}}();
    r.a->out = out;
    check_off();
    r.ca->set_enabled(true);
    check_on();
  }
  SECTION("removed while off")
  {
    r.ca->set_enabled(false);
    r.g->disconnect(r.ca);
    CHECK(send() == values{{5, 100.f}});
    CHECK(written());
  }
  SECTION("the source is muted")
  {
    r.a->set_mute(true);
    r.ca->set_enabled(false);
    CHECK(send() == (t.sink_runs ? values{{5, 100.f}} : values{}));
    CHECK(!r.a->to_send.empty());
    r.a->set_mute(false);
    check_off();
  }
}

namespace
{
//! Says one more than what it gets, and when it ran.
struct counter final : graph_node
{
  value_inlet* in = new value_inlet;
  value_outlet* out = new value_outlet;
  std::atomic_int& clock;
  int ran{-1};
  float got{};
  explicit counter(std::atomic_int& c)
      : clock{c}
  {
    m_inlets.push_back(in);
    m_outlets.push_back(out);
  }
  std::string label() const noexcept override { return "counter"; }
  void run(const token_request&, exec_state_facade) noexcept override
  {
    ran = clock++;
    got = 0.f;
    for(const auto& v : in->data.get_data())
      got = ossia::convert<float>(v.value);
    out->data.write_value(got + 1.f, 0);
  }
};

//! Nodes that are not made in the order of their cables.
struct chain
{
  TestDevice dev;
  execution_state st;
  std::shared_ptr<graph_interface> g;
  std::atomic_int clock{};
  std::shared_ptr<counter> n[3];

  explicit chain(graph_setup_options opt = {}, bool reversed = false)
      : g{make_graph(opt)}
  {
    st.register_device(&dev.device);
    st.bufferSize = 64;
    st.apply_device_changes();
    for(auto& node : n)
      node = std::make_shared<counter>(clock);
    for(int i = 0; i < 3; i++)
      g->add_node(n[reversed ? 2 - i : i]);
  }
  ~chain() { g->clear(); }

  edge_ptr cable(int from, int to, bool on = true, connection c = immediate_glutton_connection{})
  {
    auto e = g->allocate_edge(std::move(c), n[from]->out, n[to]->in, n[from], n[to]);
    e->off = !on;
    g->connect(e);
    return e;
  }
  void tick()
  {
    clock = 0;
    st.begin_tick();
    st.samples_since_start += 64;
    for(auto& node : n)
    {
      node->ran = -1;
      node->request(token_request{0_tv, 64_tv, 0_tv, 0_tv, 1., {}, 120.});
    }
    g->state(st);
    for(auto node : g->get_nodes())
      node->disable();
    st.commit();
  }
  bool all() const
  {
    return ossia::all_of(n, [](const auto& node) { return node->ran >= 0; });
  }
};

graph_setup_options any_graph()
{
  graph_setup_options opt;
  opt.scheduling = decltype(opt.scheduling)(GENERATE(
      int(graph_setup_options::StaticFixed), int(graph_setup_options::StaticBFS),
      int(graph_setup_options::StaticTC), int(graph_setup_options::Dynamic)));
  opt.parallel = GENERATE(false, true);
  return opt;
}
}

TEST_CASE("A cable that is off does not make a cycle", "[inlet_sources][cables_off]")
{
  const auto opt = any_graph();
  const bool reversed = GENERATE(false, true);
  CAPTURE(int(opt.scheduling), opt.parallel, reversed);
  chain c{opt, reversed};
  auto there = c.cable(0, 1);
  auto back = c.cable(1, 0, false);
  for(int i = 0; i < 2; i++)
  {
    c.tick();
    REQUIRE(c.all());
    CHECK(c.n[0]->got == 0.f);
    CHECK(c.n[1]->got == 1.f);

    // The other way
    there->set_enabled(false);
    back->set_enabled(true);
    c.tick();
    REQUIRE(c.all());
    CHECK(c.n[0]->got == 1.f);
    CHECK(c.n[1]->got == 0.f);

    // Nothing can run with both, and everything does once one is off
    there->set_enabled(true);
    c.tick();
    if(opt.scheduling != graph_setup_options::Dynamic)
      CHECK(!c.all());
    back->set_enabled(false);
  }
}

TEST_CASE("A cable that is turned on carries what is made in that buffer", "[inlet_sources][cables_off]")
{
  const auto opt = any_graph();
  const bool reversed = GENERATE(false, true);
  CAPTURE(int(opt.scheduling), opt.parallel, reversed);
  chain c{opt, reversed};
  edge_ptr cables[]{c.cable(0, 1, false), c.cable(1, 2, false), c.cable(0, 2, false)};
  for(int i = 0; i < 16; i++)
  {
    for(int k = 0; k < 2; k++)
      cables[k]->set_enabled(i & (1 << k));
    CAPTURE(i);
    c.tick();
    REQUIRE(c.all());
    CHECK(c.n[0]->got == 0.f);
    CHECK(c.n[1]->got == ((i & 1) ? 1.f : 0.f));
    CHECK(c.n[2]->got == ((i & 2) ? c.n[1]->got + 1.f : 0.f));
  }
}

TEST_CASE("A cable that is off does not change the order of the nodes", "[inlet_sources][cables_off]")
{
  // A delayed cable is a buffer late or not according to it
  graph_setup_options opt;
  opt.parallel = GENERATE(false, true);
  const bool reversed = GENERATE(false, true);
  const int from = GENERATE(0, 1, 2), to = GENERATE(0, 1, 2);
  if(from == to)
    return;
  CAPTURE(opt.parallel, reversed, from, to);
  chain with{opt, reversed}, without{opt, reversed};
  with.cable(from, to, false);
  for(auto c : {&with, &without})
  {
    c->cable(0, 1, true, delayed_glutton_connection{});
    c->cable(1, 0, true, delayed_glutton_connection{});
    for(int i = 0; i < 4; i++)
      c->tick();
    REQUIRE(c->all());
  }
  for(int i : {0, 1})
    CHECK(with.n[i]->got == without.n[i]->got);
}

TEST_CASE("A cable that is off does not change what an address carries", "[inlet_sources][cables_off]")
{
  graph_setup_options opt;
  opt.scheduling
      = GENERATE(0, 1) ? graph_setup_options::StaticTC : graph_setup_options::StaticBFS;
  opt.parallel = GENERATE(false, true);
  const bool reversed = GENERATE(false, true);
  CAPTURE(int(opt.scheduling), opt.parallel, reversed);
  chain c{opt, reversed};
  c.cable(0, 1, false);
  c.n[1]->out->address = c.dev.float_addr;
  c.n[0]->in->address = c.dev.float_addr;
  c.g->mark_dirty();
  c.tick();
  REQUIRE(c.all());
  CHECK(c.n[1]->ran < c.n[0]->ran);
}

TEST_CASE("A delayed cable does not play what it held when it is turned on", "[inlet_sources]")
{
  rig r;
  r.g->connect(r.ca = make_delayed_glutton_edge(*r.g, 0, 0, r.a, r.s));
  r.a->to_send = {{1, 1.f}};
  CHECK(r.tick() == values{{1, 1.f}});

  r.a->to_send = {{1, 2.f}};
  r.s_runs = false;
  r.tick();
  r.s_runs = true;
  r.ca->set_enabled(false);
  CHECK(r.tick() == values{});

  r.ca->set_enabled(true);
  r.a->to_send = {{1, 3.f}};
  CHECK(r.tick() == values{{1, 3.f}});
}

TEST_CASE("The notes of a MIDI cable that is turned off are stopped", "[inlet_sources]")
{
  struct keyboard final : graph_node
  {
    midi_outlet* out = new midi_outlet;
    keyboard() { m_outlets.push_back(out); }
    std::string label() const noexcept override { return "keyboard"; }
  };
  struct synth final : graph_node
  {
    midi_inlet* in = new midi_inlet;
    synth() { m_inlets.push_back(in); }
    std::string label() const noexcept override { return "synth"; }
  };
  auto g = make_graph({});
  auto k = std::make_shared<keyboard>();
  auto s = std::make_shared<synth>();
  g->add_node(k);
  g->add_node(s);
  auto c = make_glutton_edge(*g, 0, 0, k, s);
  g->connect(c);
  const auto on = libremidi::from_midi1::note_on(1, 60, 100);
  k->out->held.track(on);
  c->set_enabled(false);
  REQUIRE(s->in->data.messages.size() == 1);
  CHECK((s->in->data.messages[0].get_status_code() & 0xF0) == 0x80);
  // Not a second time
  g->disconnect(c);
  CHECK(s->in->data.messages.size() == 1);
  g->clear();
}

TEST_CASE("A watched inlet tells what each source brought", "[inlet_sources]")
{
  rig r;
  r.cable_a();
  r.cable_b();
  r.address(rig::mixed);
  r.tick();

  using w = inlet_watch;
  std::vector<w::source> sources(4);
  sources[0].edge = r.ca.get();
  sources[1].edge = r.cb.get();
  sources[2].what = w::address;
  sources[3].what = w::direct;
  auto watch = std::make_shared<w>(sources);
  auto swapped = watch;
  r.s->in->watch(swapped);
  CHECK(!swapped);

  w::state st;
  r.tick();
  CHECK(!watch->read(st));

  r.a->to_send = {{9, 1.f}, {3, 0.5f}};
  r.b->to_send = {{5, 2.f}};
  CHECK(r.tick(3.f, 2) == values{{2, 3.f}, {3, 0.5f}, {5, 2.f}, {9, 1.f}});
  REQUIRE(watch->read(st));
  REQUIRE(st.sources.size() == 4);
  CHECK(st.current == 0);
  CHECK(st.sources[0].value == ossia::value{1.f});
  CHECK(st.sources[1].value == ossia::value{2.f});
  CHECK(!st.sources[2].any);
  CHECK(st.sources[3].value == ossia::value{3.f});

  r.dev.float_addr->push_value(6.f);
  r.tick();
  REQUIRE(watch->read(st));
  CHECK(st.current == 2);
  CHECK(st.sources[0].value == ossia::value{1.f});

  // At the same sample, the one that wins
  r.dev.float_addr->push_value(6.f);
  r.a->to_send = {{0, 1.f}};
  r.tick(3.f, 0);
  REQUIRE(watch->read(st));
  CHECK(st.current == 0);
}
