// The scenes of an interval in the engine: where in the buffer they change,
// what the inlets that follow them get, and what a seek leaves.
//
// The root interval carries a 4/4 map with a quarter of 1000 flicks: a bar is
// 4000 flicks. A buffer is 128 samples of 10 flicks: the bar at 4000 is sample
// 16 of the fourth buffer.

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_utils.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/dataflow/nodes/timed_messages.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/expression/expression_atom.hpp>
#include <ossia/editor/expression/expression_pulse.hpp>
#include <ossia/editor/scenario/launch_trigger.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/base/node_functions.hpp>

#include "include_catch.hpp"

#include <functional>
#include <random>
#include <string>
#include <vector>

using namespace ossia;

namespace
{
constexpr int frames = 128;
constexpr int64_t flicks = 1280;

struct control_node final : graph_node
{
  value_inlet in;
  control_node() { m_inlets.push_back(&in); }
  ~control_node() override { m_inlets.clear(); }
  std::string label() const noexcept override { return "control"; }
};

struct written
{
  int64_t buffer;
  int64_t sample;
  float value;
  friend bool operator==(const written&, const written&) noexcept = default;
};

struct launcher final : time_process
{
  std::function<void(const token_request&)> on_state;
  bool after_scenes{true};
  int starts{}, stops{};
  void start() override { starts++; }
  void stop() override { stops++; }
  bool follows_scenes() const noexcept override { return after_scenes; }
  void state(const token_request& tk) override { on_state(tk); }
  void offset_impl(time_value) override { }
  void transport_impl(time_value) override { }
};

std::shared_ptr<time_event> add_event(time_sync& sync)
{
  auto e = std::make_shared<time_event>(
      time_event::exec_callback{}, sync, expressions::make_expression_true());
  sync.insert(sync.get_time_events().end(), e);
  return e;
}

struct fixture
{
  std::shared_ptr<execution_state> st = std::make_shared<execution_state>();
  std::shared_ptr<time_sync> root_start = std::make_shared<time_sync>();
  std::shared_ptr<time_sync> root_end = std::make_shared<time_sync>();
  std::shared_ptr<time_interval> root;
  std::shared_ptr<scenario> sc = std::make_shared<scenario>();
  std::shared_ptr<scene_clock> clock = std::make_shared<scene_clock>(st);
  std::vector<std::shared_ptr<graph_node>> nodes;
  int64_t buffer{};

  struct follower
  {
    std::shared_ptr<control_node> node;
    std::vector<written> got;
  };
  std::vector<std::unique_ptr<follower>> followers;

  fixture()
  {
    st->bufferSize = frames;
    auto rse = add_event(*root_start);
    auto ree = add_event(*root_end);
    root = time_interval::create({}, *rse, *ree, 1000000_tv, 1000000_tv, 1000000_tv);
    root->set_time_signature_map(
        time_signature_map{{time_value{}, time_signature{4, 4}}});
    root->set_quarter_duration(1000.);
    root->add_time_process(sc);
    root->set_scene_clock(clock);
    set_scenes({1, 2, 3});
  }

  void set_scenes(std::initializer_list<int32_t> ids)
  {
    std::vector<scene_clock::entry> v;
    for(auto id : ids)
      v.push_back({id, {}});
    clock->swap_scenes(v);
  }

  void set_late_tolerance(double seconds)
  {
    auto v = clock->scenes();
    for(auto& e : v)
      e.late_tolerance = seconds;
    clock->swap_scenes(v);
  }

  //! Holds 10 * scene in its inlet.
  follower& follow(time_interval& itv)
  {
    auto f = std::make_unique<follower>();
    f->node = std::make_shared<control_node>();
    nodes.push_back(f->node);
    itv.add_time_process(std::make_shared<node_process>(f->node));

    auto table = std::make_shared<scene_values>();
    for(int32_t s : {1, 2, 3})
      table->values.insert({s, float(10 * s)});
    auto fw = std::make_shared<scene_follower>();
    fw->target = {f->node, &f->node->in, nullptr};
    fw->table = table;
    clock->add_follower(fw);
    followers.push_back(std::move(f));
    return *followers.back();
  }

  time_event& start_event()
  {
    auto sync = sc->get_start_time_sync();
    if(sync->get_time_events().empty())
      add_event(*sync);
    return **sync->get_time_events().begin();
  }

  std::shared_ptr<time_interval>
  add_interval(time_event& start, int64_t duration, std::shared_ptr<time_event>* e = {})
  {
    auto end = std::make_shared<time_sync>();
    sc->add_time_sync(end);
    auto ev = add_event(*end);
    auto itv = time_interval::create(
        {}, start, *ev, time_value{duration}, time_value{duration},
        time_value{duration});
    sc->add_time_interval(itv);
    if(e)
      *e = ev;
    return itv;
  }

  std::shared_ptr<nodes::state_writer> add_state(time_event& ev)
  {
    auto writer = std::make_shared<nodes::state_writer>();
    writer->execution = st;
    nodes.push_back(writer);
    ev.add_time_process(std::make_shared<nodes::state_process>(writer));
    return writer;
  }

  scene_request launch(int32_t scene, double rate = 0.)
  {
    scene_request r;
    r.scene = scene;
    r.rate = rate;
    r.source = scene_source::gui;
    return r;
  }

  //! One buffer, the nodes reading their inlets after the temporal pass.
  void tick(int64_t length = flicks)
  {
    st->samples_since_start += frames;
    token_request parent;
    parent.start_sample = 0;
    parent.length_sample = frames;
    parent.speed = 1.;
    parent.tempo = 120.;
    root->tick(time_value{length}, parent);
    for(auto& f : followers)
    {
      if(f->node->requested_tokens.empty() || f->node->muted())
        continue;
      graph_util::init_node(*f->node, *st);
      for(const auto& v : f->node->in.data.get_data())
        f->got.push_back({buffer, v.timestamp, v.value.get<float>()});
      graph_util::teardown_node(*f->node, *st);
    }
    for(auto& n : nodes)
      n->disable();
    buffer++;
  }
};
using got = std::vector<written>;
}

TEST_CASE("A quantized scene starts on the bar, on its sample", "[scene_clock]")
{
  fixture f;
  auto& a = f.follow(*f.root);
  auto& b = f.follow(*f.root);
  auto& c = f.follow(*f.root);
  f.root->start();
  f.clock->request(f.launch(1));
  f.tick();
  CHECK(f.clock->current() == 1);
  f.clock->request(f.launch(2, 1.));
  f.tick();
  scene_snapshot waits;
  REQUIRE(f.clock->read(waits));
  CHECK(waits.pending == 2);
  const double left = waits.left;
  CHECK(left > 0.);
  CHECK(left <= 4.);
  f.tick();
  CHECK(f.clock->pending() == 2);
  REQUIRE(f.clock->read(waits));
  CHECK(waits.left < left);
  f.tick();
  CHECK(f.clock->pending() == -1);
  CHECK(f.clock->current() == 2);
  REQUIRE(f.clock->changes().size() == 1);
  CHECK(f.clock->changes()[0].sample == 16);
  CHECK(f.clock->changes()[0].date == 4000_tv);
  CHECK(f.clock->changes()[0].previous == 1);

  const got expected{{0, 0, 10.f}, {3, 16, 20.f}};
  CHECK(a.got == expected);
  CHECK(b.got == expected);
  CHECK(c.got == expected);

  scene_snapshot s;
  REQUIRE(f.clock->read(s));
  CHECK(s.current == 2);
  CHECK(s.pending == -1);
  CHECK(s.left < 0.);
  CHECK(s.source == scene_source::gui);
  CHECK_FALSE(f.clock->read(s));
}

TEST_CASE("The latest request wins, and relaunching is a change", "[scene_clock]")
{
  fixture f;
  auto& a = f.follow(*f.root);
  f.root->start();
  f.clock->request(f.launch(1, 1.));
  f.clock->request(f.launch(2, 1.));
  f.tick();
  CHECK(a.got == got{{0, 0, 20.f}});
  f.clock->request(f.launch(2));
  f.tick();
  CHECK(a.got == got{{0, 0, 20.f}, {1, 0, 20.f}});
  f.clock->request(f.launch(3, 1.));
  f.tick();
  auto r = f.launch(1);
  f.clock->request(r);
  f.tick();
  CHECK(f.clock->current() == 1);
  for(int i = 0; i < 4; i++)
    f.tick();
  CHECK(f.clock->current() == 1);
  f.clock->request(f.launch(3, 1.));
  r.kind = scene_request::cancel;
  f.clock->request(r);
  for(int i = 0; i < 4; i++)
    f.tick();
  CHECK(f.clock->current() == 1);
}

TEST_CASE("A scene asked before the interval plays can be cancelled", "[scene_clock]")
{
  for(const double rate : {0., 1.})
  {
    fixture f;
    f.clock->request(f.launch(1, rate));
    auto r = f.launch(1);
    r.kind = scene_request::cancel;
    f.clock->request(r);
    f.root->start();
    for(int i = 0; i < 8; i++)
      f.tick();
    CHECK(f.clock->current() == -1);

    f.clock->request(f.launch(2, rate));
    f.clock->request(r);
    f.clock->request(f.launch(3, rate));
    for(int i = 0; i < 8; i++)
      f.tick();
    CHECK(f.clock->current() == 3);
  }
}

TEST_CASE("The latest request wins, however many there are", "[scene_clock]")
{
  fixture f;
  f.root->start();
  for(int i = 0; i < 40; i++)
    CHECK(f.clock->request(f.launch(1 + i % 2)));
  CHECK(f.clock->request(f.launch(3)));
  f.tick();
  CHECK(f.clock->current() == 3);
}

