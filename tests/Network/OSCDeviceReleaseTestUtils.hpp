// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#pragma once
// An OSC device destroyed, stopped or given another device while messages
// arrive, written once for any transport: see OSCDeviceReleaseUnderTrafficTest.
// A transport has make(ctx), which makes the protocol, and a sender, made from
// the transport, whose send() sends "/foo" ,i 1 to it.
#include "include_catch.hpp"

#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/base/parameter.hpp>
#include <ossia/network/base/protocol.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>

#include <boost/asio/dispatch.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>

namespace ossia_test
{
//! "/foo" ,i 1
inline constexpr unsigned char osc_foo_int[]
    = {'/', 'f', 'o', 'o', 0, 0, 0, 0, ',', 'i', 0, 0, 0, 0, 0, 1};

//! The release functions below are written for any transport
template <typename Transport>
struct device_maker
{
  const Transport& transport;
  const ossia::net::network_context_ptr& ctx;
  auto operator()() const
  {
    return std::make_shared<ossia::net::generic_device>(transport.make(ctx), "dev");
  }
};

//! What score's Device::releaseDevice does, called from a thread that is not
//! the one of the context.
inline void score_release_device(
    ossia::net::network_context& ctx, std::shared_ptr<ossia::net::device_base> dev)
{
  auto strand = boost::asio::make_strand(ctx.context);
  boost::asio::dispatch(strand, [d = dev] { d->get_protocol().stop(); });
  auto wait1 = boost::asio::dispatch(strand, boost::asio::use_future);
  wait1.wait_for(std::chrono::seconds(1));

  boost::asio::dispatch(strand, [d = std::move(dev)]() mutable { d.reset(); });
  auto wait2 = boost::asio::dispatch(strand, boost::asio::use_future);
  wait2.wait_for(std::chrono::seconds(1));
}

//! Runs a context on a thread of its own, as score does: run() again when it
//! returns, for something may stop the context (destroying a WebSocket client
//! device does: websocket_client::stop calls websocketpp's endpoint::stop,
//! which stops the io_context it was given).
struct context_thread
{
  explicit context_thread(std::shared_ptr<ossia::net::network_context> c)
      : ctx{std::move(c)}
  {
  }
  context_thread(const context_thread&) = delete;
  context_thread& operator=(const context_thread&) = delete;
  ~context_thread() { join(); }

  void join()
  {
    if(!thread.joinable())
      return;
    running = false;
    ctx->context.stop();
    thread.join();
  }

