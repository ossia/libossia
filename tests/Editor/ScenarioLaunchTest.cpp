#include <ossia/detail/config.hpp>

#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/token_request.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include "include_catch.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace ossia;

namespace
{
struct probe final : time_process
{
  std::vector<token_request> tokens;
  void state(const token_request& tk) override { tokens.push_back(tk); }
  void offset_impl(ossia::time_value) override { }
  void transport_impl(ossia::time_value) override { }
};

//! A 4/4 root whose quarter is 1000 flicks, ticked in buffers of 300.
struct launch_fixture
{
  struct clip
  {
    std::shared_ptr<time_interval> itv;
    std::shared_ptr<probe> p;

    time_sync& start() const { return itv->get_start_event().get_time_sync(); }
    nodes::interval& node() const
    {
      return static_cast<nodes::interval&>(*itv->node);
    }
  };

  std::shared_ptr<time_sync> root_start = std::make_shared<time_sync>();
  std::shared_ptr<time_sync> root_end = std::make_shared<time_sync>();
  std::shared_ptr<time_interval> root;
  std::shared_ptr<scenario> sc = std::make_shared<scenario>();

  launch_fixture()
  {
    root = time_interval::create(
        {}, *add_event(*root_start), *add_event(*root_end), ossia::time_value{1000000},
        ossia::time_value{1000000}, ossia::time_value{1000000});
    root->set_time_signature_map(
        time_signature_map{{ossia::time_value{}, time_signature{4, 4}}});
    root->set_quarter_duration(1000.);
    root->add_time_process(sc);
  }

  static std::shared_ptr<time_event> add_event(time_sync& sync)
  {
    auto e = std::make_shared<time_event>(
        time_event::exec_callback{}, sync, expressions::make_expression_true());
    sync.insert(sync.get_time_events().end(), e);
    return e;
  }

  clip add_from(time_sync& start, int64_t duration, int group = -1)
  {
    auto end = std::make_shared<time_sync>();
    sc->add_time_sync(end);
    clip c;
    c.itv = time_interval::create(
        {}, *add_event(start), *add_event(*end), ossia::time_value{duration},
        ossia::time_value{duration}, ossia::time_value{duration});
    c.itv->exclusive_group = group;
    c.p = std::make_shared<probe>();
    c.itv->add_time_process(c.p);
    sc->add_time_interval(c.itv);
    return c;
  }

  //! Starts from a trigger nobody fires.
  clip add_clip(int64_t duration, int group = -1)
  {
    auto start = std::make_shared<time_sync>();
    start->set_start(true);
    start->set_expression(expressions::make_expression_false());
    sc->add_time_sync(start);
    return add_from(*start, duration, group);
  }

  void tick_to(int64_t date)
  {
    while(root->get_date().impl < date)
      root->tick(ossia::time_value{300}, token_request{});
  }
};
constexpr double one_bar = 1.;
}

TEST_CASE("a latched start trigger stops a playing interval once", "[scenario][launch]")
{
  for(bool latch : {false, true})
  {
    INFO("latch " << latch);
    launch_fixture f;
    auto a = f.add_clip(100000);
    a.start().set_trigger_latched(latch);
    f.root->start();
    f.tick_to(300);
    a.start().start_trigger_request();
    f.tick_to(900);
    REQUIRE(a.itv->running());

    a.start().start_trigger_request();
    f.tick_to(1200);
    CHECK_FALSE(a.itv->running());
    f.tick_to(2100);
    CHECK_FALSE(a.itv->running());

    a.start().start_trigger_request();
    f.tick_to(2700);
    CHECK(a.itv->running());
    f.sc->stop();
  }
}

TEST_CASE("a fade out asked during a fade in starts from its level", "[scenario][launch]")
{
  launch_fixture f;
  auto a = f.add_clip(100000);
  f.root->start();
  f.sc->request_start_interval(*a.itv, 0.);
  f.sc->set_request_fade(*a.itv, ossia::time_value{4000});

  // The gain is advanced by the graph, which does not run here.
  std::size_t played = 0;
  double level = 0.;
  auto play_to = [&](int64_t date) {
    while(f.root->get_date().impl < date)
    {
      f.tick_to(f.root->get_date().impl + 300);
      for(; played < a.p->tokens.size(); played++)
      {
        const auto [from, to] = a.node().fade_span(a.p->tokens[played]);
        CHECK(std::abs(from - level) < 0.01);
        CHECK(std::abs(to - from) < 0.35);
        level = to;
      }
    }
  };
  play_to(1200);
  CHECK(std::abs(level - 0.3) < 0.01);

  f.sc->request_stop_interval(*a.itv, 0.);
  f.sc->set_request_fade(*a.itv, ossia::time_value{900});
  play_to(1500);
  CHECK(level < 0.3);
  f.tick_to(2700);
  CHECK_FALSE(a.itv->running());
  f.sc->stop();
}