TEST_CASE("A trigger launches its scene as a request does", "[scene_clock][trigger]")
{
  net::generic_device dev{"dev"};
  auto& pad = *net::create_node(dev, "/pad").create_parameter(val_type::INT);
  auto& hit = *net::create_node(dev, "/hit").create_parameter(val_type::IMPULSE);

  fixture f;
  auto& a = f.follow(*f.root);
  const auto trigger = [](expression_ptr e) {
    auto t = std::make_shared<launch_trigger>();
    t->listen(std::move(e));
    return t;
  };
  const auto above = [&](int v) {
    return trigger(
        expressions::make_expression_atom(
            destination{pad}, expressions::comparator::GREATER, ossia::value{v}));
  };
  const auto t2 = above(10), t3 = trigger(
                                 expressions::make_expression_pulse(destination{hit}));
  double rate = 0.;
  const auto set = [&] {
    std::vector<scene_clock::entry> v{
        {.id = 1}, {.id = 2, .trigger = t2, .rate = rate}, {.id = 3, .trigger = t3}};
    f.clock->swap_scenes(v);
  };
  set();

  SECTION("each time it becomes true")
  {
    // Before the start
    hit.push_value(impulse{});
    f.root->start();
    f.tick();
    CHECK(f.clock->current() == -1);
    CHECK(t3->fired() == 0);
    pad.push_value(5);
    f.tick();
    CHECK(f.clock->current() == -1);
    pad.push_value(50);
    f.tick();
    pad.push_value(60);
    f.tick();
    CHECK(a.got == got{{2, 0, 20.f}});
    CHECK(t2->fired() == 1);
    hit.push_value(impulse{});
    f.tick();
    hit.push_value(impulse{});
    f.tick();
    CHECK(a.got == got{{2, 0, 20.f}, {4, 0, 30.f}, {5, 0, 30.f}});
    CHECK(t3->fired() == 2);

    scene_snapshot s;
    REQUIRE(f.clock->read(s));
    CHECK(s.source == scene_source::trigger);
    CHECK(s.refused == 0);
  }
  SECTION("on the grid, the latest wins")
  {
    rate = 1.;
    set();
    f.root->start();
    f.tick();
    pad.push_value(50);
    f.tick();
    CHECK(f.clock->current() == -1);
    CHECK(f.clock->pending() == 2);
    f.tick();
    f.tick();
    CHECK(a.got == got{{3, 16, 20.f}});

    pad.push_value(0);
    pad.push_value(50);
    f.tick();
    CHECK(f.clock->pending() == 2);
    hit.push_value(impulse{});
    f.tick();
    CHECK(f.clock->pending() == -1);
    CHECK(f.clock->current() == 3);
  }
  SECTION("a little late")
  {
    rate = 1.;
    set();
    f.set_late_tolerance(10.);
    f.root->start();
    f.tick();
    pad.push_value(50);
    f.tick();
    CHECK(a.got == got{{1, 0, 20.f}});
  }
}

TEST_CASE("Next and previous follow the order of the list", "[scene_clock]")
{
  fixture f;
  f.set_scenes({3, 1, 2});
  f.root->start();
  scene_request next, previous;
  next.kind = scene_request::next;
  previous.kind = scene_request::previous;
  f.clock->request(next);
  f.tick();
  CHECK(f.clock->current() == 3);
  f.clock->request(next);
  f.clock->request(next);
  f.tick();
  CHECK(f.clock->current() == 2);
  f.clock->request(next);
  f.tick();
  CHECK(f.clock->current() == 2);
  CHECK(f.clock->changes().empty());
  f.clock->request(previous);
  f.tick();
  CHECK(f.clock->current() == 1);
  // While one is waiting, the next is the one after it.
  next.rate = previous.rate = 1.;
  f.clock->request(previous);
  f.clock->request(next);
  f.tick();
  CHECK((f.clock->pending() == 1 || f.clock->current() == 1));
}

TEST_CASE(
    "Eight changes fit in a buffer: of the others, counted, the last one stays",
    "[scene_clock]")
{
  fixture f;
  auto process = std::make_shared<launcher>();
  process->after_scenes = false;
  process->on_state = [&](const token_request&) {
    if(f.buffer != 1)
      return;
    for(int i = 0; i < 10; i++)
    {
      auto r = f.launch(1 + i % 3);
      r.sample = 10 * i;
      f.clock->request(r);
    }
  };
  f.root->add_time_process(process);
  f.root->start();
  f.tick();
  f.tick();
  const auto& ch = f.clock->changes();
  REQUIRE(ch.size() == 8);
  for(int i = 0; i < 8; i++)
  {
    const int asked = i < 7 ? i : 9;
    CHECK(ch[i].sample == 10 * asked);
    CHECK(ch[i].scene == 1 + asked % 3);
    CHECK(ch[i].date.impl == flicks + 100 * asked);
  }
  CHECK(ch.back().previous == ch[6].scene);
  CHECK(f.clock->current() == 1);
  CHECK(f.clock->refused() == 2);
}

TEST_CASE(
    "A state asks for a scene in its own buffer, before the launchers run",
    "[scene_clock]")
{
  fixture f;
  auto& a = f.follow(*f.root);
  std::shared_ptr<time_event> ev;
  // 2000 flicks: sample 72 of the second buffer
  f.add_interval(f.start_event(), 2000, &ev);
  f.add_state(*ev)->scenes.push_back({f.clock, f.launch(2)});

  std::vector<int32_t> seen;
  auto process = std::make_shared<launcher>();
  process->on_state = [&](const token_request&) {
    for(auto& c : f.clock->changes())
      seen.push_back(c.sample);
  };
  f.root->add_time_process(process);
  f.root->start();
  for(int i = 0; i < 3; i++)
    f.tick();
  CHECK(a.got == got{{1, 72, 20.f}});
  CHECK(seen == std::vector<int32_t>{72});
}

TEST_CASE("States write controls at their own sample", "[scene_clock][state]")
{
  fixture f;
  auto& a = f.follow(*f.root);
  std::shared_ptr<time_event> e1, e2;
  auto& start = f.start_event();
  f.add_interval(start, 1500, &e1);
  f.add_interval(start, 2000, &e2);
  f.add_state(*e1)->inlets.push_back({{a.node, &a.node->in, nullptr}, 0.25f});
  f.add_state(*e2)->inlets.push_back({{a.node, &a.node->in, nullptr}, 0.5f});
  f.root->start();
  for(int i = 0; i < 3; i++)
    f.tick();
  CHECK(a.got == got{{1, 22, 0.25f}, {1, 72, 0.5f}});
}

TEST_CASE("A scene sends its own state last, and cannot relaunch itself",
          "[scene_clock][state]")
{
  fixture f;
  auto& a = f.follow(*f.root);
  auto writer = std::make_shared<nodes::state_writer>();
  writer->execution = f.st;
  writer->inlets.push_back({{a.node, &a.node->in, nullptr}, 0.5f});
  writer->scenes.push_back({f.clock, f.launch(1)});
  f.nodes.push_back(writer);
  std::vector<scene_clock::entry> v;
  v.push_back({1, {}});
  v.push_back({2, std::make_shared<nodes::state_process>(writer)});
  f.clock->swap_scenes(v);

  f.root->start();
  f.clock->request(f.launch(2));
  f.tick();
  CHECK(a.got == got{{0, 0, 20.f}, {0, 0, 0.5f}});
  CHECK(f.clock->refused() == 1);
  f.tick();
  CHECK(f.clock->current() == 2);
  f.clock->request(f.launch(2));
  f.tick();
  CHECK(a.got.size() == 4);
}

TEST_CASE(
    "Children get the changes in their own span: speed, loop, late start",
    "[scene_clock]")
{
  fixture f;
  auto& start = f.start_event();
  auto fast = f.add_interval(start, 100000);
  fast->set_speed(2.);
  auto& in_fast = f.follow(*fast);

  auto looping = f.add_interval(start, 100000);
  auto& in_loop = f.follow(*looping);
  auto& loop = *looping->get_time_processes().back();
  loop.set_loops(true);
  loop.set_loop_duration(300_tv);

  // Starts at 5000 flicks: sample 116 of the fourth buffer
  std::shared_ptr<time_event> at;
  f.add_interval(start, 5000, &at);
  auto late = f.add_interval(*at, 100000);
  auto& in_late = f.follow(*late);

  scene_span fast_span;
  auto process = std::make_shared<launcher>();
  process->on_state = [&](const token_request& tk) {
    if(f.buffer == 3)
      fast_span = f.clock->project(tk);
  };
  fast->add_time_process(process);
  fast->set_parent_scene_clock(f.clock);

  f.root->start();
  f.clock->request(f.launch(1));
  f.tick();
  f.clock->request(f.launch(2, 1.));
  for(int i = 0; i < 4; i++)
    f.tick();

  const got expected{{0, 0, 10.f}, {3, 16, 20.f}};
  CHECK(in_fast.got == expected);
  CHECK(in_loop.got == expected);
  CHECK(in_late.got == got{{3, 116, 20.f}});

  CHECK(fast_span.scene == 1);
  REQUIRE(fast_span.changes.size() == 1);
  CHECK(fast_span.changes[0].sample == 16);
  CHECK(fast_span.changes[0].date == 8000_tv);
}

TEST_CASE("A muted follower does not pile values up", "[scene_clock]")
{
  fixture f;
  auto& a = f.follow(*f.root);
  f.root->start();
  a.node->set_mute(true);
  for(int i = 0; i < 6; i++)
  {
    f.clock->request(f.launch(1 + i % 3));
    f.tick();
  }
  CHECK(a.node->in.data.get_data().size() == 1);
  a.node->set_mute(false);
  f.tick();
  REQUIRE(a.got.size() == 1);
  CHECK(a.got[0].value == 30.f);
}

