// What several cables bring to one inlet, and what leaves an interval through
// its node.

#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph.hpp>
#include <ossia/dataflow/graph/graph_static.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include <libremidi/ump_events.hpp>

#include "include_catch.hpp"

using namespace ossia;

namespace
{
using libremidi::from_midi1::note_off;
using libremidi::from_midi1::note_on;

libremidi::ump at(int64_t ts, libremidi::ump m)
{
  m.timestamp = ts;
  return m;
}
bool is_on(const libremidi::ump& m)
{
  return ((m.data[0] >> 20) & 0xF) == 9;
}

template <typename Port, typename Data>
struct source final : graph_node
{
  Port* out = new Port;
  std::vector<Data> next;

  source() { m_outlets.push_back(out); }
  std::string label() const noexcept override { return "source"; }
  void run(const token_request&, exec_state_facade) noexcept override
  {
    if constexpr(std::is_same_v<Port, midi_outlet>)
      for(auto& m : next)
        out->data.messages.push_back(m);
    else
      for(auto& [v, t] : next)
        out->data.write_value(v, t);
    next.clear();
  }
};
using midi_source = source<midi_outlet, libremidi::ump>;
using value_source = source<value_outlet, std::pair<ossia::value, int64_t>>;

template <typename Port>
struct sink final : graph_node
{
  Port* in = new Port;
  sink() { m_inlets.push_back(in); }
  std::string label() const noexcept override { return "sink"; }

  std::vector<libremidi::ump> messages;
  std::vector<std::pair<float, int64_t>> values;
  void run(const token_request&, exec_state_facade) noexcept override
  {
    if constexpr(std::is_same_v<Port, midi_inlet>)
      messages.assign(in->data.messages.begin(), in->data.messages.end());
    else
    {
      values.clear();
      for(auto& v : in->data.get_data())
        values.emplace_back(ossia::convert<float>(v.value), v.timestamp);
    }
  }
};

struct graph_fixture
{
  std::unique_ptr<ossia::tc_graph> gg = std::make_unique<ossia::tc_graph>();
  ossia::tc_graph& g = *gg;
  ossia::execution_state e;

  std::shared_ptr<graph_edge> connect(
      const node_ptr& a, outlet* out, const node_ptr& b, inlet* in, int order = 0)
  {
    auto edge = g.allocate_edge(immediate_glutton_connection{}, out, in, a, b);
    edge->order = order;
    g.connect(edge);
    return edge;
  }

  void run()
  {
    e.begin_tick();
    g.state(e);
    e.commit();
  }

  template <typename... Nodes>
  void tick(Nodes&... nodes)
  {
    (nodes->request(simple_token_request{0_tv, 512_tv}), ...);
    run();
  }
};
}

TEST_CASE("Values of several cables are in order of date", "[dataflow][merge]")
{
  graph_fixture f;
  auto a = std::make_shared<value_source>();
  auto b = std::make_shared<value_source>();
  auto c = std::make_shared<value_source>();
  auto s = std::make_shared<sink<value_inlet>>();
  f.connect(a, a->out, s, s->in);
  f.connect(b, b->out, s, s->in);
  auto last = f.connect(c, c->out, s, s->in);

  using list = std::vector<std::pair<float, int64_t>>;
  a->next = {{1.f, 0}, {2.f, 100}, {3.f, 300}};
  b->next = {{4.f, 50}, {5.f, 100}, {6.f, 511}};
  c->next = {{7.f, 400}, {8.f, 100}};
  f.tick(a, b, c, s);
  CHECK(
      s->values
      == list{
          {1.f, 0},
          {4.f, 50},
          {2.f, 100},
          {5.f, 100},
          {8.f, 100},
          {3.f, 300},
          {7.f, 400},
          {6.f, 511}});

  // The order of the cables decides at the same date.
  last->set_order(-1);
  a->next = {{1.f, 10}};
  b->next = {{2.f, 10}};
  c->next = {{3.f, 10}};
  f.tick(a, b, c, s);
  CHECK(s->values == list{{3.f, 10}, {1.f, 10}, {2.f, 10}});

  // Alone, a cable's values stay as they were written.
  f.g.disconnect(last);
  f.g.remove_node(b);
  a->next = {{1.f, 10}, {2.f, 5}};
  f.tick(a, s);
  CHECK(s->values == list{{1.f, 10}, {2.f, 5}});
}

