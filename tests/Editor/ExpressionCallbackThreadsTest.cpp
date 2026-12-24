// The callbacks of an expression while one thread writes the parameters it
// observes and another adds and removes its callbacks, as time_sync does on
// the execution thread when a trigger starts and stops being observed.
#include <ossia/detail/config.hpp>

#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/local/local.hpp>

#include "include_catch.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <thread>

using namespace ossia;
using namespace std::chrono_literals;

namespace
{
struct fixture
{
  net::generic_device dev{std::make_unique<net::multiplex_protocol>(), "dev"};
  net::parameter_base& p{
      *net::create_node(dev.get_root_node(), "/a").create_parameter(val_type::INT)};
  net::parameter_base& q{
      *net::create_node(dev.get_root_node(), "/b").create_parameter(val_type::INT)};

  expression_ptr atom(net::parameter_base& x)
  {
    return expressions::make_expression_atom(
        destination{x}, expressions::comparator::GREATER,
        ossia::value{10});
  }
};

// Writes p and q on one thread while `change` runs on another, for `duration`.
// A thread that stops moving for 3 s is a hang: the test aborts, as joining
// would wait for ever.
void run_both(fixture& f, std::function<void()> change, std::chrono::milliseconds duration)
{
  std::atomic<long> writes{}, changes{};
  std::atomic_bool stop{}, writer_done{}, changer_done{};
  std::thread writer{[&] {
    for(int i = 0; !stop; i++)
    {
      f.p.push_value(i & 15);
      f.q.push_value(i & 15);
      writes++;
    }
    writer_done = true;
  }};
  std::thread changer{[&] {
    while(!stop)
    {
      change();
      changes++;
    }
    changer_done = true;
  }};

  const auto start = std::chrono::steady_clock::now();
  auto w_moved = start, c_moved = start;
  long last_w = -1, last_c = -1;
  while(!(writer_done && changer_done))
  {
    std::this_thread::sleep_for(1ms);
    const auto now = std::chrono::steady_clock::now();
    if(now - start >= duration)
      stop = true;
    const long w = writes, c = changes;
    if(w != last_w || writer_done)
    {
      last_w = w;
      w_moved = now;
    }
    if(c != last_c || changer_done)
    {
      last_c = c;
      c_moved = now;
    }
    if(now - w_moved > 3s || now - c_moved > 3s)
    {
      std::fprintf(stderr, "HANG: %ld writes, %ld changes\n", w, c);
      std::fflush(stderr);
      std::abort();
    }
  }
  writer.join();
  changer.join();
  CHECK(writes > 0);
  CHECK(changes > 0);
}
}

TEST_CASE("expression_callback_removed_while_its_parameter_is_written", "[expression]")
{
  fixture f;
  auto expr = f.atom(f.p);
  run_both(f, [&] {
    auto it = expressions::add_callback(*expr, [](bool) { });
    expressions::remove_callback(*expr, it);
  }, 1500ms);
}

TEST_CASE("expression_not_and_composition_while_written", "[expression]")
{
  fixture f;
  auto neg = expressions::make_expression_not(f.atom(f.p));
  auto both = expressions::make_expression_composition(
      f.atom(f.p), expressions::binary_operator::AND, f.atom(f.q));
  run_both(f, [&] {
    auto a = expressions::add_callback(*neg, [](bool) { });
    auto b = expressions::add_callback(*both, [](bool) { });
    expressions::remove_callback(*neg, a);
    expressions::remove_callback(*both, b);
  }, 1500ms);
}

TEST_CASE("time_sync_observed_and_released_while_written", "[expression]")
{
  fixture f;
  auto sync = std::make_shared<time_sync>();
  sync->set_expression(f.atom(f.p));
  run_both(f, [&] {
    sync->observe_expression(true, [](bool) { });
    sync->observe_expression(false);
  }, 1500ms);
}

TEST_CASE("expression_callbacks_keep_their_place", "[expression]")
{
  // Removing the first callback added leaves the second one
  fixture f;
  auto e = f.atom(f.p);
  int a{}, b{};
  auto ia = expressions::add_callback(*e, [&](bool) { a++; });
  expressions::add_callback(*e, [&](bool) { b++; });
  expressions::remove_callback(*e, ia);
  f.p.push_value(1);
  CHECK(a == 0);
  CHECK(b == 1);
  CHECK(e->target<expressions::expression_atom>()->callback_count() == 1);
}

#if defined(__cpp_exceptions)
TEST_CASE("expression_third_callback_is_refused", "[expression]")
{
  fixture f;
  auto e = f.atom(f.p);
  expressions::add_callback(*e, [](bool) { });
  expressions::add_callback(*e, [](bool) { });
  CHECK_THROWS_AS(expressions::add_callback(*e, [](bool) { }), std::length_error);
  CHECK(e->target<expressions::expression_atom>()->callback_count() == 2);
}
#endif