TEST_CASE("A seek leaves the last scene asked for, once", "[scene_clock][seek]")
{
  fixture f;
  auto& a = f.follow(*f.root);
  auto& start = f.start_event();
  std::shared_ptr<time_event> e1, e2, e3;
  auto i1 = f.add_interval(start, 2000, &e1);
  f.add_interval(*e1, 3000, &e2);
  f.add_interval(*e2, 50000, &e3);
  f.add_state(*e1)->scenes.push_back({f.clock, f.launch(1)});
  scene_request next;
  next.kind = scene_request::next;
  f.add_state(*e2)->scenes.push_back({f.clock, next});

  int sent = 0;
  auto own = std::make_shared<launcher>();
  own->on_state = [&](const token_request&) { sent++; };
  std::vector<scene_clock::entry> v;
  v.push_back({1, own});
  v.push_back({2, own});
  v.push_back({3, own});
  f.clock->swap_scenes(v);

  SECTION("while playing")
  {
    f.root->start();
    f.clock->request(f.launch(3));
    f.tick();
    CHECK(f.clock->current() == 3);
    sent = 0;
    a.got.clear();
    const auto seek = GENERATE(
        &time_interval::offset, &time_interval::transport, &time_interval::loop_to);
    ((*f.root).*seek)(20000_tv);
    f.tick();
    CHECK(f.clock->current() == 2);
    CHECK(sent == 1);
    CHECK(a.got == got{{1, 0, 20.f}});
    f.root->transport(1000_tv);
    f.clock->request(f.launch(3));
    f.tick(500);
    CHECK(f.clock->current() == 3);
    f.root->transport(1000_tv);
    f.tick(500);
    CHECK(f.clock->current() == -1);
  }
  SECTION("in a silent scenario")
  {
    const bool bypass = GENERATE(false, true);
    bypass ? f.sc->bypass(true) : f.sc->mute(true);
    f.root->start();
    f.tick();
    f.root->transport(20000_tv);
    f.tick();
    f.root->offset(3000_tv);
    f.tick();
    CHECK(f.clock->current() == -1);
    CHECK(sent == 0);
  }
  SECTION("to start from there")
  {
    f.root->offset(3000_tv);
    f.root->start();
    f.tick(1000);
    CHECK(f.clock->current() == 1);
    CHECK(sent == 1);
    CHECK(a.got == got{{0, 0, 10.f}});
  }
}

TEST_CASE("A launch just after the bar can start at once", "[scene_clock]")
{
  fixture f;
  // A quarter is 1000 flicks, half a second at 120.
  f.set_late_tolerance(0.7);
  f.root->start();
  for(int i = 0; i < 4; i++)
    f.tick();
  // 5120: 1.12 quarters after the bar at 4000
  f.clock->request(f.launch(2, 1.));
  f.tick();
  CHECK(f.clock->current() == 2);
  // 6400: 2.4 quarters
  f.clock->request(f.launch(1, 1.));
  f.tick();
  CHECK(f.clock->pending() == 1);
}

TEST_CASE("Each scene has what its launches wait for", "[scene_clock]")
{
  fixture f;
  std::vector<scene_clock::entry> v{
      {.id = 1, .rate = 1.},
      {.id = 2, .rate = 0.},
      {.id = 3, .rate = 1., .late_tolerance = 0.7}};
  f.clock->swap_scenes(v);
  f.root->start();
  for(int i = 0; i < 4; i++)
    f.tick();
  // 1.12 quarters after the bar
  SECTION("the next bar")
  {
    f.clock->request(f.launch(1, -1.));
    f.tick();
    CHECK(f.clock->current() == -1);
    REQUIRE(f.clock->pending() == 1);
    CHECK(f.clock->waiting()->rate == 1.);
  }
  SECTION("nothing")
  {
    f.clock->request(f.launch(2, -1.));
    f.tick();
    CHECK(f.clock->current() == 2);
  }
  SECTION("the next bar, unless it is a little late")
  {
    f.clock->request(f.launch(3, -1.));
    f.tick();
    CHECK(f.clock->current() == 3);
  }
  SECTION("what is said wins")
  {
    f.clock->request(f.launch(1, 0.));
    f.tick();
    CHECK(f.clock->current() == 1);
    f.clock->request(f.launch(2, 1.));
    f.tick();
    CHECK(f.clock->pending() == 2);
  }
  SECTION("the one that is next")
  {
    scene_request next;
    next.kind = scene_request::next;
    next.rate = -1.;
    f.clock->request(next);
    f.tick();
    CHECK(f.clock->pending() == 1);
    f.clock->request(next);
    f.tick();
    CHECK(f.clock->current() == 2);
  }
}

TEST_CASE("Scenes that launch each other stop", "[scene_clock][state]")
{
  fixture f;
  auto itv = f.add_interval(f.start_event(), 100000);
  auto other = std::make_shared<scene_clock>(f.st);
  itv->set_scene_clock(other);

  const auto launches = [&](const std::shared_ptr<scene_clock>& clock, double rate) {
    auto writer = std::make_shared<nodes::state_writer>();
    writer->execution = f.st;
    f.nodes.push_back(writer);
    auto r = f.launch(1, rate);
    r.source = scene_source::state;
    writer->scenes.push_back({clock, r});
    return std::make_shared<nodes::state_process>(writer);
  };

  int changes = 0;
  const auto play = [&](int buffers) {
    changes = 0;
    for(int i = 0; i < buffers; i++)
    {
      f.tick();
      changes += f.clock->changes().size() + other->changes().size();
    }
  };

  SECTION("as fast as they can: refused after a while")
  {
    std::vector<scene_clock::entry> a{{1, launches(other, 0.)}}, b{{1, launches(f.clock, 0.)}};
    f.clock->swap_scenes(a);
    other->swap_scenes(b);
    f.root->start();
    f.clock->request(f.launch(1));
    play(50);
    CHECK(changes == scene_clock::max_chain + 1);
    CHECK(f.clock->refused() + other->refused() == 1);
    play(10);
    CHECK(changes == 0);

    // Not the launch that comes next
    f.clock->request(f.launch(1));
    play(50);
    CHECK(changes == scene_clock::max_chain + 1);
  }

  SECTION("one bar each: this is music")
  {
    std::vector<scene_clock::entry> a{{1, launches(other, 0.)}}, b{{1, launches(f.clock, 1.)}};
    f.clock->swap_scenes(a);
    other->swap_scenes(b);
    f.root->start();
    f.clock->request(f.launch(1));
    // 16 bars
    play(50);
    CHECK(changes > 2 * scene_clock::max_chain);
    CHECK(f.clock->refused() + other->refused() == 0);
  }
}

namespace
{
struct messages_fixture : fixture
{
  net::generic_device device{"test"};
  net::parameter_base* parameter
      = net::create_node(device, "/c").create_parameter(val_type::FLOAT);
  std::shared_ptr<control_node> control = std::make_shared<control_node>();
  std::vector<written> got;

  messages_fixture()
  {
    nodes.push_back(control);
    root->add_time_process(std::make_shared<node_process>(control));
  }

  //! Target 0 is the control, 1 launches, 2 is the next scene
  std::shared_ptr<timed_messages_process>
  add(time_interval& itv, std::vector<timed_message_list::event> events)
  {
    std::vector<timed_message_list::target> targets;
    for(int i = 0; i < 3; i++)
      targets.push_back({destination{*parameter}});
    targets[0].inlet = {control, &control->in, parameter};
    targets[1].scenes = clock;
    targets[2].scenes = clock;
    targets[2].request = scene_request::next;
    auto list = std::make_unique<timed_message_list>(
        std::move(targets), std::move(events), st);
    auto n = std::make_shared<nodes::timed_messages>();
    n->swap_messages(list);
    nodes.push_back(n);
    auto p = std::make_shared<timed_messages_process>(n);
    itv.add_time_process(p);
    return p;
  }

  void play(int64_t length = flicks)
  {
    const auto b = buffer;
    tick(length);
    if(!control->muted())
      for(const auto& v : control->in.data.get_data())
        got.push_back({b, v.timestamp, v.value.get<float>()});
    control->in.data.clear();
  }
};
}

TEST_CASE("Messages reach controls and scenes at their sample", "[scene_clock][messages]")
{
  messages_fixture f;
  auto p = f.add(
      *f.root, {{time_value{100}, 0, 1.f},
                {time_value{500}, 1, 2},
                {time_value{1280 + 640}, 0, 2.f},
                {time_value{1280 + 640}, 2, impulse{}}});

  SECTION("forwards")
  {
    f.root->start();
    f.play();
    CHECK(f.got == got{{0, 10, 1.f}});
    REQUIRE(f.clock->changes().size() == 1);
    CHECK(f.clock->changes()[0].scene == 2);
    CHECK(f.clock->changes()[0].sample == 50);
    CHECK(f.parameter->value() == ossia::value{1.f});
    f.got.clear();
    f.play();
    CHECK(f.got == got{{1, 64, 2.f}});
    REQUIRE(f.clock->changes().size() == 1);
    CHECK(f.clock->changes()[0].scene == 3);
    CHECK(f.clock->changes()[0].sample == 64);
  }
  SECTION("in a loop")
  {
    p->set_loops(true);
    p->set_loop_duration(640_tv);
    f.root->start();
    f.play();
    CHECK(f.got == got{{0, 10, 1.f}, {0, 74, 1.f}});
    REQUIRE(f.clock->changes().size() == 2);
    CHECK(f.clock->changes()[1].sample == 114);
  }
  SECTION("silent, then heard")
  {
    const bool bypass = GENERATE(false, true);
    const auto silence = [&](bool b) { bypass ? p->bypass(b) : p->mute(b); };
    silence(true);
    f.root->start();
    f.play();
    f.root->transport(3000_tv);
    f.play();
    CHECK(f.got.empty());
    CHECK(f.clock->current() == -1);
    silence(false);
    f.play();
    CHECK(f.got == got{{2, 0, 2.f}});
  }
  SECTION("after a seek, once")
  {
    const bool by_offset = GENERATE(true, false);
    const auto seek = [&](time_value t) {
      by_offset ? f.root->offset(t) : f.root->transport(t);
    };
    f.root->start();
    seek(3000_tv);
    f.play();
    CHECK(f.got == (by_offset ? got{{0, 0, 2.f}} : got{}));
    // Next, from the last launch
    CHECK(f.clock->current() == 3);
    seek(1000_tv);
    f.play(500);
    CHECK(f.got == (by_offset ? got{{0, 0, 2.f}, {1, 0, 1.f}} : got{}));
    CHECK(f.clock->current() == 2);
  }
}

