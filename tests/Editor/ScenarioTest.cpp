// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "TestUtils.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/editor/scenario/clock.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include "include_catch.hpp"

#include <functional>
#include <iostream>

using namespace ossia;
using namespace std::placeholders;

std::shared_ptr<time_interval> main_interval;
std::vector<ossia::time_value> events_date;

static void main_interval_callback(bool, ossia::time_value date)
{
  std::cout << "Main Interval : " << date << std::endl;
}

static void first_interval_callback(bool, ossia::time_value date)
{
  std::cout << "First Interval : " << date << std::endl;
}

static void second_interval_callback(bool, ossia::time_value date)
{
  std::cout << "Second Interval : " << date << std::endl;
}

void event_callback(time_event::status newStatus)
{
  ossia::time_value date = main_interval->get_date();

  switch(newStatus)
  {
    case time_event::status::NONE: {
      std::cout << "Event NONE" << std::endl;
      break;
    }
    case time_event::status::PENDING: {
      std::cout << "Event PENDING at " << date << " ms" << std::endl;
      break;
    }
    case time_event::status::FINISHED: {
      std::cout << "Event FINISHED at " << date << " ms" << std::endl;
      break;
    }
    case time_event::status::HAPPENED: {
      std::cout << "Event HAPPENED at " << date << " ms" << std::endl;
      events_date.push_back(date);
      break;
    }
    case time_event::status::DISPOSED: {
      std::cout << "Event DISPOSED at " << date << " ms" << std::endl;
      break;
    }
  }
}

/*! test life cycle and accessors functions */
TEST_CASE("test_basic", "test_basic")
{
  auto scenar = std::make_shared<scenario>();
  REQUIRE(scenar != nullptr);

  REQUIRE(scenar->get_start_time_sync() != nullptr);

  REQUIRE(scenar->get_time_syncs().size() == 1);
  REQUIRE(scenar->get_time_intervals().size() == 0);

  REQUIRE(scenar->get_start_time_sync()->get_date() == 0_tv);

  auto e_callback = std::bind(&event_callback, _1);
  auto start_event = *(scenar->get_start_time_sync()->emplace(
      scenar->get_start_time_sync()->get_time_events().begin(), e_callback));

  auto end_node = std::make_shared<time_sync>();
  auto end_event = *(end_node->emplace(end_node->get_time_events().begin(), e_callback));
  auto interval = time_interval::create(
      ossia::time_interval::exec_callback{
          [](auto&&... args) { main_interval_callback(args...); }},
      *start_event, *end_event, 1000._tv, 1000._tv, 1000._tv);

  REQUIRE(end_node->get_date() == 1000._tv);
}

/*! test edition functions */
TEST_CASE("test_edition", "test_edition")
{
  auto e_callback = std::bind(event_callback, _1);

  auto scenar = std::make_shared<scenario>();

  auto start_node = scenar->get_start_time_sync();
  auto start_event
      = *(start_node->emplace(start_node->get_time_events().begin(), e_callback));

  auto end_node = std::make_shared<time_sync>();
  scenar->add_time_sync(end_node);
  auto end_event = *(end_node->emplace(end_node->get_time_events().begin(), e_callback));

  auto interval = time_interval::create(
      ossia::time_interval::exec_callback{
          [](auto&&... args) { main_interval_callback(args...); }},
      *start_event, *end_event, 1000._tv, 1000._tv, 1000._tv);

  scenar->add_time_interval(interval);
  REQUIRE(scenar->get_time_intervals().size() == 1);
  REQUIRE(scenar->get_time_syncs().size() == 2);

  scenar->remove_time_interval(interval);
  REQUIRE(scenar->get_time_intervals().size() == 0);
  REQUIRE(scenar->get_time_syncs().size() == 2);

  auto lonely_node = std::make_shared<time_sync>();

  scenar->add_time_sync(lonely_node);
  REQUIRE(scenar->get_time_syncs().size() == 3);

  scenar->remove_time_sync(lonely_node);
  REQUIRE(scenar->get_time_syncs().size() == 2);
}