TEST_CASE("Many values of two cables are merged like a stable sort", "[dataflow][merge]")
{
  graph_fixture f;
  auto a = std::make_shared<value_source>();
  auto b = std::make_shared<value_source>();
  auto s = std::make_shared<sink<value_inlet>>();
  f.connect(a, a->out, s, s->in);
  f.connect(b, b->out, s, s->in);

  unsigned r = 1;
  std::vector<std::pair<float, int64_t>> expected;
  float v = 0.f;
  for(auto* n : {a.get(), b.get()})
  {
    for(int i = 0; i < 500; i++)
    {
      r = r * 1103515245u + 12345u;
      const int64_t ts = (r >> 16) % 200;
      n->next.emplace_back(v, ts);
      expected.emplace_back(v, ts);
      v += 1.f;
    }
  }
  std::stable_sort(expected.begin(), expected.end(), [](auto& x, auto& y) {
    return x.second < y.second;
  });
  f.tick(a, b, s);
  CHECK(s->values == expected);
}

TEST_CASE("A note held by two cables stops with the last of them", "[dataflow][merge]")
{
  graph_fixture f;
  auto a = std::make_shared<midi_source>();
  auto b = std::make_shared<midi_source>();
  auto s = std::make_shared<sink<midi_inlet>>();
  f.connect(a, a->out, s, s->in);
  auto cable = f.connect(b, b->out, s, s->in);

  SECTION("In one buffer")
  {
    a->next = {at(0, note_on(0, 60, 100)), at(300, note_off(0, 60, 0))};
    b->next = {at(100, note_on(0, 60, 90)), at(400, note_off(0, 60, 0))};
    f.tick(a, b, s);
    REQUIRE(s->messages.size() == 3);
    CHECK(s->messages[0].timestamp == 0);
    CHECK(s->messages[1].timestamp == 100);
    CHECK(is_on(s->messages[1]));
    CHECK(s->messages[2].timestamp == 400);
    CHECK_FALSE(is_on(s->messages[2]));
  }

  SECTION("The one that started last stops first")
  {
    a->next = {at(0, note_on(0, 60, 100)), at(300, note_off(0, 60, 0))};
    b->next = {at(100, note_on(0, 60, 90)), at(200, note_off(0, 60, 0))};
    f.tick(a, b, s);
    REQUIRE(s->messages.size() == 3);
    CHECK(s->messages[2].timestamp == 300);
  }

  SECTION("One after the other, both stop")
  {
    a->next = {at(0, note_on(0, 60, 100)), at(100, note_off(0, 60, 0))};
    b->next = {at(200, note_on(0, 60, 90)), at(300, note_off(0, 60, 0))};
    f.tick(a, b, s);
    CHECK(s->messages.size() == 4);
  }

  SECTION("Over several buffers; other notes and channels are left alone")
  {
    a->next = {at(0, note_on(0, 60, 100)), at(0, note_on(1, 60, 100))};
    f.tick(a, b, s);
    b->next = {at(0, note_on(0, 60, 100))};
    f.tick(a, b, s);
    a->next = {at(5, note_off(0, 60, 0)), at(6, note_off(1, 60, 0))};
    f.tick(a, b, s);
    REQUIRE(s->messages.size() == 1);
    CHECK(s->messages[0].timestamp == 6);
    b->next = {at(7, note_off(0, 60, 0))};
    f.tick(a, b, s);
    REQUIRE(s->messages.size() == 1);
    CHECK(s->messages[0].timestamp == 7);
  }

  SECTION("A cable taken off stops only what it held alone")
  {
    a->next = {at(0, note_on(0, 60, 100))};
    b->next = {at(0, note_on(0, 60, 100)), at(0, note_on(0, 64, 100))};
    f.tick(a, b, s);
    f.g.disconnect(cable);
    f.tick(a, b, s);
    REQUIRE(s->messages.size() == 1);
    CHECK(((s->messages[0].data[0] >> 8) & 0x7F) == 64);
    a->next = {at(3, note_off(0, 60, 0))};
    f.tick(a, b, s);
    CHECK(s->messages.size() == 1);
  }

  SECTION("A cable added while a note sounds counts it")
  {
    auto c = std::make_shared<midi_source>();
    f.g.disconnect(cable);
    a->next = {at(0, note_on(0, 60, 100))};
    f.tick(a, s);
    f.connect(c, c->out, s, s->in);
    c->next = {at(0, note_on(0, 60, 100))};
    f.tick(a, c, s);
    c->next = {at(9, note_off(0, 60, 0))};
    f.tick(a, c, s);
    CHECK(s->messages.empty());
    a->next = {at(9, note_off(0, 60, 0))};
    f.tick(a, c, s);
    CHECK(s->messages.size() == 1);
  }

  SECTION("A source that stops, stopped by the graph")
  {
    a->next = {at(0, note_on(0, 60, 100))};
    b->next = {at(0, note_on(0, 60, 100))};
    f.tick(a, b, s);
    a->request_note_release();
    f.tick(b, s);
    f.tick(b, s);
    CHECK(s->messages.empty());
    b->request_note_release();
    f.tick(s);
    f.tick(s);
    REQUIRE(s->messages.size() == 1);
    CHECK_FALSE(is_on(s->messages[0]));
  }
}

