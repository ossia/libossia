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

#include <cmath>
#include <vector>

using namespace ossia;

namespace
{
struct probe final : time_process
{
  std::vector<token_request> tokens;
  void state(const token_request& tk) override { tokens.push_back(tk); }
  void offset_impl(time_value) override { }
  void transport_impl(time_value) override { }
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
        {}, *add_event(*root_start), *add_event(*root_end), time_value{1000000},
        time_value{1000000}, time_value{1000000});
    root->set_time_signature_map(
        time_signature_map{{time_value{}, time_signature{4, 4}}});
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
        {}, *add_event(start), *add_event(*end), time_value{duration},
        time_value{duration}, time_value{duration});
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
      root->tick(time_value{300}, token_request{});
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
  f.sc->set_request_fade(*a.itv, time_value{4000});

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
  f.sc->set_request_fade(*a.itv, time_value{900});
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
        f.root->tick(time_value{0}, token_request{});
        f.root->transport(time_value{3000});
      }
      else if(seek)
        f.root->offset(time_value{3000});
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
      f.root->tick(time_value{0}, token_request{});
      f.root->transport(time_value{1500});
    }
    else
      f.root->offset(time_value{1500});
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
    REQUIRE(f.sc->request_start_interval_at(*a.itv, time_value{3000}));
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