/*! test execution functions */
//! \todo maybe a way to test many scenario would be to load them from a files
TEST_CASE("test_execution", "test_execution")
{
  using namespace ossia;
  auto e_callback = std::bind(event_callback, _1);

  auto main_start_node = std::make_shared<time_sync>();
  auto main_end_node = std::make_shared<time_sync>();
  auto main_start_event = *(
      main_start_node->emplace(main_start_node->get_time_events().begin(), e_callback));
  auto main_end_event
      = *(main_end_node->emplace(main_end_node->get_time_events().begin(), e_callback));
  main_interval = time_interval::create(
      ossia::time_interval::exec_callback{
          [](auto&&... args) { main_interval_callback(args...); }},
      *main_start_event, *main_end_event, 5000._tv, 5000._tv, 5000._tv);
  ossia::clock c{*main_interval};
  using namespace std::literals;
  c.set_granularity(50ms);

  auto main_scenario = std::make_unique<scenario>();

  auto scenario_start_node = main_scenario->get_start_time_sync();

  auto first_end_node = std::make_shared<time_sync>();
  auto first_start_event = *(scenario_start_node->emplace(
      scenario_start_node->get_time_events().begin(), e_callback));
  auto first_end_event = *(
      first_end_node->emplace(first_end_node->get_time_events().begin(), e_callback));
  auto first_interval = time_interval::create(
      ossia::time_interval::exec_callback{
          [=](auto&&... args) { first_interval_callback(args...); }},
      *first_start_event, *first_end_event, 1500._tv, 1500._tv, 1500._tv);

  main_scenario->add_time_sync(first_end_node);
  main_scenario->add_time_interval(first_interval);

  auto second_end_node = std::make_shared<time_sync>();
  auto second_end_event = *(
      second_end_node->emplace(second_end_node->get_time_events().begin(), e_callback));
  auto second_interval = time_interval::create(
      ossia::time_interval::exec_callback{
          [=](auto&&... args) { second_interval_callback(args...); }},
      *first_end_event, *second_end_event, 2000._tv, 2000._tv, 2000._tv);

  main_scenario->add_time_sync(second_end_node);
  main_scenario->add_time_interval(second_interval);

  main_interval->add_time_process(std::move(main_scenario));

  main_interval->set_speed(1.);
  first_interval->set_speed(1.);
  second_interval->set_speed(1.);

  events_date.clear();
  c.start_and_tick();

  while(c.running())
    ;

  // check TimeEvents date
  REQUIRE((int)events_date.size() == 3);
  REQUIRE(events_date[0] == Zero);
  REQUIRE(events_date[1] >= first_end_node->get_date());
  // todo REQUIRE(events_date[1] < (first_end_node->get_date() + main_interval->getGranularity()));
  REQUIRE(events_date[2] >= first_end_node->get_date());
  // todo REQUIRE(events_date[2] < first_end_node->get_date() + main_interval->getGranularity());
}

namespace
{
struct played_scenario
{
  std::shared_ptr<scenario> scenar = std::make_shared<scenario>();
  std::vector<std::shared_ptr<time_interval>> intervals;
  ossia::time_value date{};

  std::shared_ptr<time_sync> sync()
  {
    auto s = std::make_shared<time_sync>();
    scenar->add_time_sync(s);
    return s;
  }
  static std::shared_ptr<time_event> event(time_sync& s, bool condition = true)
  {
    auto ev = *s.emplace(s.get_time_events().end(), time_event::exec_callback{});
    ev->set_offset_behavior(time_event::offset_behavior::EXPRESSION);
    if(!condition)
      ev->set_expression(expressions::make_expression_false());
    return ev;
  }
  std::shared_ptr<time_interval>
  interval(time_event& a, time_event& b, ossia::time_value length = 100_tv)
  {
    auto itv = time_interval::create({}, a, b, length, length, length);
    scenar->add_time_interval(itv);
    intervals.push_back(itv);
    return itv;
  }
  void tick(ossia::time_value to)
  {
    for(; date < to; date += 10_tv)
      scenar->state(simple_token_request{date, date + 10_tv});
  }
};

//! Both play the same until `to`
void play_same(played_scenario& edited, played_scenario& other, ossia::time_value to)
{
  REQUIRE(edited.date == other.date);
  while(edited.date < to)
  {
    edited.tick(edited.date + 10_tv);
    other.tick(other.date + 10_tv);
    INFO("at " << edited.date.impl);
    for(std::size_t i = 0; i < edited.intervals.size(); i++)
    {
      INFO("interval " << i);
      CHECK(edited.intervals[i]->running() == other.intervals[i]->running());
      CHECK(edited.intervals[i]->get_date() == other.intervals[i]->get_date());
      CHECK(edited.intervals[i]->runs() == other.intervals[i]->runs());
    }
  }
}
}

