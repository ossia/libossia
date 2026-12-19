// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "UnixSocketTestUtils.hpp"
#include "include_catch.hpp"

#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/base/parameter.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/local/local.hpp>
#include <ossia/network/osc/osc.hpp>
#include <ossia/protocols/osc/osc_factory.hpp>

#include <boost/asio/dispatch.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/local/datagram_protocol.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>

/**
 * An OSC device destroyed while datagrams arrive.
 *
 * score destroys a device on the thread of the network context
 * (Device::releaseDevice: get_protocol().stop() then the last reference dropped,
 * both dispatched to a strand of the context, the GUI thread waiting on futures).
 * The C API, ossia-max or Python destroy it on their own thread while the
 * context runs on another one.
 *
 * When the receive handler of a datagram socket re-arms async_receive_from and
 * a datagram is already waiting, asio reads it at once and queues the completion
 * as a successful one. A destruction queued before that completion runs first:
 * closing the socket only aborts operations still pending in the reactor, not
 * this one.
 *
 * Use-after-free: run under AddressSanitizer or ThreadSanitizer, a Release build
 * usually survives it.
 */

namespace
{
//! "/foo" ,i 1
constexpr unsigned char osc_foo_int[]
    = {'/', 'f', 'o', 'o', 0, 0, 0, 0, ',', 'i', 0, 0, 0, 0, 0, 1};

struct udp_transport
{
  uint16_t port{};

  std::unique_ptr<ossia::net::protocol_base>
  make(const ossia::net::network_context_ptr& ctx) const
  {
    ossia::net::osc_protocol_configuration conf;
    conf.mode = ossia::net::osc_protocol_configuration::HOST;
    conf.version = ossia::net::osc_protocol_configuration::OSC1_0;
    ossia::net::udp_configuration udp;
    udp.local = ossia::net::inbound_socket_configuration{"127.0.0.1", port};
    udp.remote
        = ossia::net::outbound_socket_configuration{"127.0.0.1", uint16_t(port + 1)};
    conf.transport = udp;
    return ossia::net::make_osc_protocol(ctx, conf);
  }

  struct sender
  {
    explicit sender(const udp_transport& t)
        : endpoint{boost::asio::ip::make_address("127.0.0.1"), t.port}
    {
    }

    void send()
    {
      boost::system::error_code ec;
      socket.send_to(
          boost::asio::buffer(osc_foo_int, sizeof(osc_foo_int)), endpoint, 0, ec);
    }

    boost::asio::io_context context;
    boost::asio::ip::udp::socket socket{context, boost::asio::ip::udp::v4()};
    boost::asio::ip::udp::endpoint endpoint;
  };
};

#if defined(BOOST_ASIO_HAS_LOCAL_SOCKETS)
struct unix_transport
{
  std::string path;

  std::unique_ptr<ossia::net::protocol_base>
  make(const ossia::net::network_context_ptr& ctx) const
  {
    ossia::net::osc_protocol_configuration conf;
    conf.mode = ossia::net::osc_protocol_configuration::HOST;
    conf.version = ossia::net::osc_protocol_configuration::OSC1_0;
    ossia::net::unix_dgram_configuration unix_conf;
    unix_conf.local = ossia::net::receive_fd_configuration{{path}};
    // Written to only when the device sends, which it does not here
    unix_conf.remote = ossia::net::send_fd_configuration{{path + ".out"}};
    conf.transport = unix_conf;
    return ossia::net::make_osc_protocol(ctx, conf);
  }

  struct sender
  {
    explicit sender(const unix_transport& t)
        : endpoint{t.path}
    {
      socket.open();
      // A Unix datagram socket blocks while the queue of the receiver is full
      socket.non_blocking(true);
    }

    void send()
    {
      boost::system::error_code ec;
      socket.send_to(
          boost::asio::buffer(osc_foo_int, sizeof(osc_foo_int)), endpoint, 0, ec);
    }

    boost::asio::io_context context;
    boost::asio::local::datagram_protocol::socket socket{context};
    boost::asio::local::datagram_protocol::endpoint endpoint;
  };
};
#endif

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
void score_release_device(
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

//! Pumps a context run by no other thread
void pump(ossia::net::network_context& ctx)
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
  std::thread net_thread{[ctx] { ctx->run(); }};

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
    std::this_thread::sleep_for(std::chrono::microseconds(200 + 37 * (i % 50)));

    score_release_device(*ctx, std::move(dev));
  }

  sending = false;
  sender_thread.join();
  ctx->context.stop();
  net_thread.join();

  CHECK(applied > 0);
}
}

TEST_CASE("osc_device_released_while_a_datagram_is_handled", "[osc][udp][lifetime]")
{
  released_while_a_datagram_is_handled(udp_transport{23461});
}

TEST_CASE("osc_device_released_by_score_under_traffic", "[osc][udp][lifetime]")
{
  released_by_score_under_traffic(udp_transport{23471});
}

#if defined(BOOST_ASIO_HAS_LOCAL_SOCKETS)
TEST_CASE(
    "osc_device_released_while_a_datagram_is_handled_unix", "[osc][unix][lifetime]")
{
  released_while_a_datagram_is_handled(
      unix_transport{ossia_test::unix_socket_path("release_handled")});
}

TEST_CASE("osc_device_released_by_score_under_traffic_unix", "[osc][unix][lifetime]")
{
  released_by_score_under_traffic(
      unix_transport{ossia_test::unix_socket_path("release_score")});
}
#endif