TEST_CASE("a seek leaves one running member per exclusive group", "[scenario][launch]")
{
  const bool transport = GENERATE(false, true);
  INFO("transport " << transport);

  SECTION("members that start together")
  {
    auto run = [&](bool seek) {
      launch_fixture f;
      f.sc->set_execution_mode(scenario_execution_mode::exclusive_groups);
      auto& start = *f.sc->get_start_time_sync();
      auto a = f.add_from(start, 100000, 1);
      auto b = f.add_from(start, 100000, 1);
      auto c = f.add_from(start, 100000, 2);
      auto d = f.add_from(start, 100000);
      f.root->start();
      if(seek && transport)
      {
        f.root->tick(ossia::time_value{0}, token_request{});
        f.root->transport(ossia::time_value{3000});
      }
      else if(seek)
        f.root->offset(ossia::time_value{3000});
      f.tick_to(3900);
      CHECK(a.itv->running());
      CHECK_FALSE(b.itv->running());
      CHECK(c.itv->running());
      CHECK(d.itv->running());
      if(seek)
        CHECK(b.p->tokens.size() <= 1);
      f.sc->stop();
    };
    run(false);
    run(true);
  }

  SECTION("a member started later stopped the first one")
  {
    launch_fixture f;
    f.sc->set_execution_mode(scenario_execution_mode::exclusive_groups);
    auto a = f.add_from(*f.sc->get_start_time_sync(), 100000, 1);
    auto x = f.add_from(*f.sc->get_start_time_sync(), 1000);
    auto& mid = x.itv->get_end_event().get_time_sync();
    auto b = f.add_from(mid, 1000, 1);
    f.root->start();
    if(transport)
    {
      f.root->tick(ossia::time_value{0}, token_request{});
      f.root->transport(ossia::time_value{1500});
    }
    else
      f.root->offset(ossia::time_value{1500});
    f.tick_to(1700);
    CHECK_FALSE(a.itv->running());
    CHECK(b.itv->running());
    f.sc->stop();
  }
}

TEST_CASE("a launch replaces the one its group has waiting", "[scenario][launch]")
{
  launch_fixture f;
  f.sc->set_execution_mode(scenario_execution_mode::exclusive_groups);
  auto a = f.add_clip(100000, 1);
  auto b = f.add_clip(100000, 1);
  auto c = f.add_clip(100000, 2);
  f.root->start();
  f.tick_to(900);

  SECTION("a launch at once")
  {
    f.sc->request_start_interval(*a.itv, one_bar);
    f.sc->request_start_interval(*c.itv, one_bar);
    f.sc->request_start_interval(*b.itv, 0.);
    CHECK_FALSE(f.sc->start_pending(*a.itv));
    CHECK(f.sc->start_pending(*c.itv));
    f.tick_to(4500);
    CHECK_FALSE(a.itv->running());
    CHECK(b.itv->running());
    CHECK(c.itv->running());
  }
  SECTION("for the same grid point, the first one never runs")
  {
    f.sc->request_start_interval(*a.itv, one_bar);
    f.sc->request_start_interval(*b.itv, one_bar);
    f.tick_to(4500);
    CHECK(a.itv->runs() == 0);
    CHECK(b.itv->running());
  }
  SECTION("launches at a date or after another interval stay")
  {
    REQUIRE(f.sc->request_start_interval_at(*a.itv, ossia::time_value{3000}));
    REQUIRE(f.sc->request_start_interval_after(*c.itv, *a.itv));
    f.sc->request_start_interval(*b.itv, 0.);
    CHECK(f.sc->start_pending(*a.itv));
    CHECK(f.sc->start_pending(*c.itv));
    f.tick_to(3300);
    CHECK(a.itv->running());
    CHECK_FALSE(b.itv->running());
  }
  SECTION("in other modes, nothing is replaced")
  {
    f.sc->set_execution_mode(scenario_execution_mode::parallel);
    f.sc->request_start_interval(*a.itv, one_bar);
    f.sc->request_start_interval(*b.itv, one_bar);
    f.tick_to(4500);
    CHECK(a.itv->running());
    CHECK(b.itv->running());
  }
  f.sc->stop();
}