TEST_CASE("Messages of an interval that has ended, after a seek", "[scene_clock][messages]")
{
  messages_fixture f;
  std::shared_ptr<time_event> e1, e2, e3;
  auto i1 = f.add_interval(f.start_event(), 2000, &e1);
  f.add_interval(*e1, 3000, &e2);
  f.add_interval(*e2, 50000, &e3);
  f.add(*i1, {{time_value{100}, 0, 1.f}, {time_value{500}, 1, 2}});
  f.add_state(*e2)->scenes.push_back({f.clock, f.launch(1)});

  bool transport = false;
  SECTION("offset") { }
  SECTION("transport")
  {
    transport = true;
  }
  const auto seek = [&](time_value t) {
    transport ? f.root->transport(t) : f.root->offset(t);
  };
  f.root->start();
  seek(3000_tv);
  f.play(500);
  CHECK(f.got == (transport ? got{} : got{{0, 0, 1.f}}));
  CHECK(f.clock->current() == 2);
  // The state is later than the messages
  seek(20000_tv);
  f.play();
  CHECK(f.clock->current() == 1);
}

TEST_CASE(
    "Scenes asked by what runs after a seek, in any order", "[scene_clock][messages]")
{
  messages_fixture f;
  const auto other = std::exchange(f.clock, std::make_shared<scene_clock>(f.st));
  f.set_scenes({1, 2, 3});
  const bool sender_first = GENERATE(true, false);
  const bool nested = GENERATE(false, true);
  auto& start = f.start_event();
  auto a = f.add_interval(start, 100000);
  auto b = f.add_interval(start, 100000);
  auto& sender = sender_first ? a : b;
  auto& receiver = sender_first ? b : a;
  receiver->set_scene_clock(f.clock);

  std::shared_ptr<time_event> end;
  if(nested)
  {
    auto inner = std::make_shared<scenario>();
    sender->add_time_process(inner);
    std::swap(f.sc, inner);
    auto first = f.add_interval(f.start_event(), 2000, &end);
    f.add_interval(*end, 50000);
    f.add_state(*end)->scenes.push_back({f.clock, f.launch(2)});
    std::swap(f.sc, inner);
  }
  else
  {
    f.add(*sender, {{time_value{500}, 1, 2}});
  }

  const bool transport = GENERATE(false, true);
  f.root->start();
  f.tick();
  transport ? f.root->transport(20000_tv) : f.root->offset(20000_tv);
  f.tick();
  CHECK(f.clock->current() == 2);
}

TEST_CASE("A seek asks nothing of what it does not play", "[scene_clock][messages]")
{
  messages_fixture f;
  std::shared_ptr<time_event> end;
  f.add_interval(f.start_event(), 30000, &end);
  auto later = f.add_interval(*end, 50000);
  f.add(*later, {{time_value{100}, 1, 2}})->set_start_offset(1000_tv);
  f.root->start();
  f.tick();
  f.root->transport(20000_tv);
  f.tick();
  CHECK(f.clock->current() == -1);
}

TEST_CASE(
    "Messages of an earlier pass of a loop, after a seek", "[scene_clock][messages]")
{
  messages_fixture f;
  SECTION("in the loop")
  {
    auto p = f.add(
        *f.root, {{time_value{100}, 2, impulse{}},
                  {time_value{2900}, 1, 1},
                  {time_value{3000}, 0, 2.f},
                  {time_value{3100}, 2, impulse{}}});
    p->set_loops(true);
    p->set_loop_duration(4000_tv);
    f.root->start();
    SECTION("before all of this pass")
    {
      f.root->offset(4050_tv);
      f.play(10);
      CHECK(f.got == got{{0, 0, 2.f}});
      CHECK(f.clock->current() == 2);
    }
    SECTION("after a part of it")
    {
      f.root->offset(5000_tv);
      f.play(500);
      CHECK(f.got == got{{0, 0, 2.f}});
      CHECK(f.clock->current() == 3);
    }
    SECTION("not in the first pass")
    {
      f.root->offset(50_tv);
      f.play(10);
      CHECK(f.got.empty());
      CHECK(f.clock->current() == -1);
    }
  }
  SECTION("of an interval that has ended")
  {
    std::shared_ptr<time_event> e1, e2;
    auto i1 = f.add_interval(f.start_event(), 5000, &e1);
    f.add_interval(*e1, 50000, &e2);
    auto p = f.add(*i1, {{time_value{2900}, 1, 2}, {time_value{3000}, 0, 1.f}});
    p->set_loops(true);
    p->set_loop_duration(4000_tv);
    f.root->start();
    f.root->offset(20000_tv);
    f.play();
    CHECK(f.got == got{{0, 0, 1.f}});
    CHECK(f.clock->current() == 2);
  }
}

namespace
{
struct recorder final : ossia::direct_target
{
  std::vector<std::pair<int32_t, ossia::value>> got;
  void write(const ossia::value& v, int32_t sample) noexcept override
  {
    got.emplace_back(sample, v);
  }
};
}

TEST_CASE("What is not a control nor a scene is reached at its sample too",
          "[scene_clock][state][messages]")
{
  using list = std::vector<std::pair<int32_t, ossia::value>>;
  auto to = std::make_shared<recorder>();

  SECTION("from a state")
  {
    fixture f;
    auto& a = f.follow(*f.root);
    std::shared_ptr<time_event> e;
    f.add_interval(f.start_event(), 1500, &e);
    auto writer = f.add_state(*e);
    writer->others.push_back({to, true});
    writer->inlets.push_back({{a.node, &a.node->in, nullptr}, 0.25f});
    f.root->start();
    f.tick();
    CHECK(to->got.empty());
    f.tick();
    f.tick();
    CHECK(to->got == list{{22, true}});
    CHECK(a.got == got{{1, 22, 0.25f}});
  }

  SECTION("from a list of messages, and not again after a seek")
  {
    messages_fixture f;
    std::vector<timed_message_list::target> targets(2, {destination{*f.parameter}});
    targets[0].inlet = {f.control, &f.control->in, f.parameter};
    targets[1].other = to;
    std::vector<timed_message_list::event> events{
        {time_value{500}, 0, 1.f}, {time_value{500}, 1, true}};
    auto messages = std::make_unique<timed_message_list>(
        std::move(targets), std::move(events), f.st);
    CHECK(messages->has_direct());
    auto n = std::make_shared<nodes::timed_messages>();
    n->swap_messages(messages);
    f.nodes.push_back(n);
    f.root->add_time_process(std::make_shared<timed_messages_process>(n));
    f.root->start();
    f.play();
    CHECK(to->got == list{{50, true}});
    CHECK(f.got == ::got{{0, 50, 1.f}});
    f.root->offset(3000_tv);
    f.play();
    CHECK(to->got.size() == 1);
  }

  SECTION("not by a seek in a later pass of a loop, unlike a control")
  {
    messages_fixture f;
    std::vector<timed_message_list::target> targets(2, {destination{*f.parameter}});
    targets[0].inlet = {f.control, &f.control->in, f.parameter};
    targets[1].other = to;
    std::vector<timed_message_list::event> events{
        {time_value{500}, 0, 1.f}, {time_value{500}, 1, true},
        {time_value{3000}, 0, 2.f}, {time_value{3000}, 1, false}};
    auto messages = std::make_unique<timed_message_list>(
        std::move(targets), std::move(events), f.st);
    auto n = std::make_shared<nodes::timed_messages>();
    n->swap_messages(messages);
    f.nodes.push_back(n);
    auto p = std::make_shared<timed_messages_process>(n);
    p->set_loops(true);
    p->set_loop_duration(4000_tv);
    f.root->add_time_process(p);
    f.root->start();
    // Before all of this pass, then after a part of it
    f.root->offset(4050_tv);
    f.play(10);
    f.root->offset(9000_tv);
    f.play(10);
    CHECK(f.got == ::got{{0, 0, 2.f}, {1, 0, 1.f}});
    CHECK(to->got.empty());
  }
}

namespace
{
//! Plays a clock alone, where dates are samples and a bar is 1000 of them.
//! Gives the date of the change of scene, or -1.
int64_t play_alone(scene_clock& clock, execution_state& st, int from, int size)
{
  token_request tok;
  tok.prev_date = time_value{st.samples_since_start + from};
  tok.date = tok.prev_date + time_value{size};
  tok.start_sample = from;
  tok.length_sample = size;
  tok.signature = {4, 4};
  tok.tempo = 120.;
  tok.musical_start_position = tok.prev_date.impl / 250.;
  tok.musical_end_position = tok.date.impl / 250.;
  tok.musical_start_last_bar = std::floor(tok.musical_start_position / 4.) * 4.;
  tok.musical_end_last_bar = std::floor(tok.musical_end_position / 4.) * 4.;
  clock.begin_tick(tok);
  clock.advance(tok);
  return clock.changes().empty() ? int64_t{-1}
                                 : st.samples_since_start + clock.changes().front().sample;
}
}

TEST_CASE("Scenes change on the same samples at every buffer size", "[scene_clock][buffers]")
{
  constexpr int64_t end = 40000;
  const int size = GENERATE(1, 17, 64, 480, 2048, 4096);
  const int seed = GENERATE(1, 2, 3, 4, 5, 6, 7, 8);
  INFO("buffers of " << size << ", seed " << seed);
  const auto play = [&](int frames) {
    std::mt19937 random(seed);
    const auto pick = [&](int n) { return int(random() % n); };
    auto st = std::make_shared<execution_state>();
    st->bufferSize = frames;
    scene_clock clock{st};
    std::vector<scene_clock::entry> scenes;
    for(int s : {1, 2, 3})
      scenes.push_back({s, {}});
    clock.swap_scenes(scenes);

    std::vector<std::pair<int64_t, scene_request>> asked;
    for(int64_t t = pick(2000); t < end; t += 1 + pick(1500))
    {
      scene_request r;
      r.scene = 1 + pick(3);
      r.rate = pick(3);
      r.kind = scene_request::kind_t(pick(4));
      asked.emplace_back(t, r);
    }
    std::vector<std::pair<int64_t, int>> changes;
    auto it = asked.begin();
    for(; st->samples_since_start < end; st->samples_since_start += frames)
    {
      const int64_t date = st->samples_since_start;
      for(; it != asked.end() && it->first < date + frames; ++it)
      {
        it->second.sample = int(it->first - date);
        clock.request(it->second);
      }
      play_alone(clock, *st, 0, frames);
      for(auto& c : clock.changes())
        if(date + c.sample < end)
          changes.emplace_back(date + c.sample, c.scene);
    }
    return changes;
  };
  const auto changes = play(size);
  CHECK(!changes.empty());
  CHECK(changes == play(128));
}