namespace
{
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
  std::thread net_thread{[ctx] { ctx->run(); }};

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
    auto created = boost::asio::dispatch(
        ctx->context, boost::asio::use_future([&] {
      auto& foo = ossia::net::create_node(dev->get_root_node(), "/foo");
      auto p = foo.create_parameter(ossia::val_type::INT);
      p->add_callback([&](const ossia::value&) { applied++; });
    }));
    created.wait();
    std::this_thread::sleep_for(std::chrono::microseconds(200 + 37 * (i % 50)));
    dev.reset();
  }

  sending = false;
  sender_thread.join();
  ctx->context.stop();
  net_thread.join();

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
}

TEST_CASE(
    "osc_device_destroyed_off_the_network_thread_under_traffic", "[osc][udp][lifetime]")
{
  destroyed_off_the_network_thread_under_traffic(udp_transport{23481});
}

TEST_CASE("osc_device_stopped_applies_nothing", "[osc][udp][lifetime]")
{
  stopped_device_applies_nothing(udp_transport{23491});
}

#if defined(BOOST_ASIO_HAS_LOCAL_SOCKETS)
TEST_CASE(
    "osc_device_destroyed_off_the_network_thread_under_traffic_unix",
    "[osc][unix][lifetime]")
{
  destroyed_off_the_network_thread_under_traffic(
      unix_transport{ossia_test::unix_socket_path("release_off_thread")});
}

TEST_CASE("osc_device_stopped_applies_nothing_unix", "[osc][unix][lifetime]")
{
  stopped_device_applies_nothing(
      unix_transport{ossia_test::unix_socket_path("release_stopped")});
}
#endif

namespace
{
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

  std::thread net_thread{[ctx] { ctx->run(); }};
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
  ctx->context.stop();
  net_thread.join();

  CHECK(applied > 0);
}
}

TEST_CASE("osc_device_receives_once_it_has_its_device", "[osc][udp][lifetime]")
{
  receives_once_it_has_its_device(udp_transport{23501});
}

TEST_CASE("osc_protocol_given_another_device_under_traffic", "[osc][udp][lifetime]")
{
  given_another_device_under_traffic(udp_transport{23541});
}

#if defined(BOOST_ASIO_HAS_LOCAL_SOCKETS)
TEST_CASE("osc_device_receives_once_it_has_its_device_unix", "[osc][unix][lifetime]")
{
  receives_once_it_has_its_device(
      unix_transport{ossia_test::unix_socket_path("release_device")});
}

TEST_CASE(
    "osc_protocol_given_another_device_under_traffic_unix", "[osc][unix][lifetime]")
{
  given_another_device_under_traffic(
      unix_transport{ossia_test::unix_socket_path("release_other_device")});
}
#endif

// The deprecated osc_protocol, which the C API, ossia-max, ossia-pd, Python and
// QML still use: its receiver runs on a thread of its own.
namespace
{
std::unique_ptr<ossia::net::protocol_base> make_deprecated_osc(uint16_t port)
{
  return std::make_unique<ossia::net::osc_protocol>(
      "127.0.0.1", uint16_t(port + 1), port);
}

bool wait_until(const std::atomic_int& n, int expected)
{
  for(int i = 0; i < 200 && n.load() != expected; i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  return n.load() == expected;
}
}

TEST_CASE("deprecated_osc_protocol_destroyed_under_traffic", "[osc][udp][lifetime]")
{
  constexpr uint16_t port = 23511;
  std::atomic_bool sending{true};
  std::thread sender_thread{[&] {
    udp_transport::sender sender{udp_transport{port}};
    while(sending.load(std::memory_order_relaxed))
      sender.send();
  }};

  std::atomic_int applied{0};
  for(int i = 0; i < 100; i++)
  {
    // The tree first, then the protocol, as ossia-python and ossia-pd expose a
    // device: the receiver thread starts once both exist.
    auto dev = std::make_unique<ossia::net::generic_device>("dev");
    auto& foo = ossia::net::create_node(dev->get_root_node(), "/foo");
    auto p = foo.create_parameter(ossia::val_type::INT);
    p->add_callback([&](const ossia::value&) { applied++; });
    static_cast<ossia::net::multiplex_protocol&>(dev->get_protocol())
        .expose_to(make_deprecated_osc(port));
    std::this_thread::sleep_for(std::chrono::microseconds(200 + 37 * (i % 50)));
    dev.reset();
  }

  sending = false;
  sender_thread.join();
  CHECK(applied > 0);
}

TEST_CASE("deprecated_osc_protocol_stopped_applies_nothing", "[osc][udp][lifetime]")
{
  constexpr uint16_t port = 23521;
  ossia::net::generic_device dev{make_deprecated_osc(port), "dev"};
  auto& foo = ossia::net::create_node(dev.get_root_node(), "/foo");
  auto p = foo.create_parameter(ossia::val_type::INT);
  std::atomic_int applied{0};
  p->add_callback([&](const ossia::value&) { applied++; });

  udp_transport::sender sender{udp_transport{port}};
  sender.send();
  REQUIRE(wait_until(applied, 1));

  dev.get_protocol().stop();
  sender.send();
  sender.send();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  CHECK(applied == 1);
}

TEST_CASE(
    "deprecated_osc_protocol_receives_once_it_has_its_device", "[osc][udp][lifetime]")
{
  // As ossia-python or ossia-pd expose a device: the tree exists, the protocol
  // is made, then given to the device's multiplex.
  constexpr uint16_t port = 23531;
  ossia::net::generic_device dev{"dev"};
  auto& foo = ossia::net::create_node(dev.get_root_node(), "/foo");
  auto p = foo.create_parameter(ossia::val_type::INT);
  std::atomic_int applied{0};
  p->add_callback([&](const ossia::value&) { applied++; });

  auto proto = make_deprecated_osc(port);
  udp_transport::sender sender{udp_transport{port}};
  sender.send();
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  static_cast<ossia::net::multiplex_protocol&>(dev.get_protocol())
      .expose_to(std::move(proto));
  CHECK(wait_until(applied, 1));
}
