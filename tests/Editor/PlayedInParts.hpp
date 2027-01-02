#pragma once
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/expression/expression_generic.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include <algorithm>
#include <functional>
#include <memory>
#include <vector>

namespace played_in_parts
{
//! Processes in a clip of a scenario, that plays each buffer in three parts
struct holder
{
  std::shared_ptr<ossia::scenario> scenario = std::make_shared<ossia::scenario>();
  std::vector<std::shared_ptr<ossia::time_interval>> others;
  ossia::time_value buffer;

  holder(
      auto& graph, ossia::time_interval& root, ossia::time_value buffer, int buffers,
      const std::vector<std::shared_ptr<ossia::time_process>>& processes)
      : buffer{buffer}
  {
    using namespace ossia;
    graph.add_node(scenario->node);
    const auto event = [](time_sync& s) {
      return *s.emplace(s.get_time_events().begin(), {}, {});
    };
    const auto add = [&](time_sync& from, ossia::time_value length) {
      auto to = std::make_shared<time_sync>();
      scenario->add_time_sync(to);
      auto itv
          = time_interval::create({}, *event(from), *event(*to), length, length, length);
      scenario->add_time_interval(itv);
      graph.add_node(itv->node);
      return itv;
    };
    auto held = add(*scenario->get_start_time_sync(), buffer * 1000.);
    for(auto& p : processes)
    {
      root.remove_time_process(p.get());
      held->add_time_process(p);
    }
    for(int i = 0; i < 2 * buffers; i++)
    {
      auto from = std::make_shared<time_sync>();
      from->set_start(true);
      from->set_expression(expressions::make_expression_false());
      scenario->add_time_sync(from);
      others.push_back(add(*from, buffer * (1. / 16.)));
    }
    root.add_time_process(scenario);
  }

  //! Once it plays
  void cut()
  {
    for(std::size_t i = 0; i < others.size(); i++)
      scenario->request_start_interval_at(
          *others[i], buffer * (double(i / 2) + (i % 2 ? 0.625 : 0.3125)));
  }
};

//! True from the `yes`th time it is looked at
struct asked final : ossia::expressions::expression_generic_base
{
  std::function<int64_t()> now;
  std::vector<int64_t>& at;
  std::size_t yes;
  asked(std::function<int64_t()> now, std::vector<int64_t>& at, std::size_t yes)
      : now{std::move(now)}
      , at{at}
      , yes{yes}
  {
  }
  void update() override { }
  bool evaluate() const override
  {
    at.push_back(now());
    return at.size() >= yes;
  }
  void on_first_callback_added(ossia::expressions::expression_generic&) override { }
  void on_removing_last_callback(ossia::expressions::expression_generic&) override { }
};

//! How often it was looked at in a buffer, at most
inline std::ptrdiff_t times_in_a_buffer(const std::vector<int64_t>& at)
{
  std::ptrdiff_t res = 0;
  for(auto buffer : at)
    res = std::max(res, std::ranges::count(at, buffer));
  return res;
}
}