TEST_CASE("What a node asks outlives shorter buffers", "[scene_clock][buffers]")
{
  auto st = std::make_shared<execution_state>();
  scene_clock clock{st};
  std::vector<scene_clock::entry> scenes;
  scenes.push_back({1, {}});
  scenes.push_back({2, {}});
  clock.swap_scenes(scenes);
  scene_request r;
  r.scene = 2;
  r.from_node = true;

  SECTION("It opens the buffer after")
  {
    const int size = GENERATE(1, 17, 32, 60);
    st->samples_since_start = 640;
    play_alone(clock, *st, 0, 64);
    r.sample = 60;
    clock.request(r);
    st->samples_since_start += 64;
    CHECK(play_alone(clock, *st, 0, size) == -1);
    st->samples_since_start += size;
    CHECK(play_alone(clock, *st, 0, size) == 704 + size);
    CHECK(clock.current() == 2);
    CHECK(clock.refused() == 0);
  }
  SECTION("Asked on the bar, it does not wait for the next one")
  {
    r.rate = 1.;
    st->samples_since_start = 940;
    play_alone(clock, *st, 0, 64);
    r.sample = 60;
    clock.request(r);
    st->samples_since_start += 64;
    play_alone(clock, *st, 0, 32);
    st->samples_since_start += 32;
    CHECK(play_alone(clock, *st, 0, 32) == 1036);
  }
  SECTION("Asked after the bar, it waits")
  {
    r.rate = 1.;
    st->samples_since_start = 940;
    play_alone(clock, *st, 0, 64);
    r.sample = 63;
    clock.request(r);
    st->samples_since_start += 64;
    play_alone(clock, *st, 0, 32);
    st->samples_since_start += 32;
    CHECK(play_alone(clock, *st, 0, 32) == -1);
    CHECK(clock.pending() == 2);
  }
  SECTION("The interval loops in the buffer")
  {
    play_alone(clock, *st, 0, 64);
    r.sample = 40;
    clock.request(r);
    st->samples_since_start += 64;
    CHECK(play_alone(clock, *st, 0, 30) == -1);
    CHECK(play_alone(clock, *st, 30, 34) == 64 + 40);
  }
  SECTION("The interval was not running since")
  {
    play_alone(clock, *st, 0, 64);
    st->samples_since_start += 64;
    r.sample = 40;
    clock.request(r);
    st->samples_since_start += 64;
    CHECK(play_alone(clock, *st, 0, 64) == -1);
    CHECK(clock.current() == -1);
  }
}

TEST_CASE("A seek over many launches leaves the last one", "[scene_clock][seek]")
{
  fixture f;
  f.root->start();
  f.tick();
  const bool latest_first = GENERATE(false, true);
  const scene_request first = f.launch(1), last = f.launch(3);
  std::vector<seek_scene> asked(200);
  {
    const seek_scope scope;
    f.root->offset(1000_tv);
    for(int i = 0; i < 200; i++)
    {
      const int age = latest_first ? i : 199 - i;
      asked[i].clock = f.clock.get();
      asked[i].request = age == 0 ? &last : &first;
      seek_scope::add(asked[i], seek_order{.age = age});
    }
  }
  f.tick();
  CHECK(f.clock->current() == 3);
  // None is lost: each belongs to what asked
  CHECK(f.clock->refused() == 0);
}

TEST_CASE("A text stays in its inlet until the address has it", "[scene_clock][follow]")
{
  fixture f;
  net::generic_device device{"test"};
  auto& address = *net::create_node(device, "/t").create_parameter(val_type::STRING);
  address.set_value(std::string{"old"});
  auto node = std::make_shared<control_node>();
  node->in.address = &address;
  f.nodes.push_back(node);
  f.root->add_time_process(std::make_shared<node_process>(node));

  const ossia::value a{std::string(100, 'a')}, b{std::string(100, 'b')};
  auto table = std::make_shared<scene_values>();
  table->values.insert({1, a});
  table->values.insert({2, b});
  auto follower = std::make_shared<scene_follower>();
  follower->target = {node, &node->in, &address};
  follower->table = table;
  uint32_t told = 0;
  bool room = false;
  follower->written = [&](int32_t, uint32_t count) {
    if(room)
      told = count;
    return room;
  };
  follower->prepare();
  f.clock->add_follower(follower);
  f.root->start();

  const auto used = [&] {
    f.tick();
    graph_util::init_node(*node, *f.st);
    ossia::value res;
    if(const auto& data = node->in.data.get_data(); data.size() == 1)
      res = data.front().value;
    graph_util::teardown_node(*node, *f.st);
    return res;
  };
  f.clock->request(f.launch(1));
  CHECK(used() == a);
  CHECK(used() == a);
  CHECK(told == 0);
  // Told as soon as there is room
  room = true;
  CHECK(used() == a);
  REQUIRE(told == 1);
  CHECK(!follower->superseded(told));

  SECTION("then the address is read again")
  {
    address.set_value(a);
    follower->mirrored(told);
    CHECK(used() == a);
    address.set_value(std::string{"new"});
    CHECK(used() == ossia::value{std::string{"new"}});
  }
  SECTION("the next scene does not wait for it")
  {
    f.clock->request(f.launch(2));
    CHECK(used() == b);
    CHECK(told == 2);
    address.set_value(a);
    follower->mirrored(1);
    CHECK(used() == b);
  }
  SECTION("unless something else writes meanwhile")
  {
    const ossia::value other{std::string(100, 'c')};
    f.tick();
    follower->target.write(other, 64, *f.st);
    graph_util::init_node(*node, *f.st);
    CHECK(node->in.data.get_data().back().value == other);
    graph_util::teardown_node(*node, *f.st);
    CHECK(used() == other);
    CHECK(used() == other);
    CHECK(follower->superseded(told));
  }
  SECTION("an inlet which only gets what comes")
  {
    node->in.data.is_event = true;
    CHECK(used() == ossia::value{});
    f.clock->request(f.launch(2));
    CHECK(used() == b);
    CHECK(used() == ossia::value{});
    CHECK(!follower->superseded(told));
    f.tick();
    follower->target.write(a, 64, *f.st);
    graph_util::teardown_node(*node, *f.st);
    CHECK(used() == ossia::value{});
    CHECK(follower->superseded(told));
  }
  SECTION("not with the address off")
  {
    node->in.flags |= inlet::address_off;
    CHECK(used() == ossia::value{});
  }
}

TEST_CASE("What is asked after a state in the buffer is later than it", "[scene_clock][state]")
{
  messages_fixture f;
  std::shared_ptr<time_event> ev;
  f.add_interval(f.start_event(), 2000, &ev);
  f.add_state(*ev)->scenes.push_back({f.clock, f.launch(1)});
  f.root->start();
  f.tick();
  f.tick();
  CHECK(f.clock->current() == 1);
  f.clock->request(f.launch(2));
  f.tick();
  CHECK(f.clock->current() == 2);
}

TEST_CASE("A state at the end of a buffer launches at the start of the next one",
          "[scene_clock][state]")
{
  messages_fixture f;
  std::shared_ptr<time_event> ev;
  f.add_interval(f.start_event(), 2560, &ev);
  f.add_state(*ev)->scenes.push_back({f.clock, f.launch(1)});
  f.root->start();
  f.tick();
  f.tick();
  CHECK(f.clock->changes().empty());
  f.tick();
  REQUIRE(f.clock->changes().size() == 1);
  CHECK(f.clock->changes()[0].sample == 0);
  CHECK(f.clock->changes()[0].date == 2560_tv);
}

namespace
{
struct markers_fixture : messages_fixture
{
  void mark(std::vector<std::pair<int64_t, int32_t>> at)
  {
    std::vector<scene_marker> v;
    for(auto [date, scene] : at)
      v.emplace_back(time_value{date}, scene);
    clock->swap_markers(v);
  }

  struct change
  {
    int64_t buffer;
    int32_t sample;
    int32_t scene;
    scene_source source;
    friend bool operator==(const change&, const change&) noexcept = default;
    friend std::ostream& operator<<(std::ostream& s, const change& c)
    {
      return s << c.buffer << ':' << c.sample << " scene " << c.scene << " by "
               << int(c.source);
    }
  };
  std::vector<change> seen;
  void run(int buffers, int64_t length = flicks)
  {
    while(buffers-- > 0)
    {
      const auto b = buffer;
      play(length);
      for(const auto& c : clock->changes())
        seen.push_back({b, c.sample, c.scene, c.source});
    }
  }
};
using changes = std::vector<markers_fixture::change>;
constexpr auto by_marker = scene_source::marker;
constexpr auto by_state = scene_source::state;
constexpr auto by_hand = scene_source::gui;
}

TEST_CASE("A marker starts its scene on its sample", "[scene_clock][markers]")
{
  markers_fixture f;
  auto& a = f.follow(*f.root);
  f.mark({{0, 1}, {2000, 2}, {2560, 3}, {9000, 1}});
  f.root->start();
  f.run(5);
  // The one at 2560 is on the first sample of its buffer
  CHECK(f.seen == changes{{0, 0, 1, by_marker}, {1, 72, 2, by_marker}, {2, 0, 3, by_marker}});
  CHECK(a.got == got{{0, 0, 10.f}, {1, 72, 20.f}, {2, 0, 30.f}});

  SECTION("not when the interval ends there")
  {
    f.seen.clear();
    f.root->stop();
    f.root->start();
    f.run(1);
    CHECK(f.seen == changes{{5, 0, 1, by_marker}});
    f.run(1, 720);
    CHECK(f.clock->current() == 1);
    f.root->stop();
    CHECK(f.clock->current() == -1);
  }
  SECTION("without markers any more")
  {
    f.mark({});
    f.run(5);
    CHECK(f.seen.size() == 3);
  }
}

