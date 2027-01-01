// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "include_catch.hpp"

#include <ossia/network/base/parameter_data.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/local/local.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>

/**
 * The lifecycle of the protocols of a multiplex while it is used on other
 * threads: push() takes the lock of the protocols on the thread of the
 * execution, so adding, stopping or removing a protocol must not hold it
 * while that protocol works, and two of them must not lose each other's
 * change.
 */

namespace
{
using namespace std::chrono_literals;

//! Blocks in the call chosen with `block`, until release() is called
struct blocking_protocol final : ossia::net::protocol_base
{
  enum which
  {
    none,
    in_stop,
    in_set_device
  };

  explicit blocking_protocol(which b)
      : protocol_base{flags{SupportsMultiplex}}
      , block{b}
      , released_future{released.get_future().share()}
  {
  }

  bool pull(ossia::net::parameter_base&) override { return false; }
  bool push(const ossia::net::parameter_base&, const ossia::value&) override
  {
    pushed++;
    return true;
  }
  bool push_raw(const ossia::net::full_parameter_data&) override { return false; }
  bool observe(ossia::net::parameter_base&, bool) override { return false; }
  bool update(ossia::net::node_base&) override { return false; }

  void set_device(ossia::net::device_base&) override
  {
    if(block == in_set_device)
      wait();
  }
  void stop() override
  {
    if(block == in_stop)
      wait();
  }

  void wait()
  {
    entered = true;
    released_future.wait();
  }
  void release() { released.set_value(); }