  std::shared_ptr<ossia::net::network_context> ctx;
  std::atomic_bool running{true};
  std::thread thread{[this] {
    while(running)
      ctx->run();
  }};
};

//! Pumps a context run by no other thread
inline void pump(ossia::net::network_context& ctx)
{
  for(int i = 0; i < 8; i++)
  {
    ctx.context.run_for(std::chrono::milliseconds(20));
    ctx.context.restart();
  }
}

template <typename Transport>
void released_while_a_datagram_is_handled(const Transport& transport)
{
  // The exact interleaving, on one thread: the release is posted while a
  // datagram is being handled (as score's GUI thread does while the network
  // thread is in on_input_message), and a second datagram is already waiting.
  auto ctx = std::make_shared<ossia::net::network_context>();

  auto dev = device_maker<Transport>{transport, ctx}();
  auto& foo = ossia::net::create_node(dev->get_root_node(), "/foo");
  auto param = foo.create_parameter(ossia::val_type::INT);
  REQUIRE(param);

  // 'c': a datagram reached the parameter, 'R': the device was destroyed
  std::string trace;
  auto strand = boost::asio::make_strand(ctx->context);
  param->add_callback([&](const ossia::value&) {
    trace += 'c';
    if(trace.size() > 1)
      return;
    // score: dispatch(strand, stop), then dispatch(strand, reset), both posted
    // from the GUI thread while this handler runs.
    boost::asio::post(strand, [d = dev] { d->get_protocol().stop(); });
    boost::asio::post(strand, [&trace, d = std::move(dev)]() mutable {
      d.reset();
      trace += 'R';
    });
  });

  typename Transport::sender sender{transport};
  sender.send();
  sender.send();
  sender.send();

  pump(*ctx);

  // The device is gone, and nothing was applied to it once destroyed.
  CAPTURE(trace);
  CHECK(!dev);
  CHECK(trace.starts_with('c'));
  CHECK(trace.ends_with('R'));
}

template <typename Transport>
void released_by_score_under_traffic(const Transport& transport)
{
  // As in score: the context runs on its own thread, another one sends without
  // pause, and the GUI thread creates and releases OSC devices.
  auto ctx = std::make_shared<ossia::net::network_context>();
  context_thread net_thread{ctx};

  std::atomic_bool sending{true};
  std::thread sender_thread{[&] {
    typename Transport::sender sender{transport};
    while(sending.load(std::memory_order_relaxed))
      sender.send();
  }};

  std::atomic_int applied{0};
  for(int i = 0; i < 200; i++)
  {
    auto dev = device_maker<Transport>{transport, ctx}();
    // Nodes are created on the thread of the context, as score's explorer
    // learns them; then the GUI thread waits a little and releases.
    auto created = boost::asio::dispatch(
        ctx->context, boost::asio::use_future([&] {
      auto& foo = ossia::net::create_node(dev->get_root_node(), "/foo");
      auto p = foo.create_parameter(ossia::val_type::INT);
      p->add_callback([&](const ossia::value&) { applied++; });
    }));
    created.wait();
    // A transport that connects in several steps (a WebSocket handshake) gets
    // the time to connect
    if constexpr(requires { Transport::connection_time; })
      std::this_thread::sleep_for(Transport::connection_time);
    std::this_thread::sleep_for(std::chrono::microseconds(200 + 37 * (i % 50)));

    score_release_device(*ctx, std::move(dev));
  }

  sending = false;
  sender_thread.join();
  net_thread.join();

  CHECK(applied > 0);
}

template <typename Transport>
void destroyed_off_the_network_thread_under_traffic(const Transport& transport)
{
  // As a host other than score does (the C API, ossia-max, Python): the device
  // is destroyed on the thread that made it while the context runs on its own.
  // ~generic_device stops its protocol, then clears its tree: a datagram must
  // not be applied to that tree meanwhile. The parameter is made on the thread
  // of the context: a parameter made while the context applies datagrams is
  // another matter (generic_node::create_parameter is not synchronized).
  auto ctx = std::make_shared<ossia::net::network_context>();
  context_thread net_thread{ctx};

  std::atomic_bool sending{true};
  std::thread sender_thread{[&] {
    typename Transport::sender sender{transport};
    while(sending.load(std::memory_order_relaxed))
      sender.send();
  }};

  // Destroyed on this thread while the context may be receiving on its
  // socket, a device can keep its port for a moment: the next one waits for it
  auto make_device = [&] {
    for(int tries = 0;; tries++)
    {
      try
      {
        return device_maker<Transport>{transport, ctx}();
      }
      catch(const boost::system::system_error& e)
      {
        if(e.code() != boost::asio::error::address_in_use || tries == 1000)
          throw;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }
  };

  std::atomic_int applied{0};
  {
    struct stop_threads
    {
      std::atomic_bool& sending;
      std::thread& sender;
      context_thread& net;
      ~stop_threads()
      {
        sending = false;
        sender.join();
        net.join();
      }
    } stopper{sending, sender_thread, net_thread};

    for(int i = 0; i < 200; i++)
    {
      auto dev = make_device();
      auto created = boost::asio::dispatch(
          ctx->context, boost::asio::use_future([&] {
        auto& foo = ossia::net::create_node(dev->get_root_node(), "/foo");
        auto p = foo.create_parameter(ossia::val_type::INT);
        p->add_callback([&](const ossia::value&) { applied++; });
      }));
      created.wait();
      // A transport that connects in several steps (a WebSocket handshake) gets
      // the time to connect
      if constexpr(requires { Transport::connection_time; })
        std::this_thread::sleep_for(Transport::connection_time);
      std::this_thread::sleep_for(std::chrono::microseconds(200 + 37 * (i % 50)));
      dev.reset();
    }
  }

  CHECK(applied > 0);
}

template <typename Transport>
void stopped_device_applies_nothing(const Transport& transport)
{
  auto ctx = std::make_shared<ossia::net::network_context>();
  auto dev = device_maker<Transport>{transport, ctx}();
  auto& foo = ossia::net::create_node(dev->get_root_node(), "/foo");
  auto p = foo.create_parameter(ossia::val_type::INT);
  int applied = 0;
  p->add_callback([&](const ossia::value&) { applied++; });

  typename Transport::sender sender{transport};
  sender.send();
  pump(*ctx);
  REQUIRE(applied == 1);

  dev->get_protocol().stop();
  sender.send();
  sender.send();
  pump(*ctx);
  CHECK(applied == 1);
}

template <typename Transport>
void receives_once_it_has_its_device(const Transport& transport)
{
  // A datagram that arrives before the protocol has its device waits for it,
  // rather than being read on the thread of the context while the device is
  // constructed.
  auto ctx = std::make_shared<ossia::net::network_context>();
  auto proto = transport.make(ctx);

  typename Transport::sender sender{transport};
  sender.send();
  pump(*ctx);

  auto dev = std::make_unique<ossia::net::generic_device>(std::move(proto), "dev");
  auto& foo = ossia::net::create_node(dev->get_root_node(), "/foo");
  auto p = foo.create_parameter(ossia::val_type::INT);
  int applied = 0;
  p->add_callback([&](const ossia::value&) { applied++; });

  pump(*ctx);
  CHECK(applied == 1);
}

template <typename Transport>
void given_another_device_under_traffic(const Transport& transport)
{
  // set_device() with another device, while the context applies datagrams on
  // its own thread: the device is not changed under a datagram being applied.
  auto ctx = std::make_shared<ossia::net::network_context>();
  ossia::net::generic_device second{"second"};
  auto first = device_maker<Transport>{transport, ctx}();
  std::atomic_int applied{0};
  for(ossia::net::generic_device* dev : {first.get(), &second})
  {
    auto& foo = ossia::net::create_node(dev->get_root_node(), "/foo");
    auto p = foo.create_parameter(ossia::val_type::INT);
    p->add_callback([&](const ossia::value&) { applied++; });
  }

  context_thread net_thread{ctx};
  std::atomic_bool sending{true};
  std::thread sender_thread{[&] {
    typename Transport::sender sender{transport};
    while(sending.load(std::memory_order_relaxed))
      sender.send();
  }};

  for(int i = 0; i < 200; i++)
  {
    auto& dev = i % 2 == 0 ? second : *first;
    first->get_protocol().set_device(dev);
    std::this_thread::sleep_for(std::chrono::microseconds(100 + 37 * (i % 20)));
  }
  first->get_protocol().set_device(*first);

  sending = false;
  sender_thread.join();
  first.reset();
  net_thread.join();

  CHECK(applied > 0);
}
}