TEST_CASE("Markers after the nominal duration of an interval start their scenes", "[scene_clock][markers][flexible]")
{
  markers_fixture f;
  // 128 samples of 1280 flicks in a buffer: it lasts at least 2, and up to 8 or more
  const bool infinite = GENERATE(false, true);
  CAPTURE(infinite);
  std::shared_ptr<time_event> end;
  const auto itv = f.add_interval(f.start_event(), 4 * flicks, &end);
  itv->set_min_duration(2560_tv);
  itv->set_max_duration(infinite ? Infinite : time_value{8 * flicks});
  end->get_time_sync().set_expression(expressions::make_expression_false());
  f.root->set_scene_clock({});
  itv->set_scene_clock(f.clock);
  f.mark({{1000, 1}, {4 * flicks, 2}, {6 * flicks + 200, 3}, {8 * flicks, 2}, {9 * flicks, 1}});
  f.root->start();

  SECTION("as it plays")
  {
    f.run(12);
    changes all{
        {0, 100, 1, by_marker}, {4, 0, 2, by_marker}, {6, 20, 3, by_marker}};
    if(infinite)
    {
      all.push_back({8, 0, 2, by_marker});
      all.push_back({9, 0, 1, by_marker});
    }
    CHECK(f.seen == all);
    CHECK(itv->running() == infinite);
  }
  SECTION("not once its trigger has ended it")
  {
    f.run(5);
    end->get_time_sync().set_expression(expressions::make_expression_true());
    f.run(7);
    CHECK(f.seen == changes{{0, 100, 1, by_marker}, {4, 0, 2, by_marker}});
    CHECK(!itv->running());
  }
  SECTION("when it is moved after it")
  {
    f.run(1);
    f.seen.clear();
    itv->transport(time_value{5 * flicks});
    f.run(2);
    CHECK(f.seen == changes{{1, 0, 2, by_marker}, {2, 20, 3, by_marker}});
  }
  SECTION("when it is started after it")
  {
    f.run(1);
    f.seen.clear();
    f.sc->request_start_interval(*itv, 0., time_value{5 * flicks});
    f.run(1);
    CHECK(itv->running());
    CHECK(itv->get_date() == time_value{6 * flicks});
    CHECK(f.clock->current() == 2);
    f.run(1);
    CHECK(f.clock->current() == 3);
  }
}

TEST_CASE("An interval is moved at the next point of its own grid", "[scene_clock][markers][transport]")
{
  // A bar has 4000 flicks, a sample 10
  markers_fixture f;
  auto& a = f.follow(*f.root);
  f.mark({{4500, 3}, {20000, 1}, {20500, 2}});
  std::vector<std::pair<int32_t, int64_t>> tokens;
  auto p = std::make_shared<launcher>();
  p->after_scenes = false;
  p->on_state = [&](const token_request& tk) {
    tokens.emplace_back(tk.start_sample, tk.length_sample);
  };
  f.root->add_time_process(p);
  f.root->start();
  f.run(1);

  SECTION("on its sample")
  {
    f.root->request_transport(20000_tv, 1.);
    CHECK(f.root->transport_pending());
    f.run(2);
    CHECK(f.seen.empty());
    tokens.clear();
    f.run(1);
    CHECK(!f.root->transport_pending());
    CHECK(f.root->get_date() == 21120_tv);
    CHECK(tokens == std::vector<std::pair<int32_t, int64_t>>{{0, 16}, {16, 112}});
    CHECK(f.clock->current() == 2);
    CHECK(a.got.back() == written{3, 66, 20.f});
    f.run(1);
    CHECK(f.root->get_date() == 22400_tv);
  }
  SECTION("at once without a grid")
  {
    f.root->request_transport(20000_tv, 0.);
    f.run(1);
    CHECK(f.root->get_date() == 21280_tv);
  }
  SECTION("not after another move, nor a stop")
  {
    f.root->request_transport(20000_tv, 1.);
    const int kind = GENERATE(0, 1, 2);
    if(kind == 0)
      f.root->transport(1280_tv);
    else if(kind == 1)
      f.root->offset(1280_tv);
    else
      f.root->stop();
    CHECK(!f.root->transport_pending());
  }
  SECTION("not backwards")
  {
    f.root->request_transport(20000_tv, 0.);
    f.run(1, -640);
    CHECK(f.root->get_date() == 640_tv);
    CHECK(f.root->transport_pending());
  }
}

TEST_CASE("The scene of a marker that is moved to is told as waiting", "[scene_clock][markers][transport]")
{
  // A bar has 4000 flicks
  markers_fixture f;
  auto& a = f.follow(*f.root);
  f.mark({{0, 1}, {20000, 2}});
  f.root->start();
  f.run(1);
  const bool held = GENERATE(false, true);
  CAPTURE(held);
  f.clock->follow_markers(!held);
  const double rate = GENERATE(1., 0.);
  CAPTURE(rate);
  f.clock->request(
      {.rate = rate, .scene = 2, .kind = scene_request::move, .source = by_hand});
  f.root->request_transport(20000_tv, rate);
  if(rate > 0.)
  {
    f.run(1);
    CHECK(f.clock->pending() == 2);
    scene_snapshot snap;
    REQUIRE(f.clock->read(snap));
    CHECK(snap.pending_source == by_hand);
    CHECK(std::abs(snap.left - 1.44) < 1e-6);
    CHECK(f.clock->current() == 1);
    f.run(1);
  }
  f.seen.clear();
  a.got.clear();
  f.run(1);
  // It plays when it is pressed, whether the markers are followed or not
  CHECK(f.clock->pending() == -1);
  CHECK(f.clock->current() == 2);
  CHECK(a.got == got{{rate > 0. ? 3 : 1, rate > 0. ? 16 : 0, 20.f}});
  CHECK(f.seen.size() == 1);
  f.run(3);
  CHECK(f.seen.size() == 1);

  SECTION("which another one replaces")
  {
    f.clock->request(
        {.rate = 1., .scene = 1, .kind = scene_request::move, .source = by_hand});
    f.run(1);
    f.clock->request(f.launch(3));
    f.run(1);
    CHECK(f.clock->pending() == -1);
    CHECK(f.clock->current() == 3);
  }
}

TEST_CASE("A move that is a little late is made at once", "[scene_clock][markers][transport]")
{
  // A bar has 4000 flicks, a buffer 1280
  markers_fixture f;
  f.mark({{0, 1}, {20000, 2}});
  f.root->start();
  f.run(4);
  REQUIRE(f.root->get_date() == 5120_tv);
  const bool held = GENERATE(false, true);
  CAPTURE(held);
  f.clock->follow_markers(!held);
  const auto move = [&](double tolerance) {
    f.clock->request(
        {.rate = 1., .scene = 2, .kind = scene_request::move, .source = by_hand});
    if(!f.root->transport_late(20000_tv, 1., tolerance))
      f.root->request_transport(20000_tv, 1.);
  };
  SECTION("out of the tolerance it waits")
  {
    move(0.01);
    f.run(1);
    CHECK(f.root->get_date() == 6400_tv);
    CHECK(f.clock->pending() == 2);
    CHECK(f.clock->current() == 1);
  }
  SECTION("within it, it is where it would have been")
  {
    move(10.);
    CHECK(f.root->get_date() == 21120_tv);
    f.run(1);
    CHECK(f.root->get_date() == 22400_tv);
    CHECK(f.clock->pending() == -1);
    CHECK(f.clock->current() == 2);
    if(held)
    {
      REQUIRE(f.clock->changes().size() == 1);
      CHECK(std::abs(f.clock->changes()[0].late - 1.12) < 1e-9);
    }
  }
}

TEST_CASE("The first scene starts with its interval", "[scene_clock][first]")
{
  markers_fixture f;
  constexpr auto by_none = scene_source::none;
  f.clock->set_first(2);
  SECTION("each time, and once")
  {
    f.root->start();
    f.run(3);
    CHECK(f.seen == changes{{0, 0, 2, by_none}});
    f.root->stop();
    f.root->start();
    f.run(1);
    CHECK(f.seen.size() == 2);
  }
  SECTION("in the middle")
  {
    f.root->start();
    f.root->offset(5000_tv);
    f.run(1);
    CHECK(f.seen == changes{{0, 0, 2, by_none}});
  }
  SECTION("a marker there wins")
  {
    f.mark({{0, 1}});
    f.root->start();
    f.run(1);
    CHECK(f.seen == changes{{0, 0, 1, by_marker}});
  }
  SECTION("not a later one")
  {
    f.mark({{2560, 1}});
    f.root->start();
    f.run(3);
    CHECK(f.seen == changes{{0, 0, 2, by_none}, {2, 0, 1, by_marker}});
  }
  SECTION("what is asked wins")
  {
    f.root->start();
    f.clock->request({.scene = 3, .source = scene_source::gui});
    f.run(1);
    CHECK(f.seen == changes{{0, 0, 3, scene_source::gui}});
  }
  SECTION("skipped once")
  {
    f.clock->skip_first();
    f.root->start();
    f.run(2);
    CHECK(f.seen.empty());
    f.root->stop();
    f.root->start();
    f.run(1);
    CHECK(f.seen.size() == 1);
  }
}

TEST_CASE("A marker that rounds to the end of its buffer opens the next one",
          "[scene_clock][markers]")
{
  markers_fixture f;
  f.mark({{1278, 1}, {1279, 2}});
  f.root->start();
  SECTION("once")
  {
    f.run(1);
    CHECK(f.seen.empty());
    f.run(2);
    CHECK(f.seen == changes{{1, 0, 2, by_marker}});
  }
  SECTION("not if the interval ends")
  {
    f.run(1);
    f.root->stop();
    f.root->start();
    f.run(1);
    CHECK(f.seen.empty());
  }
  SECTION("not after a move")
  {
    f.run(1);
    f.root->offset(0_tv);
    f.run(1, 600);
    CHECK(f.seen.empty());
  }
}

TEST_CASE("At the sample of a marker, what is asked wins", "[scene_clock][markers]")
{
  markers_fixture f;
  int sent[4]{};
  std::vector<scene_clock::entry> v;
  for(int32_t s : {1, 2, 3})
  {
    auto own = std::make_shared<launcher>();
    own->on_state = [&sent, s](const token_request&) { sent[s]++; };
    v.push_back({s, own});
  }
  f.clock->swap_scenes(v);

  const int64_t date = GENERATE(range(1280, 2570, 1));
  SECTION("by a state")
  {
    std::shared_ptr<time_event> ev;
    f.add_interval(f.start_event(), date, &ev);
    f.add_state(*ev)->scenes.push_back({f.clock, f.launch(2)});
  }
  SECTION("by a message")
  {
    f.add(*f.root, {{time_value{date}, 1, 2}});
  }
  INFO(date);
  f.mark({{date, 1}});
  f.root->start();
  f.run(4);
  CAPTURE(f.seen);
  REQUIRE(f.seen.size() == 1);
  CHECK(f.seen[0].scene == 2);
  CHECK(f.seen[0].source != by_marker);
  CHECK(sent[1] == 0);
  CHECK(sent[2] == 1);
}