  const which block;
  std::promise<void> released;
  std::shared_future<void> released_future;
  std::atomic_bool entered{};
  std::atomic_int pushed{};
};

template <typename F>
bool wait_until(F&& f, std::chrono::milliseconds timeout = 5s)
{
  const auto end = std::chrono::steady_clock::now() + timeout;
  while(!f())
  {
    if(std::chrono::steady_clock::now() > end)
      return false;
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

struct fixture
{
  fixture()
      : device{std::make_unique<ossia::net::multiplex_protocol>(), "mux"}
      , mux{static_cast<ossia::net::multiplex_protocol&>(device.get_protocol())}
  {
    auto node = device.create_child("a");
    param = node->create_parameter(ossia::val_type::INT);
  }

  ossia::net::generic_device device;
  ossia::net::multiplex_protocol& mux;
  ossia::net::parameter_base* param{};
};
}

TEST_CASE("test_multiplex_push_while_a_protocol_is_added", "[multiplex]")
{
  // set_device() of the protocol being added may take its time (an OSCQuery
  // server binds, a WebSocket connects): a push meanwhile still goes to the
  // protocols already there.
  fixture f;
  auto first = std::make_unique<blocking_protocol>(blocking_protocol::none);
  auto& first_ref = *first;
  f.mux.expose_to(std::move(first));

  auto slow = std::make_unique<blocking_protocol>(blocking_protocol::in_set_device);
  auto& slow_ref = *slow;
  std::thread adding{[&] { f.mux.expose_to(std::move(slow)); }};
  REQUIRE(wait_until([&] { return slow_ref.entered.load(); }));

  std::atomic_bool pushed{};
  std::thread pushing{[&] {
    f.mux.push(*f.param, ossia::value{1});
    pushed = true;
  }};
  CHECK(wait_until([&] { return pushed.load(); }, 2s));
  CHECK(first_ref.pushed == 1);

  slow_ref.release();
  adding.join();
  pushing.join();
  CHECK(f.mux.get_protocols().size() == 2);
}

TEST_CASE("test_multiplex_push_while_its_protocols_stop", "[multiplex]")
{
  fixture f;
  auto slow = std::make_unique<blocking_protocol>(blocking_protocol::in_stop);
  auto& slow_ref = *slow;
  f.mux.expose_to(std::move(slow));

  std::thread stopping{[&] { f.mux.stop(); }};
  REQUIRE(wait_until([&] { return slow_ref.entered.load(); }));

  std::atomic_bool pushed{};
  std::thread pushing{[&] {
    f.mux.push(*f.param, ossia::value{1});
    pushed = true;
  }};
  CHECK(wait_until([&] { return pushed.load(); }, 2s));

  slow_ref.release();
  stopping.join();
  pushing.join();
  CHECK(f.mux.get_protocols().size() == 1);
}

TEST_CASE("test_multiplex_protocol_removed_while_it_stops", "[multiplex]")
{
  // A protocol removed while the multiplex stops is gone afterwards, rather
  // than put back by stop()
  fixture f;
  auto slow = std::make_unique<blocking_protocol>(blocking_protocol::in_stop);
  auto& slow_ref = *slow;
  f.mux.expose_to(std::move(slow));

  std::thread stopping{[&] { f.mux.stop(); }};
  REQUIRE(wait_until([&] { return slow_ref.entered.load(); }));

  std::thread removing{[&] { f.mux.stop_expose_to(slow_ref); }};
  std::this_thread::sleep_for(50ms);

  slow_ref.release();
  stopping.join();
  removing.join();
  CHECK(f.mux.get_protocols().empty());
}

TEST_CASE("test_multiplex_adds_many_protocols", "[multiplex]")
{
  fixture f;
  std::vector<blocking_protocol*> added;
  for(int i = 0; i < 40; i++)
  {
    auto p = std::make_unique<blocking_protocol>(blocking_protocol::none);
    added.push_back(p.get());
    f.mux.expose_to(std::move(p));
  }
  REQUIRE(f.mux.get_protocols().size() == 40);
  for(std::size_t i = 0; i < added.size(); i++)
    CHECK(f.mux.get_protocols()[i].get() == added[i]);

  f.mux.push(*f.param, ossia::value{1});
  for(auto* p : added)
    CHECK(p->pushed == 1);

  for(std::size_t i = 0; i < added.size(); i += 2)
    f.mux.stop_expose_to(*added[i]);
  CHECK(f.mux.get_protocols().size() == 20);
  f.mux.clear();
  CHECK(f.mux.get_protocols().empty());
}

TEST_CASE("test_multiplex_changed_while_its_protocols_stop", "[multiplex]")
{
  // A protocol stopping waits for its handlers, which may stop, clear or
  // change the multiplex: none of that waits for the stop to end
  fixture f;
  auto slow = std::make_unique<blocking_protocol>(blocking_protocol::in_stop);
  auto& slow_ref = *slow;
  f.mux.expose_to(std::move(slow));
  auto other = std::make_unique<blocking_protocol>(blocking_protocol::none);
  auto& other_ref = *other;
  f.mux.expose_to(std::move(other));

  std::thread stopping{[&] { f.mux.stop(); }};
  REQUIRE(wait_until([&] { return slow_ref.entered.load(); }));

  std::atomic_int done{};
  std::thread changing{[&] {
    f.mux.stop();
    done++;
    f.mux.stop_expose_to(other_ref);
    done++;
    f.mux.expose_to(std::make_unique<blocking_protocol>(blocking_protocol::none));
    done++;
    f.mux.clear();
    done++;
  }};
  CHECK(wait_until([&] { return done == 4; }, 2s));

  slow_ref.release();
  stopping.join();
  changing.join();
  CHECK(f.mux.get_protocols().empty());
}

namespace
{
//! Records what it is told to observe; blocks while observing `block_on`
struct observing_protocol final : ossia::net::protocol_base
{
  explicit observing_protocol(std::atomic_bool& destroyed)
      : protocol_base{flags{SupportsMultiplex}}
      , destroyed{destroyed}
      , released_future{released.get_future().share()}
  {
  }
  ~observing_protocol() override { destroyed = true; }

  bool pull(ossia::net::parameter_base&) override { return false; }
  bool push(const ossia::net::parameter_base&, const ossia::value&) override
  {
    return false;
  }
  bool push_raw(const ossia::net::full_parameter_data&) override { return false; }
  bool observe(ossia::net::parameter_base& p, bool b) override
  {
    return observe_quietly(p, b);
  }
  bool observe_quietly(ossia::net::parameter_base& p, bool b) override
  {
    if(&p == block_on && b)
    {
      entered = true;
      released_future.wait_for(5s);
    }
    if(&p == watched)
      watched_observed = b;
    return true;
  }
  bool update(ossia::net::node_base&) override { return false; }

  std::atomic_bool& destroyed;
  ossia::net::parameter_base* block_on{};
  ossia::net::parameter_base* watched{};
  std::promise<void> released;
  std::shared_future<void> released_future;
  std::atomic_bool entered{};
  std::atomic_bool watched_observed{};
};

struct two_parameters
{
  two_parameters()
      : device{std::make_unique<ossia::net::multiplex_protocol>(), "mux"}
      , mux{static_cast<ossia::net::multiplex_protocol&>(device.get_protocol())}
  {
    a = device.create_child("a")->create_parameter(ossia::val_type::INT);
    b = device.create_child("b")->create_parameter(ossia::val_type::INT);
    b->add_callback([](const ossia::value&) {});
  }

  ossia::net::generic_device device;
  ossia::net::multiplex_protocol& mux;
  ossia::net::parameter_base* a{};
  ossia::net::parameter_base* b{};
};
}

TEST_CASE("test_multiplex_first_listener_while_a_protocol_is_exposed", "[multiplex]")
{
  // The protocol being exposed has passed `a`, and is held on `b`: a first
  // listener of `a` added then reaches it
  two_parameters f;
  std::atomic_bool destroyed{};
  auto p = std::make_unique<observing_protocol>(destroyed);
  auto& proto = *p;
  proto.block_on = f.b;
  proto.watched = f.a;

  std::thread exposing{[&] { f.mux.expose_to(std::move(p)); }};
  REQUIRE(wait_until([&] { return proto.entered.load(); }));

  std::atomic_bool added{};
  std::thread adding{[&] {
    f.a->add_callback([](const ossia::value&) {});
    added = true;
  }};
  CHECK(wait_until([&] { return added.load(); }, 2s));

  proto.released.set_value();
  exposing.join();
  adding.join();
  CHECK(proto.watched_observed);
}

TEST_CASE("test_multiplex_last_listener_while_a_protocol_is_exposed", "[multiplex]")
{
  two_parameters f;
  auto it = f.a->add_callback([](const ossia::value&) {});
  std::atomic_bool destroyed{};
  auto p = std::make_unique<observing_protocol>(destroyed);
  auto& proto = *p;
  proto.block_on = f.b;
  proto.watched = f.a;

  std::thread exposing{[&] { f.mux.expose_to(std::move(p)); }};
  REQUIRE(wait_until([&] { return proto.entered.load(); }));
  CHECK(proto.watched_observed);

  std::atomic_bool removed{};
  std::thread removing{[&] {
    f.a->remove_callback(it);
    removed = true;
  }};
  CHECK(wait_until([&] { return removed.load(); }, 2s));

  proto.released.set_value();
  exposing.join();
  removing.join();
  CHECK(!proto.watched_observed);
}

TEST_CASE("test_multiplex_protocol_removed_while_it_is_exposed", "[multiplex]")
{
  // Removed, or cleared, while it is told what to observe: it is destroyed
  // once that is done
  for(bool by_clear : {false, true})
  {
    two_parameters f;
    std::atomic_bool destroyed{};
    auto p = std::make_unique<observing_protocol>(destroyed);
    auto& proto = *p;
    proto.block_on = f.b;

    std::thread exposing{[&] { f.mux.expose_to(std::move(p)); }};
    REQUIRE(wait_until([&] { return proto.entered.load(); }));

    if(by_clear)
      f.mux.clear();
    else
      f.mux.stop_expose_to(proto);
    CHECK(f.mux.get_protocols().empty());
    CHECK(!destroyed);

    proto.released.set_value();
    exposing.join();
    CHECK(destroyed);
  }
}

namespace
{
struct throwing_protocol final : ossia::net::protocol_base
{
  throwing_protocol()
      : protocol_base{flags{SupportsMultiplex}}
  {
  }
  void set_device(ossia::net::device_base&) override
  {
    throw std::runtime_error{"port taken"};
  }
  bool pull(ossia::net::parameter_base&) override { return false; }
  bool push(const ossia::net::parameter_base&, const ossia::value&) override
  {
    return false;
  }
  bool push_raw(const ossia::net::full_parameter_data&) override { return false; }
  bool observe(ossia::net::parameter_base&, bool) override { return true; }
  bool update(ossia::net::node_base&) override { return false; }
};
}

TEST_CASE("test_multiplex_protocol_that_throws_when_exposed", "[multiplex]")
{
  // A protocol whose set_device() throws, e.g. an OSCQuery server whose port
  // is taken: the protocols exposed and removed after it are still destroyed
  two_parameters f;
  CHECK_THROWS(f.mux.expose_to(std::make_unique<throwing_protocol>()));

  std::atomic_bool destroyed{};
  f.mux.expose_to(std::make_unique<observing_protocol>(destroyed));
  REQUIRE(f.mux.get_protocols().size() == 1);
  f.mux.clear();
  CHECK(destroyed);
}

TEST_CASE("test_multiplex_device_given_to_a_protocol_that_throws", "[multiplex]")
{
  two_parameters f;
  ossia::net::multiplex_protocol mux;
  std::atomic_bool first_destroyed{}, later_destroyed{};
  mux.expose_to(std::make_unique<observing_protocol>(first_destroyed));
  mux.expose_to(std::make_unique<throwing_protocol>());
  CHECK_THROWS(mux.set_device(f.device));
  CHECK(mux.get_protocols().size() == 1);

  mux.expose_to(std::make_unique<observing_protocol>(later_destroyed));
  CHECK(mux.get_protocols().size() == 2);
  mux.clear();
  CHECK(first_destroyed);
  CHECK(later_destroyed);
}