TEST_CASE("an interval of no length gone through backwards does not play", "[scenario][launch]")
{
  launch_fixture f;
  auto a = f.add_from(*f.sc->get_start_time_sync(), 1000);
  auto z = f.add_from(a.itv->get_end_event().get_time_sync(), 0);
  auto b = f.add_from(z.itv->get_end_event().get_time_sync(), 100000);
  f.root->start();
  f.tick_to(1200);
  REQUIRE(b.itv->running());
  std::vector<scenario_execution_event> events;
  f.sc->on_interval_event
      = [&](const scenario_execution_event& e) { events.push_back(e); };

  f.root->set_speed(-1.);
  f.root->tick(ossia::time_value{300}, token_request{});

  CHECK(a.itv->running());
  CHECK(a.itv->get_date() == ossia::time_value{900});
  CHECK_FALSE(z.itv->running());
  CHECK_FALSE(b.itv->running());
  REQUIRE(events.size() == 2);
  CHECK(events[0].interval == b.itv.get());
  CHECK(events[0].kind == scenario_execution_event::stopped);
  CHECK(events[1].interval == a.itv.get());
  CHECK(events[1].kind == scenario_execution_event::started);
  CHECK(events[1].runs == 2);
  f.sc->stop();
}

TEST_CASE("an interval entered backwards is told as started", "[scenario][launch]")
{
  launch_fixture f;
  auto a = f.add_from(*f.sc->get_start_time_sync(), 1000);
  auto b = f.add_from(a.itv->get_end_event().get_time_sync(), 100000);
  std::vector<scenario_execution_event> events;
  f.sc->on_interval_event
      = [&](const scenario_execution_event& e) { events.push_back(e); };
  f.root->start();
  f.tick_to(1200);
  REQUIRE(b.itv->running());
  events.clear();

  f.root->set_speed(-1.);
  f.root->tick(ossia::time_value{300}, token_request{});

  REQUIRE(a.itv->running());
  REQUIRE_FALSE(b.itv->running());
  REQUIRE(events.size() == 2);
  // One transition, 200 into the tick
  const auto told = [&](const auto& c, auto kind) {
    return std::any_of(events.begin(), events.end(), [&](const auto& e) {
      return e.interval == c.itv.get() && e.kind == kind && e.into == ossia::time_value{200};
    });
  };
  CHECK(told(b, scenario_execution_event::stopped));
  CHECK(told(a, scenario_execution_event::started));
  f.sc->stop();
}

TEST_CASE("where an interval is entered backwards, at any speed", "[scenario][launch]")
{
  // How far b is when the tick begins, and the speeds of the clips
  const int64_t played = GENERATE(1, 75, 99, 100, 150, 151);
  const double speed = GENERATE(0.3, 0.5, 1., 1.5);
  const int64_t offset = GENERATE(0, 40);
  CAPTURE(played, speed, offset);
  constexpr int64_t tick = 300;
  launch_fixture f;
  auto a = f.add_from(*f.sc->get_start_time_sync(), 1000);
  auto b = f.add_from(a.itv->get_end_event().get_time_sync(), 100000);
  b.itv->set_speed(speed);
  f.sc->start();
  const auto run = [&](int64_t from, int64_t to, double s) {
    token_request tk{
        ossia::time_value{from}, ossia::time_value{to}, ossia::time_value{1000000}, ossia::time_value{offset}, s,
        time_signature{4, 4}, 120.};
    f.sc->state(tk);
  };
  run(0, 1000, 1.);
  while(b.itv->get_date().impl < played)
  {
    const auto date = f.sc->last_date().impl;
    run(date, date + 1, 1.);
  }
  const auto position = b.itv->get_date().impl;
  const auto date = f.sc->last_date().impl;

  std::vector<scenario_execution_event> events;
  f.sc->on_interval_event
      = [&](const scenario_execution_event& e) { events.push_back(e); };
  run(date, date - tick, -1.);
  if(position < int64_t(tick * speed))
  {
    REQUIRE(events.size() == 2);
    for(const auto& e : events)
      CHECK(e.into.impl == int64_t(position / speed));
  }
  // At the limit, there may be a fraction left to play
  for(const auto& e : events)
  {
    CHECK(e.into >= 0_tv);
    CHECK(e.into.impl <= tick);
  }
  f.sc->stop();
}

TEST_CASE("a stop asked of an interval stays when it is entered backwards", "[scenario][launch]")
{
  launch_fixture f;
  auto a = f.add_from(*f.sc->get_start_time_sync(), 1000);
  auto b = f.add_from(a.itv->get_end_event().get_time_sync(), 100000);
  f.root->start();
  f.tick_to(1200);
  REQUIRE(b.itv->running());
  f.sc->request_stop_interval_at(*a.itv, ossia::time_value{950});

  f.root->set_speed(-1.);
  f.root->tick(ossia::time_value{300}, token_request{});
  REQUIRE(a.itv->running());
  CHECK(f.sc->stop_pending(*a.itv));

  f.root->set_speed(1.);
  f.root->tick(ossia::time_value{300}, token_request{});
  CHECK_FALSE(a.itv->running());
  CHECK_FALSE(b.itv->running());
  f.sc->stop();
}
