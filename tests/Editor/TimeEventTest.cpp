// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include <ossia/detail/config.hpp>

#include <ossia/dataflow/token_request.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include "include_catch.hpp"

#include <iostream>

using namespace ossia;

/*! test life cycle and accessors functions */
TEST_CASE("test_basic", "test_basic")
{
  auto node = std::make_shared<time_sync>();
  auto event
      = *(node->emplace(node->get_time_events().begin(), time_event::exec_callback{}));
  REQUIRE(event != nullptr);

  REQUIRE(&event->get_time_sync() == node.get());
  REQUIRE(event->get_expression() == expressions::expression_true());
  REQUIRE(event->get_status() == time_event::status::NONE);

  auto event_with_expression = *(node->emplace(
      node->get_time_events().begin(), time_event::exec_callback{},
      expressions::make_expression_false()));
  REQUIRE(event_with_expression != nullptr);

  REQUIRE(event_with_expression->get_expression() == expressions::expression_false());

  auto expression = expressions::make_expression_true();
  auto& expr_ref = *expression;
  event_with_expression->set_expression(std::move(expression));
  REQUIRE(event_with_expression->get_expression() == expr_ref);

  //! \todo test clone()
}

/*! test edition functions */
TEST_CASE("test_edition", "test_edition")
{
  auto nodeA = std::make_shared<time_sync>();
  auto eventA
      = *(nodeA->emplace(nodeA->get_time_events().begin(), time_event::exec_callback{}));

  auto nodeB = std::make_shared<time_sync>();
  auto eventB
      = *(nodeB->emplace(nodeB->get_time_events().begin(), time_event::exec_callback{}));

  auto nodeC = std::make_shared<time_sync>();
  auto eventC
      = *(nodeC->emplace(nodeC->get_time_events().begin(), time_event::exec_callback{}));

  auto interval1 = time_interval::create(
      ossia::time_interval::exec_callback{}, *eventA, *eventB, 1000_tv);
  auto interval2 = time_interval::create(
      ossia::time_interval::exec_callback{}, *eventB, *eventC, 1000_tv);
  auto interval3 = time_interval::create(
      ossia::time_interval::exec_callback{}, *eventA, *eventC, 2000_tv);

  REQUIRE(eventA->previous_time_intervals().size() == 0);
  REQUIRE(eventA->next_time_intervals().size() == 2);

  REQUIRE(eventB->previous_time_intervals().size() == 1);
  REQUIRE(eventB->next_time_intervals().size() == 1);

  REQUIRE(eventC->previous_time_intervals().size() == 2);
  REQUIRE(eventC->next_time_intervals().size() == 0);
}

TEST_CASE("test_interval_changes_events", "test_interval_changes_events")
{
  auto sync = std::make_shared<time_sync>();
  auto a = *sync->emplace(sync->get_time_events().begin(), time_event::exec_callback{});
  auto b = *sync->emplace(sync->get_time_events().begin(), time_event::exec_callback{});
  auto end = std::make_shared<time_sync>();
  auto c = *end->emplace(end->get_time_events().begin(), time_event::exec_callback{});
  auto d = *end->emplace(end->get_time_events().begin(), time_event::exec_callback{});

  auto moved = time_interval::create({}, *a, *c, 1000_tv);
  auto other = time_interval::create({}, *a, *c, 1000_tv);

  moved->set_start_event(*b);
  REQUIRE(&moved->get_start_event() == b.get());
  REQUIRE(a->next_time_intervals().size() == 1);
  REQUIRE(a->next_time_intervals()[0] == other);
  REQUIRE(b->next_time_intervals().size() == 1);
  REQUIRE(b->next_time_intervals()[0] == moved);

  moved->set_end_event(*d);
  REQUIRE(&moved->get_end_event() == d.get());
  REQUIRE(c->previous_time_intervals().size() == 1);
  REQUIRE(c->previous_time_intervals()[0] == other);
  REQUIRE(d->previous_time_intervals().size() == 1);
  REQUIRE(d->previous_time_intervals()[0] == moved);

  moved->set_start_event(*b);
  moved->set_end_event(*d);
  REQUIRE(b->next_time_intervals().size() == 1);
  REQUIRE(d->previous_time_intervals().size() == 1);

  // The previous events can go
  moved->set_start_event(*a);
  std::weak_ptr<time_event> gone = b;
  sync->remove(b);
  b.reset();
  REQUIRE(gone.expired());
  REQUIRE(&moved->get_start_event().get_time_sync() == sync.get());
}

TEST_CASE("test_event_storage", "test_event_storage")
{
  auto sync = std::make_shared<time_sync>();
  auto a = *sync->emplace(sync->get_time_events().begin(), time_event::exec_callback{});
  auto b = *sync->emplace(sync->get_time_events().begin(), time_event::exec_callback{});
  auto first = time_interval::create({}, *a, *b, 1000_tv);

  time_event::storage room{20, 20};
  const auto prepared = room.next_time_intervals.data();
  const auto previous = a->next_time_intervals().data();
  a->exchange_storage(room);
  REQUIRE(a->next_time_intervals().data() == prepared);
  REQUIRE(room.next_time_intervals.data() == previous);
  REQUIRE(a->next_time_intervals().capacity() >= 20);
  REQUIRE(a->next_time_intervals().size() == 1);
  REQUIRE(a->next_time_intervals()[0] == first);
  REQUIRE(room.next_time_intervals.empty());
  REQUIRE(room.next_time_intervals.capacity() < 20);

  while(a->next_time_intervals().size() < 20)
    time_interval::create({}, *a, *b, 1000_tv);
  REQUIRE(a->next_time_intervals().data() == prepared);

  // A smaller one changes nothing
  time_event::storage small{2, 2};
  a->exchange_storage(small);
  REQUIRE(a->next_time_intervals().data() == prepared);
  REQUIRE(a->next_time_intervals().size() == 20);
}