TEST_CASE("The first buffer of several cables starts with what they held before", "[dataflow][merge]")
{
  graph_fixture f;
  auto a = std::make_shared<midi_source>();
  auto b = std::make_shared<midi_source>();
  auto s = std::make_shared<sink<midi_inlet>>();
  auto first = f.connect(a, a->out, s, s->in, 0);
  const auto dates = [&] {
    std::vector<int64_t> res;
    for(auto& m : s->messages)
      res.push_back(m.timestamp);
    return res;
  };
  using list = std::vector<int64_t>;

  SECTION("Two new cables, one note after the other")
  {
    f.connect(b, b->out, s, s->in, 1);
    a->next = {at(10, note_on(0, 60, 100)), at(40, note_off(0, 60, 0))};
    b->next = {at(400, note_on(0, 60, 100))};
    f.tick(a, b, s);
    CHECK(dates() == list{10, 40, 400});
    b->next = {at(7, note_off(0, 60, 0))};
    f.tick(a, b, s);
    CHECK(dates() == list{7});
  }
  SECTION("A note that ends in the buffer where a second cable comes")
  {
    a->next = {at(0, note_on(0, 60, 100))};
    f.tick(a, s);
    f.connect(b, b->out, s, s->in, 1);
    a->next = {at(100, note_off(0, 60, 0))};
    b->next = {at(10, note_on(0, 60, 100)), at(20, note_off(0, 60, 0))};
    f.tick(a, b, s);
    CHECK(dates() == list{10, 100});
  }
  SECTION("Cables that change places, or a third one, forget nothing")
  {
    const bool swapped = GENERATE(false, true);
    f.connect(b, b->out, s, s->in, 1);
    auto c = std::make_shared<midi_source>();
    a->next = {at(0, note_on(0, 60, 100))};
    f.tick(a, b, s);
    if(swapped)
      first->set_order(2);
    else
      f.connect(c, c->out, s, s->in, -1);
    a->next = {at(40, note_off(0, 60, 0)), at(300, note_on(0, 60, 100))};
    b->next = {at(400, note_on(0, 60, 100)), at(450, note_off(0, 60, 0))};
    f.tick(a, b, c, s);
    CHECK(dates() == list{40, 300, 400});
    a->next = {at(5, note_off(0, 60, 0))};
    f.tick(a, b, c, s);
    CHECK(dates() == list{5});
  }
  SECTION("What a cable played alone is known when another one comes back")
  {
    auto second = f.connect(b, b->out, s, s->in, 1);
    a->next = {at(0, note_on(0, 60, 100))};
    f.tick(a, b, s);
    f.g.disconnect(second);
    a->next = {at(1, note_off(0, 60, 0))};
    f.tick(a, s);
    f.connect(b, b->out, s, s->in, 1);
    b->next = {at(2, note_on(0, 60, 100)), at(3, note_off(0, 60, 0))};
    f.tick(a, b, s);
    CHECK(dates() == list{2, 3});
  }
}

