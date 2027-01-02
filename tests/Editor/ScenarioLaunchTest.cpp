#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution_state.hpp>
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
#include <array>
#include <cmath>
#include <numeric>
#include <random>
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
    //! Runs what the last tick asked of the node
    void play(ossia::execution_state& st) const
    {
      node().begin_execution();
      for(const auto& t : node().requested_tokens)
        node().run(t, ossia::exec_state_facade{&st});
      node().requested_tokens.clear();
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
      a.node().requested_tokens.clear();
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

TEST_CASE("the images of an interval follow its ramp, and only then", "[scenario][launch]")
{
  struct shown final : nodes::graphics_opacity
  {
    std::vector<float> opacities;
    void run(
        const nodes::forward_node&, const token_request&, exec_state_facade,
        float o) noexcept override
    {
      opacities.push_back(o);
    }
  };
  execution_state state;
  state.modelToSamplesRatio = 1.;
  state.samplesToModelRatio = 1.;
  nodes::interval node;
  const auto images = std::make_shared<shown>();
  std::shared_ptr<nodes::graphics_opacity> o = images;
  node.swap_opacity(o);
  int64_t date = 0;
  const auto play = [&] {
    token_request t;
    t.prev_date = ossia::time_value{date};
    t.date = ossia::time_value{date += 100};
    node.requested_tokens = {t};
    node.run(node.requested_tokens[0], {&state});
    node.requested_tokens.clear();
    return node.opacity() == images.get();
  };

  CHECK_FALSE(play());
  node.set_fade(ossia::time_value{100}, ossia::time_value{500}, 0., 1.);
  CHECK(play());
  CHECK(play());
  CHECK(play());
  CHECK_FALSE(play());
  CHECK_FALSE(play());
  CHECK(images->opacities == std::vector<float>{0.25f, 0.5f, 0.75f});

  images->opacities.clear();
  node.set_fade(ossia::time_value{600}, ossia::time_value{800}, 1., 0.);
  CHECK(play());
  CHECK(play());
  CHECK(play());
  CHECK(images->opacities == std::vector<float>{0.5f, 0.f, 0.f});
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

  SECTION("members that start together, in another order in the scenario")
  {
    auto run = [&](bool seek) {
      launch_fixture f;
      f.sc->set_execution_mode(scenario_execution_mode::exclusive_groups);
      auto& start = *f.sc->get_start_time_sync();
      auto a = f.add_from(start, 100000, 1);
      auto b = f.add_from(start, 100000, 1);
      f.sc->remove_time_interval(a.itv);
      f.sc->add_time_interval(a.itv);
      f.root->start();
      if(seek && transport)
        f.root->transport(ossia::time_value{3000});
      else if(seek)
        f.root->offset(ossia::time_value{3000});
      f.tick_to(3900);
      // The order of the scenario, not that of the sync
      CHECK_FALSE(a.itv->running());
      CHECK(b.itv->running());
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

TEST_CASE("a seek keeps the members of the groups that playing keeps", "[scenario][launch]")
{
  // Syncs at the same dates, reached through any number of intervals of any
  // length, made in any order, with members in any order in the syncs and in
  // the scenario. Whatever the size of the ticks, the same members play: those
  // that end stop the others as well, unless they have no length.
  constexpr int group_count = 3;
  constexpr int64_t seek_date = 3000;
  enum
  {
    offset = -1,
    transport = -2
  };
  const auto run = [](unsigned seed, int64_t how, std::vector<int>& groups) {
    std::mt19937 rng{seed};
    const auto pick = [&](int n) { return int(rng() % unsigned(n)); };

    launch_fixture f;
    f.sc->set_execution_mode(scenario_execution_mode::exclusive_groups);

    struct link
    {
      int from, to;
      int64_t length;
      int group;
    };
    std::vector<link> links;
    std::vector<int> reached{0};
    int count = 1;
    for(int i = 0, n = 2 + pick(4); i < n; i++)
    {
      constexpr int64_t dates[]{950, 1000, 1000, 1000, 2000};
      int64_t left = dates[pick(5)];
      int from = 0;
      for(int parts = pick(3); parts > 0; parts--)
      {
        const int64_t length = 1 + pick(int(left - parts));
        links.push_back({from, count, length, -1});
        from = count++;
        left -= length;
      }
      links.push_back({from, count, left, -1});
      reached.push_back(count++);
    }
    const auto paths = links.size();
    groups.clear();
    for(int i = 0, n = 3 + pick(8); i < n; i++)
    {
      groups.push_back(pick(group_count));
      const int64_t length
          = std::array<int64_t, 4>{0, 1 + pick(60), 1 + pick(2000), 100000}[pick(4)];
      links.push_back(
          {reached[pick(int(reached.size()))], count++, length, groups.back()});
    }

    std::vector<std::shared_ptr<time_sync>> syncs(count);
    syncs[0] = f.sc->get_start_time_sync();
    std::vector<int> order(count - 1);
    std::iota(order.begin(), order.end(), 1);
    std::shuffle(order.begin(), order.end(), rng);
    for(int i : order)
    {
      syncs[i] = std::make_shared<time_sync>();
      f.sc->add_time_sync(syncs[i]);
    }
    std::vector<std::shared_ptr<time_interval>> intervals;
    for(const auto& l : links)
    {
      const ossia::time_value d{l.length};
      intervals.push_back(time_interval::create(
          {}, *f.add_event(*syncs[l.from]), *f.add_event(*syncs[l.to]), d, d, d));
      intervals.back()->exclusive_group = l.group;
      // An event can be anywhere in its sync
      auto& events = syncs[l.from]->get_time_events();
      std::rotate(events.begin(), events.end() - pick(2), events.end());
    }
    const std::vector members(intervals.begin() + paths, intervals.end());
    std::shuffle(intervals.begin(), intervals.end(), rng);
    for(const auto& itv : intervals)
      f.sc->add_time_interval(itv);

    f.root->start();
    if(how == offset)
      f.root->offset(ossia::time_value{seek_date});
    else if(how == transport)
      f.root->transport(ossia::time_value{seek_date});
    const ossia::time_value tick{how > 0 ? how : 300};
    constexpr ossia::time_value end{seek_date + 600};
    while(f.root->get_date() < end)
      f.root->tick(std::min(tick, end - f.root->get_date()), token_request{});

    std::vector<bool> running;
    for(const auto& itv : members)
      running.push_back(itv->running());
    f.sc->stop();
    return running;
  };

  for(unsigned seed = 0; seed < 500; seed++)
  {
    std::vector<int> groups;
    const auto expected = run(seed, 10, groups);
    for(int64_t how : {50, 64, 100, 300, 500, 700, 1000, int(offset), int(transport)})
    {
      INFO("seed " << seed << ", tick or kind of seek " << how);
      const auto kept = run(seed, how, groups);
      for(int g = 0; g < group_count; g++)
      {
        int playing = 0;
        for(std::size_t i = 0; i < groups.size(); i++)
          playing += groups[i] == g && kept[i];
        CHECK(playing <= 1);
      }
      CHECK(kept == expected);
    }
  }
}

TEST_CASE("the member of a group that plays does not depend on moves", "[scenario][launch]")
{
  launch_fixture f;
  f.sc->set_execution_mode(scenario_execution_mode::exclusive_groups);
  auto& sync = f.add_from(*f.sc->get_start_time_sync(), 1000)
                   .itv->get_end_event()
                   .get_time_sync();
  auto a = f.add_from(sync, 100000, 1);
  auto b = f.add_from(sync, 100000, 1);
  // What moving the first one to another event and back does
  auto& events = sync.get_time_events();
  const auto it = ossia::find_if(
      events, [&](const auto& ev) { return ev.get() == &a.itv->get_start_event(); });
  REQUIRE(it != events.end());
  std::rotate(it, it + 1, events.end());

  f.root->start();
  SECTION("playing")
  {
    f.tick_to(1500);
  }
  SECTION("after a seek")
  {
    f.root->offset(1500_tv);
    f.tick_to(1800);
  }
  CHECK(a.itv->running());
  CHECK_FALSE(b.itv->running());
  f.sc->stop();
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
      return e.interval == c.itv.get() && e.kind == kind
             && e.into == ossia::time_value{200};
    });
  };
  CHECK(told(b, scenario_execution_event::stopped));
  CHECK(told(a, scenario_execution_event::started));
  f.sc->stop();
}

TEST_CASE("a fade in goes on up to the fade out which cuts it", "[scenario][launch]")
{
  launch_fixture f;
  auto a = f.add_clip(100000);
  // Inside of a buffer, or between two
  const int64_t cut = GENERATE(1200, 1400);
  CAPTURE(cut);
  constexpr int64_t from = 500, fade_in = 1000, fade_out = 600;
  f.root->start();
  f.sc->request_start_interval_at(*a.itv, ossia::time_value{from});
  f.sc->set_request_fade(*a.itv, ossia::time_value{fade_in});

  const auto gain = [&](int64_t date) {
    if(date < from)
      return 1.;
    const auto in = [&](int64_t d) { return double(d - from) / fade_in; };
    if(date < cut)
      return in(date);
    return std::max(0., in(cut) * (1. - double(date - cut) / fade_out));
  };

  ossia::execution_state st;
  st.bufferSize = 300;
  double worst = 0.;
  int64_t heard = 0;
  for(int64_t date = 0; date < 2100; date += 300)
  {
    if(date + 300 > cut && date <= cut)
    {
      f.sc->request_stop_interval_at(*a.itv, ossia::time_value{cut});
      f.sc->set_request_fade(*a.itv, ossia::time_value{fade_out});
    }
    f.tick_to(date + 300);
    auto& in = *a.node().audio_in;
    in.set_channels(1);
    in.channel(0).assign(300, 1.);
    a.play(st);
    const auto& out = *a.node().audio_out;
    if(!a.itv->running())
      continue;
    heard += 300;
    for(int i = 0; i < 300; i++)
      worst = std::max(worst, std::abs(out.channel(0)[i] - gain(date + i)));
  }
  CHECK(heard >= 1200);
  CHECK(worst < 0.005);
  f.sc->stop();
}

TEST_CASE("a fade out begins after the loop its buffer goes through", "[scenario][launch]")
{
  const bool fading_in = GENERATE(false, true);
  INFO((fading_in ? "during a fade in" : "at full gain"));
  constexpr int64_t loop = 1000, fade_in = 2000, cut = 1100, fade_out = 600;

  launch_fixture f;
  auto a = f.add_from(*f.sc->get_start_time_sync(), loop);
  auto back = time_interval::create(
      {}, a.itv->get_end_event(), a.itv->get_start_event(), 0_tv, 0_tv, Infinite);
  back->graphal = true;
  f.sc->add_time_interval(back);
  f.root->start();
  if(fading_in)
  {
    f.sc->request_start_interval_at(*a.itv, 0_tv);
    f.sc->set_request_fade(*a.itv, ossia::time_value{fade_in});
  }

  const auto gain = [&](int64_t date) {
    const auto in = [&](int64_t d) { return fading_in ? double(d) / fade_in : 1.; };
    if(date < cut)
      return in(date);
    return std::max(0., in(cut) * (1. - double(date - cut) / fade_out));
  };

  ossia::execution_state st;
  st.bufferSize = 300;
  for(int64_t date = 0; date < 1500; date += 300)
  {
    if(date == 900)
    {
      f.sc->request_stop_interval_at(*a.itv, ossia::time_value{cut});
      f.sc->set_request_fade(*a.itv, ossia::time_value{fade_out});
    }
    f.tick_to(date + 300);
    auto& in = *a.node().audio_in;
    in.set_channels(1);
    in.channel(0).assign(300, 1.);
    a.play(st);
    const auto& out = *a.node().audio_out;
    REQUIRE(a.itv->running());
    double worst = 0.;
    for(int i = 0; i < 300; i++)
      worst = std::max(worst, std::abs(out.channel(0)[i] - gain(date + i)));
    CAPTURE(date);
    CHECK(worst < 0.005);
  }
  f.sc->stop();
}

TEST_CASE("the fades of a clip that plays backwards on its own", "[scenario][launch]")
{
  const bool fading_in = GENERATE(false, true);
  INFO((fading_in ? "with a fade in" : "without a fade in"));
  const double speed = GENERATE(-1., -2., -0.5);
  CAPTURE(speed);
  constexpr int64_t fade_in = 400, cut = 500, fade_out = 600;

  launch_fixture f;
  auto a = f.add_clip(100000);
  a.itv->set_speed(speed);
  f.root->start();
  f.sc->request_start_interval_at(*a.itv, 0_tv, ossia::time_value{5000});
  if(fading_in)
    f.sc->set_request_fade(*a.itv, ossia::time_value{fade_in});

  const auto gain = [&](int64_t date) {
    if(date < cut)
      return fading_in ? std::min(1., double(date) / fade_in) : 1.;
    return std::max(0., 1. - double(date - cut) / fade_out);
  };

  ossia::execution_state st;
  st.bufferSize = 300;
  for(int64_t date = 0; date < 900; date += 300)
  {
    if(date == 300)
    {
      f.sc->request_stop_interval_at(*a.itv, ossia::time_value{cut});
      f.sc->set_request_fade(*a.itv, ossia::time_value{fade_out});
    }
    f.tick_to(date + 300);
    auto& in = *a.node().audio_in;
    in.set_channels(1);
    in.channel(0).assign(300, 1.);
    a.play(st);
    const auto& out = *a.node().audio_out;
    REQUIRE(a.itv->running());
    CHECK(a.itv->get_date().impl == 5000 + int64_t((date + 300) * speed));
    double worst = 0.;
    for(int i = 0; i < 300; i++)
      worst = std::max(worst, std::abs(out.channel(0)[i] - gain(date + i)));
    CAPTURE(date);
    CHECK(worst < 0.005);
  }
  f.tick_to(1200);
  CHECK_FALSE(a.itv->running());
  f.sc->stop();
}

TEST_CASE("a legato launch follows a clip that plays backwards", "[scenario][launch]")
{
  launch_fixture f;
  auto a = f.add_clip(100000);
  auto b = f.add_clip(100000);
  a.itv->set_speed(-1.);
  f.root->start();
  f.sc->request_start_interval_at(*a.itv, 0_tv, ossia::time_value{5000});
  f.tick_to(300);
  REQUIRE(a.itv->get_date() == ossia::time_value{4700});
  f.sc->request_start_interval_at(*b.itv, ossia::time_value{500}, 0_tv, a.itv.get());
  f.tick_to(600);
  CHECK(a.itv->get_date() == ossia::time_value{4400});
  // From 4500, played for 100
  CHECK(b.itv->get_date() == ossia::time_value{4600});
  f.sc->stop();
}

TEST_CASE("a clip that plays backwards finishes where it is asked to", "[scenario][launch]")
{
  const auto mode = GENERATE(interval_stop_mode::finish, interval_stop_mode::loop_end);
  const double speed = GENERATE(-1., -2.);
  CAPTURE(int(mode), speed);
  launch_fixture f;
  auto a = f.add_clip(100000);
  auto b = f.add_from(a.itv->get_end_event().get_time_sync(), 100000);
  a.itv->set_speed(speed);
  f.root->start();
  f.sc->request_start_interval_at(*a.itv, 0_tv, ossia::time_value{5000});
  f.tick_to(300);
  REQUIRE(a.itv->running());
  if(mode == interval_stop_mode::finish)
    f.sc->request_stop_interval_at(*a.itv, ossia::time_value{500}, mode);
  else
    f.sc->request_stop_interval(*a.itv, 0., mode);
  f.tick_to(600);
  CHECK_FALSE(a.itv->running());
  CHECK(b.itv->running());
  // At 500, or at once: it does not reach the end of a loop
  CHECK(b.itv->get_date().impl == (mode == interval_stop_mode::finish ? 100 : 300));
  int64_t played = 0;
  for(const auto& t : a.p->tokens)
    played += (t.prev_date - t.date).impl;
  CHECK(
      played == int64_t(-speed * (mode == interval_stop_mode::finish ? 500 : 300)));
  f.sc->stop();
}

TEST_CASE("an end at the very end of a tick is told there", "[scenario][launch]")
{
  launch_fixture f;
  auto a = f.add_from(*f.sc->get_start_time_sync(), 600);
  auto b = f.add_from(a.itv->get_end_event().get_time_sync(), 100000);
  std::vector<std::pair<int, int64_t>> told;
  f.sc->on_interval_event = [&](const scenario_execution_event& e) {
    if(e.interval == a.itv.get() || e.interval == b.itv.get())
      told.push_back({int(e.kind), e.into.impl});
  };
  f.root->start();
  f.tick_to(900);
  CHECK(
      told
      == std::vector<std::pair<int, int64_t>>{
          {scenario_execution_event::started, 0},
          {scenario_execution_event::ended, 300},
          {scenario_execution_event::started, 300}});
  CHECK(b.itv->get_date() == 300_tv);
  f.sc->on_interval_event = {};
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

TEST_CASE("a fade in goes on through the loops of its clip", "[scenario][launch]")
{
  constexpr int64_t fade_in = 2000;
  launch_fixture f;
  auto a = f.add_from(*f.sc->get_start_time_sync(), 500);
  auto back = time_interval::create(
      {}, a.itv->get_end_event(), a.itv->get_start_event(), 0_tv, 0_tv, Infinite);
  back->graphal = true;
  f.sc->add_time_interval(back);
  f.root->start();
  f.sc->request_start_interval_at(*a.itv, 0_tv);
  f.sc->set_request_fade(*a.itv, ossia::time_value{fade_in});

  ossia::execution_state st;
  st.bufferSize = 300;
  for(int64_t date = 0; date < 2400; date += 300)
  {
    // Its fade out begins in a later buffer than the loops
    if(date == 1200)
    {
      f.sc->request_stop_interval_at(*a.itv, ossia::time_value{1400});
      f.sc->set_request_fade(*a.itv, ossia::time_value{700});
    }
    f.tick_to(date + 300);
    auto& in = *a.node().audio_in;
    in.set_channels(1);
    in.channel(0).assign(300, 1.);
    a.play(st);
    const auto& out = *a.node().audio_out;
    double worst = 0.;
    for(int i = 0; i < 300 && date + i < 2100; i++)
    {
      const double at = double(date + i);
      const double gain = at < 1400 ? at / fade_in : 0.7 * (1. - (at - 1400.) / 700.);
      worst = std::max(worst, std::abs(out.channel(0)[i] - gain));
    }
    CAPTURE(date);
    CHECK(worst < 0.005);
  }
  CHECK_FALSE(a.itv->running());
  f.sc->stop();
}

TEST_CASE("a callback takes back what falls later in the same tick", "[scenario][launch]")
{
  launch_fixture f;
  auto a = f.add_clip(100000);
  auto b = f.add_clip(100000);
  auto c = f.add_clip(100000);
  f.root->start();
  f.sc->request_start_interval_at(*b.itv, 0_tv);
  f.tick_to(300);
  REQUIRE(b.itv->running());

  f.sc->request_start_interval_at(*a.itv, ossia::time_value{350});
  f.sc->request_stop_interval_at(*b.itv, ossia::time_value{400});
  f.sc->request_start_interval_at(*c.itv, ossia::time_value{450});
  SECTION("a launch and a stop")
  {
    f.sc->on_interval_event = [&](const scenario_execution_event& e) {
      if(e.interval != a.itv.get())
        return;
      f.sc->cancel_interval_requests(*b.itv);
      f.sc->cancel_interval_requests(*c.itv);
    };
    f.tick_to(900);
    CHECK(a.itv->running());
    CHECK(b.itv->running());
    CHECK_FALSE(c.itv->running());
    CHECK(c.p->tokens.empty());
  }
  SECTION("a stop asked meanwhile is of the launch that falls later")
  {
    f.sc->on_interval_event = [&](const scenario_execution_event& e) {
      if(e.interval == a.itv.get())
        f.sc->request_stop_interval_at(*c.itv, ossia::time_value{1000});
    };
    f.tick_to(900);
    CHECK(c.itv->running());
    f.tick_to(1200);
    CHECK_FALSE(c.itv->running());
  }
  f.sc->on_interval_event = {};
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