TEST_CASE("test_event_split_while_playing", "test_event_split_while_playing")
{
  enum arrival
  {
    before_it,
    played,
    offset,
    transport,
    launched
  };
  enum edit
  {
    split,
    joined,
    sync_split
  };
  struct chain : played_scenario
  {
    std::shared_ptr<time_sync> middle_sync = sync();
    std::shared_ptr<time_event> middle;
    std::shared_ptr<time_event> end = event(*sync());
    std::shared_ptr<time_interval> before, after;

    chain(arrival how, bool condition)
        : middle{event(*middle_sync, condition)}
        , before{interval(*event(*scenar->get_start_time_sync()), *middle)}
        // Launched by hand, it ends before the one before it
        , after{interval(*middle, *end, 60_tv)}
    {
      scenar->start();
      tick(20_tv);
      switch(how)
      {
        case before_it:
          break;
        case played:
          tick(150_tv);
          break;
        case offset:
          scenar->offset(150_tv);
          date = 150_tv;
          break;
        case transport:
          scenar->transport(150_tv);
          date = 150_tv;
          break;
        case launched:
          scenar->request_start_interval(*after, 0.);
          tick(60_tv);
          break;
      }
    }
  };

  const auto check = [](arrival how, bool condition, edit what, bool both) {
    INFO("arrival " << how << ", condition " << condition);
    INFO("edit " << what << ", both intervals " << both);
    chain edited{how, condition}, other{how, condition};
    CHECK(
        edited.after->running() == (how == launched || (how != before_it && condition)));

    const auto move = [&](time_event& to) {
      edited.after->set_start_event(to);
      if(both)
        edited.before->set_end_event(to);
    };
    auto part = edited.event(*edited.middle_sync, condition);
    move(*part);
    if(what == sync_split)
    {
      auto later = edited.sync();
      edited.middle_sync->remove(part);
      later->insert(later->get_time_events().end(), part);
      part->set_time_sync(*later);
    }
    else if(what == joined)
    {
      play_same(edited, other, edited.date + 10_tv);
      move(*edited.middle);
      edited.middle_sync->remove(part);
      part->cleanup();
      part.reset();
    }

    play_same(edited, other, 350_tv);
    CHECK(!edited.after->running());
    CHECK(edited.end->get_status() == other.end->get_status());
    edited.scenar->stop();
    other.scenar->stop();
  };

  for(const auto how : {before_it, played, offset, transport, launched})
    for(const bool condition : {true, false})
    {
      for(const auto what : {split, joined})
        for(const bool both : {false, true})
          check(how, condition, what, both);
      // The two parts of a sync which has not happened are not one anymore
      if(how != before_it)
        check(how, condition, sync_split, true);
    }
}

TEST_CASE("test_event_merge_while_playing", "test_event_merge_while_playing")
{
  struct branches : played_scenario
  {
    std::shared_ptr<time_event> happens = event(*scenar->get_start_time_sync());
    std::shared_ptr<time_event> disposed = event(*scenar->get_start_time_sync(), false);
    std::shared_ptr<time_sync> end = sync();
    std::shared_ptr<time_interval> started = interval(*happens, *event(*end));
    std::shared_ptr<time_interval> silent = interval(*disposed, *event(*end));
    std::shared_ptr<time_interval> after
        = interval(*end->get_time_events()[0], *event(*sync()));

    branches()
    {
      scenar->start();
      tick(50_tv);
    }
  };

  for(const bool into_disposed : {false, true})
  {
    INFO("into disposed " << into_disposed);
    branches edited, other;
    REQUIRE(edited.started->running());
    REQUIRE(!edited.silent->running());
    if(into_disposed)
      edited.started->set_start_event(*edited.disposed);
    else
      edited.silent->set_start_event(*edited.happens);
    play_same(edited, other, 150_tv);
    CHECK(edited.after->running());
    play_same(edited, other, 250_tv);

    // They have the same start from the next one on
    edited.scenar->stop();
    edited.scenar->start();
    edited.date = 0_tv;
    edited.tick(50_tv);
    CHECK(edited.started->running() == !into_disposed);
    CHECK(edited.silent->running() == !into_disposed);
    edited.scenar->stop();
    other.scenar->stop();
  }
}

TEST_CASE("test_event_split_order", "test_event_split_order")
{
  // Of the members of a group that start together, the order tells which plays
  struct group : played_scenario
  {
    std::shared_ptr<time_sync> middle_sync = sync();
    std::shared_ptr<time_event> middle = event(*middle_sync);

    group()
    {
      scenar->set_execution_mode(scenario_execution_mode::exclusive_groups);
      interval(*event(*scenar->get_start_time_sync()), *middle);
      for(int i = 0; i < 3; i++)
        interval(*middle, *event(*sync()))->exclusive_group = 0;
      scenar->start();
      tick(50_tv);
    }
  };

  for(int moved : {1, 2, 3})
    for(const bool seek : {false, true})
    {
      INFO("moved " << moved << ", seek " << seek);
      group edited, other;
      auto part = edited.event(*edited.middle_sync);
      edited.intervals[moved]->set_start_event(*part);
      edited.intervals[moved]->set_start_event(*edited.middle);
      edited.middle_sync->remove(part);
      if(seek)
        for(auto g : {&edited, &other})
        {
          g->scenar->transport(150_tv);
          g->date = 150_tv;
        }
      play_same(edited, other, 250_tv);
      edited.scenar->stop();
      other.scenar->stop();
    }
}