TEST_CASE("As many cables as wanted hold a note", "[dataflow][merge]")
{
  const int count = GENERATE(255, 256, 257, 300);
  graph_fixture f;
  auto s = std::make_shared<sink<midi_inlet>>();
  std::vector<std::shared_ptr<midi_source>> sources;
  std::vector<std::shared_ptr<graph_edge>> cables;
  for(int i = 0; i < count; i++)
  {
    auto& n = sources.emplace_back(std::make_shared<midi_source>());
    cables.push_back(f.connect(n, n->out, s, s->in, i));
  }
  const auto tick = [&] {
    for(auto& n : sources)
      n->request(simple_token_request{0_tv, 512_tv});
    f.tick(s);
  };
  for(auto& n : sources)
    n->next = {at(0, note_on(0, 60, 100))};
  tick();

  SECTION("They stop it")
  {
    for(int i = 0; i < count; i++)
      sources[i]->next = {at(i, note_off(0, 60, 0))};
    tick();
    REQUIRE(s->messages.size() == 1);
    CHECK(s->messages[0].timestamp == count - 1);
  }
  SECTION("They are taken off")
  {
    for(auto& c : cables)
      if(c != cables.front())
        f.g.disconnect(c);
    tick();
    CHECK(s->messages.empty());
    sources[0]->next = {at(0, note_off(0, 60, 0))};
    tick();
    CHECK(s->messages.size() == 1);
  }
  sources[0]->next = {at(5, note_on(0, 60, 100)), at(6, note_off(0, 60, 0))};
  tick();
  CHECK(s->messages.size() == 2);
}

TEST_CASE("A pedal held by two cables goes up with the last of them", "[dataflow][merge]")
{
  const int pedal = GENERATE(64, 66, 69);
  const bool midi1 = GENERATE(false, true);
  const auto press = [&](bool down, int64_t t) {
    libremidi::ump m;
    if(midi1)
      m.data[0] = uint32_t(cmidi2_ump_midi1_cc(0, 3, pedal, down ? 127 : 0));
    else
      cmidi2_reverse(cmidi2_ump_midi2_cc(0, 3, pedal, down ? 0xFFFFFFFFu : 0u), m.data);
    m.timestamp = t;
    return m;
  };
  graph_fixture f;
  auto a = std::make_shared<midi_source>();
  auto b = std::make_shared<midi_source>();
  auto s = std::make_shared<sink<midi_inlet>>();
  f.connect(a, a->out, s, s->in, 0);
  auto cable = f.connect(b, b->out, s, s->in, 1);
  a->next = {press(true, 0)};
  b->next = {press(true, 0)};
  f.tick(a, b, s);
  CHECK(s->messages.size() == 2);

  a->next = {press(false, 10)};
  f.tick(a, b, s);
  CHECK(s->messages.empty());
  SECTION("Let go")
  {
    b->next = {press(false, 20)};
    f.tick(a, b, s);
  }
  SECTION("Taken off")
  {
    f.g.disconnect(cable);
    f.tick(a, s);
  }
  SECTION("Stopped by the graph")
  {
    b->request_note_release();
    f.tick(a, s);
    f.tick(a, s);
  }
  REQUIRE(s->messages.size() == 1);
  CHECK(s->messages[0].data[0] == press(false, 0).data[0]);
}