TEST_CASE("What is asked before the interval plays wins over the marker it starts on",
          "[scene_clock][markers]")
{
  markers_fixture f;
  f.mark({{0, 1}, {2000, 3}});
  f.clock->request(f.launch(2));
  if(GENERATE(false, true))
    f.st->samples_since_start += 10 * frames;
  f.root->start();
  f.run(2);
  CHECK(f.seen == changes{{0, 0, 2, scene_source::gui}, {1, 72, 3, by_marker}});
}

TEST_CASE("A marker takes over from what was launched by hand", "[scene_clock][markers]")
{
  markers_fixture f;
  f.mark({{2000, 1}, {6000, 3}});
  f.root->start();
  f.run(1);
  SECTION("and plays")
  {
    f.clock->request(f.launch(2));
    f.run(1);
    CHECK(f.seen
          == changes{{1, 0, 2, scene_source::gui}, {1, 72, 1, by_marker}});
  }
  SECTION("and waits")
  {
    f.clock->request(f.launch(2, 1.));
    f.run(4);
    CHECK(f.clock->pending() == -1);
    CHECK(f.seen == changes{{1, 72, 1, by_marker}, {4, 88, 3, by_marker}});
  }
  SECTION("but not from what comes before it")
  {
    f.run(1);
    f.clock->request(f.launch(2, 1.));
    f.run(3);
    CHECK(f.seen
          == changes{
              {1, 72, 1, by_marker}, {3, 16, 2, scene_source::gui}, {4, 88, 3, by_marker}});
  }
}

TEST_CASE("What waits for the date of a marker plays until the next one",
          "[scene_clock][markers]")
{
  markers_fixture f;
  const int64_t length
      = GENERATE(127, 128, 333, 500, 999, 1000, 1001, 1280, 1333, 1600, 2000, 3999);
  CAPTURE(length);
  const auto scenes = [&] {
    std::vector<int32_t> res;
    for(const auto& c : f.seen)
      res.push_back(c.scene);
    return res;
  };
  f.mark({{4000, 1}, {6000, 3}, {8000, 1}});
  f.root->start();
  f.run(1, 100);
  f.clock->request(f.launch(2, 1.));
  f.run(int(5900 / length), length);
  CHECK(scenes() == std::vector<int32_t>{2});
  CHECK(f.seen.front().source == scene_source::gui);
  f.run(int(4000 / length) + 1, length);
  CHECK(scenes() == std::vector<int32_t>{2, 3, 1});
}

TEST_CASE("Many markers in one buffer", "[scene_clock][markers]")
{
  markers_fixture f;
  SECTION("close")
  {
    // One each 8 samples
    std::vector<std::pair<int64_t, int32_t>> at;
    for(int i = 0; i < 16; i++)
      at.emplace_back(1280 + 80 * i, 1 + i % 3);
    f.mark(at);
    f.root->start();
    f.run(3);
    REQUIRE(f.seen.size() == 8);
    for(int i = 0; i < 7; i++)
      CHECK(f.seen[i] == markers_fixture::change{1, 8 * i, 1 + i % 3, by_marker});
    CHECK(f.seen[7] == markers_fixture::change{1, 120, 1, by_marker});
    CHECK(f.clock->current() == 1);
    CHECK(f.clock->refused() == 8);
    // Then all is as usual
    f.seen.clear();
    f.clock->request(f.launch(2));
    f.run(1);
    CHECK(f.seen == changes{{3, 0, 2, scene_source::gui}});
  }
  SECTION("on the same sample")
  {
    f.mark({{1300, 1}, {1301, 2}, {1302, 3}});
    f.root->start();
    f.run(2);
    CHECK(f.seen == changes{{1, 2, 3, by_marker}});
    CHECK(f.clock->refused() == 0);
  }
}

TEST_CASE("A seek leaves the scene of the last marker, once", "[scene_clock][markers][seek]")
{
  markers_fixture f;
  auto& a = f.follow(*f.root);
  f.mark({{1000, 1}, {5000, 2}, {9000, 3}});
  const auto kind = GENERATE(0, 1, 2);
  CAPTURE(kind);
  const auto seek = [&](int64_t t) {
    if(kind == 0)
      f.root->offset(time_value{t});
    else if(kind == 1)
      f.root->transport(time_value{t});
    else
      f.root->loop_to(time_value{t});
    f.seen.clear();
    a.got.clear();
  };
  f.root->start();
  f.run(8);
  CHECK(f.clock->current() == 3);

  seek(6000);
  f.run(1);
  CHECK(f.seen == changes{{8, 0, 2, by_marker}});
  CHECK(a.got == got{{8, 0, 20.f}});
  // The one at the position plays
  seek(5000);
  f.run(1);
  CHECK(f.seen == changes{{9, 0, 2, by_marker}});
  CHECK(a.got == got{{9, 0, 20.f}});
  // Nothing of what played before
  seek(500);
  f.run(1, 200);
  CHECK(f.seen.empty());
  CHECK(f.clock->current() == -1);

  SECTION("a state at the date of the marker wins")
  {
    f.root->stop();
    std::shared_ptr<time_event> ev;
    f.add_interval(f.start_event(), 5000, &ev);
    f.add_interval(*ev, 50000);
    f.add_state(*ev)->scenes.push_back({f.clock, f.launch(3)});
    f.root->start();
    seek(6000);
    f.run(1);
    CHECK(f.clock->current() == 3);
    CHECK(f.seen.size() == 1);
  }
  SECTION("a later marker wins over a state")
  {
    f.root->stop();
    std::shared_ptr<time_event> ev;
    f.add_interval(f.start_event(), 4000, &ev);
    f.add_interval(*ev, 50000);
    f.add_state(*ev)->scenes.push_back({f.clock, f.launch(3)});
    f.root->start();
    seek(4500);
    f.run(1, 100);
    CHECK(f.clock->current() == 3);
    seek(6000);
    f.run(1);
    CHECK(f.clock->current() == 2);
  }
  SECTION("next is counted from the marker")
  {
    f.root->stop();
    std::shared_ptr<time_event> ev;
    f.add_interval(f.start_event(), 5500, &ev);
    f.add_interval(*ev, 50000);
    scene_request next;
    next.kind = scene_request::next;
    f.add_state(*ev)->scenes.push_back({f.clock, next});
    f.root->start();
    seek(6000);
    f.run(1);
    CHECK(f.clock->current() == 3);
  }
}

namespace
{
scene_request ask(scene_request::kind_t kind, int32_t sample = -1)
{
  return {.sample = sample, .kind = kind, .source = scene_source::gui};
}

//! Asks at a sample of a buffer, as it is played
void ask_at(markers_fixture& f, int64_t buffer, scene_request r)
{
  auto p = std::make_shared<launcher>();
  p->after_scenes = false;
  p->on_state = [&f, buffer, r](const token_request&) {
    if(f.buffer == buffer)
      f.clock->request(r);
  };
  f.root->add_time_process(p);
}
}

TEST_CASE("Markers start nothing while they are held", "[scene_clock][markers][hold]")
{
  markers_fixture f;
  auto& a = f.follow(*f.root);
  f.mark({{0, 1}, {2000, 2}, {6000, 3}, {9000, 1}});
  f.root->start();
  f.run(1);
  CHECK(!f.clock->held());
  f.clock->follow_markers(false);
  f.run(1);
  CHECK(f.clock->held());
  CHECK(f.clock->current() == 1);

  SECTION("not even at the end of a buffer")
  {
    f.mark({{0, 1}, {3839, 2}, {3840, 3}});
    f.run(3);
    CHECK(f.seen == changes{{0, 0, 1, by_marker}});
  }
  SECTION("what is launched stays")
  {
    f.clock->request(f.launch(2));
    f.run(6);
    CHECK(f.seen == changes{{0, 0, 1, by_marker}, {2, 0, 2, by_hand}});
    CHECK(a.got == got{{0, 0, 10.f}, {2, 0, 20.f}});
  }
  SECTION("what waits still starts, at the date of a marker too")
  {
    f.mark({{0, 1}, {2700, 3}, {4000, 3}});
    f.clock->request(f.launch(2, 1.));
    f.run(4);
    CHECK(f.seen == changes{{0, 0, 1, by_marker}, {3, 16, 2, by_hand}});
  }
  SECTION("until they are followed, from the next one")
  {
    f.run(3);
    f.clock->follow_markers(true);
    f.run(3);
    CHECK(!f.clock->held());
    CHECK(f.seen == changes{{0, 0, 1, by_marker}, {7, 4, 1, by_marker}});
  }
  SECTION("over a stop too")
  {
    f.root->stop();
    CHECK(f.clock->held());
    f.seen.clear();
    f.root->start();
    f.run(3);
    CHECK(f.seen.empty());
    // What is on play starts, as if there was no marker
    f.clock->set_first(2);
    f.root->stop();
    f.root->start();
    f.run(1);
    CHECK(f.clock->current() == 2);
    f.root->stop();
    f.clock->follow_markers(true);
    f.root->start();
    f.run(1);
    CHECK(f.clock->current() == 1);
  }
  SECTION("over a seek too")
  {
    GENERATE(true, false) ? f.root->offset(3000_tv) : f.root->transport(3000_tv);
    f.seen.clear();
    f.run(3);
    CHECK(f.clock->held());
    CHECK(f.seen.empty());
    CHECK(f.clock->current() == -1);
  }
}