TEST_CASE("Two cables that hold the same key in two UMP groups", "[dataflow][merge][groups]")
{
  // A note, or a pedal
  const int pedal = GENERATE(-1, 64, 66, 69);
  const bool midi1 = GENERATE(false, true);
  const auto press = [&](int group, bool down, int64_t t) {
    libremidi::ump m;
    if(pedal < 0)
      m = midi1 ? libremidi::ump{} : down ? note_on(3, 60, 100) : note_off(3, 60, 0);
    if(pedal < 0 && midi1)
      m.data[0] = uint32_t(
          down ? cmidi2_ump_midi1_note_on(0, 3, 60, 100)
               : cmidi2_ump_midi1_note_off(0, 3, 60, 0));
    else if(pedal >= 0 && midi1)
      m.data[0] = uint32_t(cmidi2_ump_midi1_cc(0, 3, pedal, down ? 127 : 0));
    else if(pedal >= 0)
      cmidi2_reverse(cmidi2_ump_midi2_cc(0, 3, pedal, down ? 0xFFFFFFFFu : 0u), m.data);
    m.data[0] = (m.data[0] & 0xF0FFFFFFu) | uint32_t(group) << 24;
    m.timestamp = t;
    return m;
  };
  graph_fixture f;
  auto a = std::make_shared<midi_source>();
  auto b = std::make_shared<midi_source>();
  auto s = std::make_shared<sink<midi_inlet>>();
  f.connect(a, a->out, s, s->in, 0);
  const auto is = [&](const libremidi::ump& m, int group) {
    return m.data[0] == press(group, false, 0).data[0];
  };

  SECTION("Each one ends")
  {
    f.connect(b, b->out, s, s->in, 1);
    a->next = {press(0, true, 0)};
    b->next = {press(1, true, 0)};
    f.tick(a, b, s);
    CHECK(s->messages.size() == 2);
    a->next = {press(0, false, 10)};
    f.tick(a, b, s);
    REQUIRE(s->messages.size() == 1);
    CHECK(is(s->messages[0], 0));
    b->next = {press(1, false, 10)};
    f.tick(a, b, s);
    REQUIRE(s->messages.size() == 1);
    CHECK(is(s->messages[0], 1));
  }
  SECTION("One is taken off")
  {
    auto cable = f.connect(b, b->out, s, s->in, 1);
    a->next = {press(0, true, 0)};
    b->next = {press(1, true, 0)};
    f.tick(a, b, s);
    f.g.disconnect(cable);
    f.tick(a, s);
    REQUIRE(s->messages.size() == 1);
    CHECK(is(s->messages[0], 1));
    a->next = {press(0, false, 10)};
    f.tick(a, s);
    REQUIRE(s->messages.size() == 1);
    CHECK(is(s->messages[0], 0));
  }
  SECTION("One joins while the other one holds")
  {
    a->next = {press(0, true, 0)};
    f.tick(a, s);
    f.connect(b, b->out, s, s->in, 1);
    b->next = {press(1, true, 0), press(1, false, 5)};
    f.tick(a, b, s);
    REQUIRE(s->messages.size() == 2);
    CHECK(is(s->messages[1], 1));
    b->next = {press(0, true, 0), press(0, false, 5)};
    f.tick(a, b, s);
    CHECK(s->messages.size() == 1);
    a->next = {press(0, false, 10)};
    f.tick(a, b, s);
    REQUIRE(s->messages.size() == 1);
    CHECK(is(s->messages[0], 0));
  }
  SECTION("Both come from one of the cables")
  {
    auto cable = f.connect(b, b->out, s, s->in, 1);
    b->next = {press(0, true, 0), press(1, true, 0), press(0, false, 5)};
    f.tick(a, b, s);
    REQUIRE(s->messages.size() == 3);
    f.g.disconnect(cable);
    f.tick(a, s);
    REQUIRE(s->messages.size() == 1);
    CHECK(is(s->messages[0], 1));
  }
}

TEST_CASE("Ports forwarded one to one", "[dataflow][forward]")
{
  graph_fixture f;
  auto m = std::make_shared<midi_source>();
  auto v = std::make_shared<value_source>();
  auto ms = std::make_shared<sink<midi_inlet>>();
  auto vs = std::make_shared<sink<value_inlet>>();
  auto fw = std::make_shared<nodes::port_forward_node>();
  auto vin = new value_inlet;
  auto vout = new value_outlet;
  auto min = new midi_inlet;
  auto mout = new midi_outlet;
  auto tin = new texture_inlet;
  auto tout = new texture_outlet;
  fw->add(vin, vout);
  fw->add(min, mout);
  fw->add(tin, tout);
  f.connect(m, m->out, fw, min);
  f.connect(v, v->out, fw, vin);
  f.connect(fw, mout, ms, ms->in);
  f.connect(fw, vout, vs, vs->in);

  // As through a cable, also when what is written and what is read have ranges.
  v->out->data.domain = make_domain(0.f, 1.f);
  vs->in->data.domain = make_domain(0.f, 100.f);

  m->next = {at(488, note_on(0, 60, 100))};
  v->next = {{0.5f, 488}};
  // Two requests in one buffer: once each.
  fw->request(simple_token_request{0_tv, 1_tv});
  f.tick(m, v, fw, ms, vs);
  REQUIRE(ms->messages.size() == 1);
  CHECK(ms->messages[0].timestamp == 488);
  REQUIRE(vs->values.size() == 1);
  CHECK(vs->values[0] == std::pair<float, int64_t>{50.f, 488});
  CHECK(fw->forwarded_inlet(*tout) == tin);
  CHECK(m->forwarded_inlet(*m->out) == nullptr);
}

namespace
{
//! root scenario > `outer` > `inner scenario` > `itv` > `src`
struct nested_fixture : graph_fixture
{
  std::shared_ptr<nodes::forward_node> root = std::make_shared<nodes::forward_node>();
  std::shared_ptr<scenario> sc = std::make_shared<scenario>();
  std::shared_ptr<time_interval> itv;
  std::shared_ptr<midi_source> src = std::make_shared<midi_source>();
  std::shared_ptr<sink<midi_inlet>> snk = std::make_shared<sink<midi_inlet>>();
  std::shared_ptr<nodes::interval> node;
  std::shared_ptr<nodes::forward_node> sc_node;

  nested_fixture()
  {
    auto end = std::make_shared<time_sync>();
    sc->add_time_sync(end);
    auto start = sc->get_start_time_sync();
    auto ev0 = *start->emplace(
        start->get_time_events().begin(), [](auto&&...) {},
        expressions::make_expression_true());
    auto ev1 = *end->emplace(
        end->get_time_events().begin(), [](auto&&...) {},
        expressions::make_expression_true());
    itv = time_interval::create({}, *ev0, *ev1, 10000_tv, 10000_tv, 10000_tv);
    sc->add_time_interval(itv);
    itv->add_time_process(std::make_shared<node_process>(src));
    node = std::static_pointer_cast<nodes::interval>(itv->node);
    sc_node = std::static_pointer_cast<nodes::forward_node>(sc->node);

    nodes::set_forward_parent(g, node, sc_node, 0);
    nodes::set_forward_parent(g, sc_node, root, 0);
  }

  void step(int64_t from, int64_t to)
  {
    token_request t{};
    t.prev_date = ossia::time_value{from};
    t.date = ossia::time_value{to};
    t.parent_duration = 100000_tv;
    t.speed = 1.;
    t.tempo = ossia::root_tempo;
    sc->state(t);
    sc_node->request(t);
    root->request(t);
    snk->request(t);
    run();
  }
};
}