TEST_CASE("Held markers stay so over a loop, and what plays goes on", "[scene_clock][markers][hold][loop]")
{
  markers_fixture f;
  const bool at_start = GENERATE(true, false), by_graph = GENERATE(true, false);
  CAPTURE(at_start, by_graph);
  int sent = 0;
  std::vector<scene_clock::entry> v;
  for(int32_t s : {1, 2, 3})
  {
    auto own = std::make_shared<launcher>();
    own->on_state = [&sent](const token_request&) { sent++; };
    v.push_back({s, own});
  }
  // Goes back to its start by itself, or is told to as the content of a clip
  auto itv = f.root;
  if(by_graph)
  {
    itv = f.add_interval(f.start_event(), 2 * flicks + 300);
    auto back = time_interval::create(
        {}, itv->get_end_event(), itv->get_start_event(), 0_tv, 0_tv, 0_tv);
    back->graphal = true;
    f.sc->add_time_interval(back);
    f.root->set_scene_clock({});
    itv->set_scene_clock(f.clock);
  }
  f.clock->swap_scenes(v);
  auto& a = f.follow(*itv);
  const auto follows = std::make_shared<launcher>();
  const auto other = std::make_shared<launcher>();
  follows->on_state = other->on_state = [](const token_request&) { };
  other->after_scenes = false;
  itv->add_time_process(follows);
  itv->add_time_process(other);
  f.mark({{at_start ? 0 : 100, 1}, {1500, 2}});
  const auto run = [&](int buffers) {
    while(buffers-- > 0)
    {
      f.run(1);
      if(!by_graph && f.buffer % 2 == 0)
        f.root->loop_to(0_tv);
    }
  };
  f.root->start();
  run(6);
  // Each pass starts them
  CHECK(sent >= 5);

  f.clock->follow_markers(false);
  f.clock->request(f.launch(3));
  run(1);
  a.got.clear();
  sent = 0;
  follows->starts = follows->stops = other->starts = other->stops = 0;
  const auto runs = itv->runs();
  scene_snapshot before, after;
  f.clock->read(before);

  run(9);
  if(by_graph)
  {
    CHECK(itv->runs() >= runs + 3);
    CHECK(other->starts == itv->runs() - runs);
    CHECK(other->stops == other->starts);
  }
  CHECK(follows->starts == 0);
  CHECK(follows->stops == 0);
  CHECK(f.clock->held());
  CHECK(f.clock->current() == 3);
  CHECK(f.clock->current_source() == by_hand);
  CHECK(sent == 0);
  CHECK(a.got.empty());
  f.clock->read(after);
  if(after.seq != 0)
    CHECK(after == before);

  SECTION("then follows them")
  {
    f.clock->follow_markers(true);
    run(4);
    CHECK(sent >= 2);
    CHECK(f.clock->current() != 3);
  }
  SECTION("what plays ends with a seek or a stop, and they stay held")
  {
    if(GENERATE(true, false))
    {
      f.root->transport(1000_tv);
    }
    else
    {
      f.root->stop();
      f.root->start();
    }
    f.run(1);
    CHECK(f.clock->held());
    CHECK(f.clock->current() == -1);
  }
}

TEST_CASE("A loop that does not go back at once ends what was held", "[scene_clock][markers][hold][loop]")
{
  markers_fixture f;
  const auto itv = f.add_interval(f.start_event(), 2 * flicks + 300);
  auto back = time_interval::create(
      {}, itv->get_end_event(), itv->get_start_event(), 0_tv, 0_tv, 0_tv);
  back->graphal = true;
  f.sc->add_time_interval(back);
  f.root->set_scene_clock({});
  itv->set_scene_clock(f.clock);
  const auto follows = std::make_shared<launcher>();
  follows->on_state = [](const token_request&) { };
  itv->add_time_process(follows);
  f.root->start();
  f.run(1);
  f.clock->follow_markers(false);
  f.clock->request(f.launch(3));
  f.run(1);
  CHECK(f.clock->current() == 3);
  itv->get_start_event().set_expression(expressions::make_expression_false());
  follows->stops = 0;
  f.run(3);
  CHECK(!itv->running());
  CHECK(!itv->waits_for_loop());
  CHECK(follows->stops == 1);
  CHECK(f.clock->held());
  CHECK(f.clock->current() == -1);
}

TEST_CASE("What waits while the markers are held still does after a loop", "[scene_clock][markers][hold][loop]")
{
  markers_fixture f;
  f.mark({{0, 1}});
  f.root->start();
  f.run(1);
  f.clock->follow_markers(false);
  f.clock->request(f.launch(2, 1.));
  f.run(1);
  CHECK(f.clock->pending() == 2);
  f.root->loop_to(1000_tv);
  f.run(2);
  CHECK(f.clock->pending() == 2);
  CHECK(f.clock->current() == 1);
  f.run(1);
  CHECK(f.clock->current() == 2);
}

TEST_CASE("Back to the scene of the last marker", "[scene_clock][markers][hold]")
{
  markers_fixture f;
  auto& a = f.follow(*f.root);
  int sent[4]{};
  std::vector<scene_clock::entry> v;
  for(int32_t s : {1, 2, 3})
  {
    auto own = std::make_shared<launcher>();
    own->on_state = [&sent, s](const token_request&) { sent[s]++; };
    v.push_back({s, own});
  }
  f.clock->swap_scenes(v);
  f.mark({{2000, 1}, {6000, 2}, {20000, 3}});
  f.root->start();

  SECTION("at once, between two of them")
  {
    f.run(3);
    f.clock->request(f.launch(3));
    ask_at(f, 4, ask(scene_request::back, 10));
    f.run(2);
    CHECK(f.seen
          == changes{
              {1, 72, 1, by_marker}, {3, 0, 3, by_hand}, {4, 10, 1, by_marker},
              {4, 88, 2, by_marker}});
    CHECK(sent[1] == 2);
    CHECK(a.got == got{{1, 72, 10.f}, {3, 0, 30.f}, {4, 10, 10.f}, {4, 88, 20.f}});
  }
  SECTION("what was held back starts then, and the next one by itself")
  {
    f.clock->follow_markers(false);
    f.clock->request(f.launch(3));
    f.run(6);
    CHECK(f.clock->current() == 3);
    f.clock->request(ask(scene_request::back));
    f.run(12);
    CHECK(!f.clock->held());
    CHECK(f.seen
          == changes{{0, 0, 3, by_hand}, {6, 0, 2, by_marker}, {15, 80, 3, by_marker}});
  }
  SECTION("before the first one, what plays goes on")
  {
    f.clock->follow_markers(false);
    f.clock->request(f.launch(3));
    f.run(1);
    f.clock->request(ask(scene_request::back));
    f.run(1, 600);
    CHECK(f.clock->current() == 3);
    CHECK(f.clock->current_source() == by_hand);
    CHECK(!f.clock->held());
    f.run(1);
    CHECK(f.seen.back() == markers_fixture::change{2, 12, 1, by_marker});
  }
  SECTION("what waits is forgotten")
  {
    f.run(3);
    f.clock->request(f.launch(3, 1.));
    f.clock->request(ask(scene_request::back));
    f.run(4);
    CHECK(f.clock->pending() == -1);
    CHECK(sent[3] == 0);
  }
  SECTION("the scene that plays is not started again")
  {
    f.run(3);
    f.clock->request(f.launch(1));
    f.run(1);
    CHECK(f.clock->current_source() == by_hand);
    f.seen.clear();
    f.clock->request(ask(scene_request::back));
    f.run(1, 600);
    CHECK(f.seen.empty());
    CHECK(f.clock->current_source() == by_marker);
    CHECK(sent[1] == 2);
  }
  SECTION("on the sample of a marker, that one")
  {
    const int64_t date = GENERATE(range(3840, 3862, 1));
    INFO(date);
    f.mark({{2000, 1}, {date, 2}});
    const auto sample = int32_t(std::llround((date - 3840) / 10.));
    ask_at(f, 3, ask(scene_request::back, sample));
    f.run(4);
    CHECK(f.clock->current() == 2);
    CHECK(sent[2] == 1);
  }
}

TEST_CASE("What follows the scenes of a parent holds and goes back with it",
          "[scene_clock][markers][hold]")
{
  markers_fixture f;
  auto child = f.add_interval(f.start_event(), 100000);
  auto& a = f.follow(*child);
  f.mark({{0, 1}, {2000, 2}, {6000, 3}});
  f.root->start();
  f.run(1);
  f.clock->follow_markers(false);
  f.run(2);
  CHECK(a.got == got{{0, 0, 10.f}});
  ask_at(f, 3, ask(scene_request::back, 7));
  f.run(1);
  CHECK(a.got == got{{0, 0, 10.f}, {3, 7, 20.f}});
  f.run(1);
  CHECK(a.got.back() == written{4, 88, 30.f});
}

TEST_CASE("Playing backwards goes back to the marker before", "[scene_clock][markers]")
{
  markers_fixture f;
  f.mark({{1000, 1}, {5000, 2}});
  f.root->start();
  f.run(5);
  CHECK(f.clock->current() == 2);
  f.seen.clear();
  f.run(5, -flicks);
  CHECK(f.seen == changes{{6, 12, 1, by_marker}});
  f.run(1);
  CHECK(f.clock->current() == 1);
}

TEST_CASE("Markers start on the same samples at every buffer size",
          "[scene_clock][markers][buffers]")
{
  constexpr int64_t end = 40000;
  const int size = GENERATE(1, 17, 64, 480, 2048, 4096);
  const auto play = [&](int frames) {
    std::mt19937 random(5);
    auto st = std::make_shared<execution_state>();
    st->bufferSize = frames;
    scene_clock clock{st};
    std::vector<scene_clock::entry> scenes{{1, {}}, {2, {}}, {3, {}}};
    clock.swap_scenes(scenes);
    std::vector<scene_marker> markers;
    for(int64_t t = 300; t < end; t += 700 + random() % 1500)
      markers.emplace_back(time_value{t}, 1 + int(random() % 3));
    clock.swap_markers(markers);
    std::vector<std::pair<int64_t, int>> changes;
    for(; st->samples_since_start < end; st->samples_since_start += frames)
    {
      play_alone(clock, *st, 0, frames);
      for(auto& c : clock.changes())
        if(st->samples_since_start + c.sample < end)
          changes.emplace_back(st->samples_since_start + c.sample, c.scene);
    }
    return changes;
  };
  const auto changes = play(size);
  CHECK(changes.size() > 10);
  CHECK(changes == play(128));
}