TEST_CASE("A note leaves a nested interval in the buffer it is played", "[forward]")
{
  nested_fixture f;
  // Nothing goes up until something is connected at the bottom
  CHECK(!f.node->more);
  CHECK(f.node->root_inputs().size() == 1);
  CHECK(f.node->root_outputs().size() == 1);
  auto stock = nodes::forward_ports::make(3);
  nodes::connect_forward(f.g, f.src, *f.src->out, f.node, 0, stock);
  CHECK(!stock);
  REQUIRE(f.node->more);
  REQUIRE(f.sc_node->more);
  REQUIRE(f.root->more);
  CHECK(f.node->more->midi_out.targets.size() == 1);
  CHECK(f.sc_node->more->midi_out.targets.size() == 1);
  CHECK(f.node->more->texture_out.targets.empty());
  f.connect(f.root, &f.root->more->midi_out, f.snk, f.snk->in);
  f.sc->start();

  f.src->next = {at(488, note_on(0, 60, 100))};
  f.step(0, 512);
  REQUIRE(f.snk->messages.size() == 1);
  CHECK(f.snk->messages[0].timestamp == 488);
  CHECK(is_on(f.snk->messages[0]));

  SECTION("Stopped, its note is stopped")
  {
    f.itv->stop();
    int offs = 0;
    for(int i = 1; i < 4; i++)
    {
      token_request t{};
      f.root->request(t);
      f.sc_node->request(t);
      f.snk->request(t);
      f.run();
      for(auto& m : f.snk->messages)
        offs += !is_on(m);
    }
    CHECK(offs == 1);
  }
  SECTION("Muted, its note is stopped")
  {
    f.itv->mute(true);
    int offs = 0;
    for(int i = 1; i < 5; i++)
    {
      f.step(i * 512, i * 512 + 512);
      for(auto& m : f.snk->messages)
        offs += !is_on(m);
    }
    CHECK(offs == 1);
  }
  SECTION("Kept in the interval, it does not leave")
  {
    nodes::set_forwards(f.g, f.sc_node, midi_port::which, false, stock);
    CHECK(f.sc_node->more->midi_out.targets.empty());
    f.src->next = {at(10, note_on(0, 62, 100))};
    f.step(512, 1024);
    for(auto& m : f.snk->messages)
      CHECK_FALSE(is_on(m));
    CHECK(nodes::set_forwards(f.g, f.sc_node, midi_port::which, true, stock));
    CHECK(f.sc_node->more->midi_out.targets.size() == 1);
  }
}

TEST_CASE("Textures are followed to what makes them, from bottom to top", "[forward]")
{
  graph_fixture f;
  struct maker final : graph_node
  {
    texture_outlet* out = new texture_outlet;
    maker() { m_outlets.push_back(out); }
    std::string label() const noexcept override { return "maker"; }
  };
  auto a = std::make_shared<maker>();
  auto b = std::make_shared<maker>();
  auto c = std::make_shared<maker>();
  auto itv = std::make_shared<nodes::interval>();
  auto root = std::make_shared<nodes::forward_node>();
  auto stock = nodes::forward_ports::make(2);
  nodes::connect_forward(f.g, a, *a->out, itv, 2, stock);
  // The ports of the parent wait for it
  CHECK(!stock);
  CHECK(itv->more->next);
  const auto spare = itv->more->next.get();
  nodes::connect_forward(f.g, b, *b->out, itv, 1, stock);
  // The parent comes after what is already connected
  nodes::set_forward_parent(f.g, itv, root, 5);
  CHECK(root->more.get() == spare);
  nodes::connect_forward(f.g, c, *c->out, root, 0, stock);

  const auto from = root->forwarded_inlet(root->more->texture_out);
  REQUIRE(from);
  REQUIRE(from->sources.size() == 2);
  CHECK(from->sources[0]->out_node == c);
  const auto below = itv->forwarded_inlet(*from->sources[1]->out);
  REQUIRE(below);
  REQUIRE(below->sources.size() == 2);
  CHECK(below->sources[0]->out_node == b);
  CHECK(below->sources[1]->out_node == a);

  nodes::connect_forward(f.g, a, *a->out, itv, 0, stock);
  CHECK(below->sources.size() == 2);
  CHECK(below->sources[0]->out_node == a);

  // Ports chosen by the editor replace those it did not know about
  const auto off_in = itv->more->texture_in.sources[1];
  off_in->set_enabled(false);
  const auto off_out = itv->more->texture_out.targets[0];
  off_out->set_enabled(false);
  auto chosen = std::make_unique<nodes::forward_ports>();
  const auto ports = chosen.get();
  const auto old = itv->set_ports(std::move(chosen), &f.g);
  CHECK(off_in->in == &ports->texture_in);
  CHECK(off_out->out == &ports->texture_out);
  off_in->set_enabled(true);
  off_out->set_enabled(true);
  CHECK(old);
  CHECK(itv->more.get() == ports);
  CHECK(itv->root_inputs().size() == 4);
  CHECK(itv->root_outputs().size() == 4);
  CHECK(old->texture_in.sources.empty());
  REQUIRE(ports->texture_in.sources.size() == 2);
  CHECK(ports->texture_in.sources[0]->in == &ports->texture_in);
  REQUIRE(ports->texture_out.targets.size() == 1);
  CHECK(ports->texture_out.targets[0]->out == &ports->texture_out);
}

TEST_CASE("Audio alone gives an interval no other port", "[forward]")
{
  graph_fixture f;
  auto itv = std::make_shared<nodes::interval>();
  auto sc = std::make_shared<nodes::scenario>();
  auto root = std::make_shared<nodes::forward_node>();
  nodes::set_forward_parent(f.g, itv, sc, 3);
  nodes::set_forward_parent(f.g, sc, root, 1);
  nodes::connect_forward(f.g, itv, itv->audio_out, sc);
  nodes::connect_forward(f.g, sc, sc->audio_out, root);
  std::unique_ptr<nodes::forward_ports> none;
  nodes::set_forwards(f.g, sc, midi_port::which, false, none);
  for(nodes::forward_node* n :
      std::initializer_list<nodes::forward_node*>{itv.get(), sc.get(), root.get()})
  {
    CHECK(!n->more);
    CHECK(n->root_inputs().size() == 1);
    CHECK(n->root_outputs().size() == 1);
  }
  CHECK(itv->audio_out.targets.size() == 1);
  CHECK(root->audio_in.sources.size() == 1);
}

TEST_CASE("Another parent only takes ports that were prepared", "[forward]")
{
  graph_fixture f;
  auto src = std::make_shared<midi_source>();
  auto bus = std::make_shared<nodes::forward_node>();
  auto before = std::make_shared<nodes::forward_node>();
  auto after = std::make_shared<nodes::forward_node>();
  auto root = std::make_shared<nodes::forward_node>();
  auto stock = nodes::forward_ports::make(2);
  nodes::set_forward_parent(f.g, bus, before, 0);
  nodes::set_forward_parent(f.g, after, root, 0);
  CHECK(nodes::connect_forward(f.g, src, *src->out, bus, 0, stock));
  REQUIRE(before->more);
  CHECK(!stock);
  CHECK(!before->more->next);

  // None left: it says so, and what is there stays as it is
  CHECK_FALSE(nodes::set_forward_parent(f.g, bus, after, 0));
  CHECK(!after->more);
  CHECK(bus->more->midi_out.targets.empty());

  // Enough for one of the two
  stock = nodes::forward_ports::make(1);
  CHECK_FALSE(nodes::set_forward_parent(f.g, bus, after, 0, stock));
  CHECK(after->more);
  CHECK(!root->more);

  stock = nodes::forward_ports::make(1);
  const auto given = stock.get();
  CHECK(nodes::set_forward_parent(f.g, bus, after, 0, stock));
  CHECK(root->more.get() == given);
  CHECK(bus->more->midi_out.targets.size() == 1);
  CHECK(after->more->midi_out.targets.size() == 1);
}
