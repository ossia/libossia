#include <ossia/detail/config.hpp>

#include <ossia/network/base/parameter_data.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/sockets/framing.hpp>

#include "include_catch.hpp"

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#if defined(OSSIA_PROTOCOL_OSC)
#include <ossia/protocols/osc/osc_factory.hpp>

using namespace std::chrono_literals;
using namespace ossia::net;
using conf = osc_protocol_configuration;

namespace
{
uint16_t free_tcp_port()
{
  boost::asio::io_context io;
  boost::asio::ip::tcp::acceptor a{io, {boost::asio::ip::address_v4::loopback(), 0}};
  return a.local_endpoint().port();
}

uint16_t free_udp_port()
{
  boost::asio::io_context io;
  boost::asio::ip::udp::socket s{io, {boost::asio::ip::udp::v4(), 0}};
  return s.local_endpoint().port();
}

template <typename F>
bool wait_until(F f, std::chrono::milliseconds timeout = 5s)
{
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while(!f())
  {
    if(std::chrono::steady_clock::now() > deadline)
      return false;
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

struct slow_callback
{
  std::atomic_bool entered{false};
  std::atomic_bool finished{false};

  void watch(generic_device& dev)
  {
    auto& node = create_node(dev.get_root_node(), "/f");
    auto* p = node.create_parameter(ossia::val_type::INT);
    p->add_callback([this](const ossia::value&) {
      if(entered.exchange(true))
        return;
      std::this_thread::sleep_for(300ms);
      finished = true;
    });
  }
};

struct context_thread
{
  std::shared_ptr<network_context> ctx = std::make_shared<network_context>();
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{
      ctx->context.get_executor()};
  std::thread thread{[c = ctx] { c->context.run(); }};
  ~context_thread()
  {
    work.reset();
    ctx->context.stop();
    thread.join();
  }
};

//! The receiving device is destroyed while one of its parameter callbacks
//! runs on the context thread: the destruction waits for it.
template <typename MakeReceiver, typename MakeSender>
void destroyed_while_receiving(
    MakeReceiver make_receiver, MakeSender make_sender, bool sender_first = false)
{
  slow_callback cb;
  context_thread t;
  std::unique_ptr<generic_device> sender;
  if(sender_first)
    sender = std::make_unique<generic_device>(make_sender(t.ctx), "sender");
  auto receiver = std::make_unique<generic_device>(make_receiver(t.ctx), "receiver");
  cb.watch(*receiver);
  if(!sender_first)
    sender = std::make_unique<generic_device>(make_sender(t.ctx), "sender");

  REQUIRE(wait_until([&] {
    sender->get_protocol().push_raw({"/f", ossia::value{1}});
    return cb.entered.load();
  }));
  receiver.reset();
  CHECK(cb.finished);
}
}

TEST_CASE(
    "Framed TCP sockets can be destroyed while their context runs",
    "[sockets][tcp][lifetime]")
{
  for(int i = 0; i < 50; i++)
  {
    INFO(i);
    auto ctx = std::make_shared<network_context>();
    auto work = boost::asio::make_work_guard(ctx->context);
    const auto port = free_tcp_port();
    std::atomic_int received{0};
    auto server = std::make_unique<tcp_size_prefix_server>(
        inbound_socket_configuration{.bind = "127.0.0.1", .port = port}, ctx->context);
    server->listen([&](const unsigned char*, std::size_t) { received++; });
    auto client = std::make_unique<tcp_size_prefix_client>(
        outbound_socket_configuration{.host = "127.0.0.1", .port = port}, ctx->context);
    client->receive([](const unsigned char*, std::size_t) {});
    client->connect();
    std::thread runner{[&] { ctx->context.run(); }};

    REQUIRE(wait_until([&] { return client->connected(); }));
    REQUIRE(wait_until([&] {
      client->write("/x\0\0,\0\0\0", 8);
      return received > 0;
    }));
    if(i % 2)
    {
      server.reset();
      client.reset();
    }
    else
    {
      client.reset();
      server.reset();
    }
    work.reset();
    ctx->context.stop();
    runner.join();
  }
}

TEST_CASE(
    "OSC over TCP: a server device waits for its callbacks when destroyed",
    "[osc][tcp][lifetime]")
{
  const auto port = free_tcp_port();
  destroyed_while_receiving(
      [=](auto ctx) {
    return make_osc_protocol(
        ctx, {conf::HOST, conf::OSC1_1, conf::SIZE_PREFIX, conf::NEVER_BUNDLE,
              tcp_server_configuration{{"127.0.0.1", port}}});
  },
      [=](auto ctx) {
    return make_osc_protocol(
        ctx, {conf::MIRROR, conf::OSC1_1, conf::SIZE_PREFIX, conf::NEVER_BUNDLE,
              tcp_client_configuration{{"127.0.0.1", port}}});
  });
}

TEST_CASE(
    "OSC over TCP: a client device waits for its callbacks when destroyed",
    "[osc][tcp][lifetime]")
{
  const auto port = free_tcp_port();
  destroyed_while_receiving(
      [=](auto ctx) {
    return make_osc_protocol(
        ctx, {conf::MIRROR, conf::OSC1_1, conf::SIZE_PREFIX, conf::NEVER_BUNDLE,
              tcp_client_configuration{{"127.0.0.1", port}}});
  },
      [=](auto ctx) {
    return make_osc_protocol(
        ctx, {conf::HOST, conf::OSC1_1, conf::SIZE_PREFIX, conf::NEVER_BUNDLE,
              tcp_server_configuration{{"127.0.0.1", port}}});
  }, true);
}

TEST_CASE(
    "OSC over WebSocket: a server device waits for its callbacks when destroyed",
    "[osc][ws][lifetime]")
{
  const auto port = free_tcp_port();
  destroyed_while_receiving(
      [=](auto ctx) {
    return make_osc_protocol(
        ctx, {conf::HOST, conf::OSC1_1, conf::SIZE_PREFIX, conf::NEVER_BUNDLE,
              ws_server_configuration{port}});
  },
      [=](auto ctx) {
    return make_osc_protocol(
        ctx, {conf::MIRROR, conf::OSC1_1, conf::SIZE_PREFIX, conf::NEVER_BUNDLE,
              ws_client_configuration{"ws://127.0.0.1:" + std::to_string(port)}});
  });
}

TEST_CASE(
    "OSC over UDP: a device waits for its callbacks when destroyed",
    "[osc][udp][lifetime]")
{
  const auto a = free_udp_port();
  const auto b = free_udp_port();
  auto udp = [](uint16_t local, uint16_t remote) {
    udp_configuration c;
    c.local = inbound_socket_configuration{.bind = "127.0.0.1", .port = local};
    c.remote = outbound_socket_configuration{.host = "127.0.0.1", .port = remote};
    return c;
  };
  destroyed_while_receiving(
      [=](auto ctx) {
    return make_osc_protocol(
        ctx, {conf::HOST, conf::OSC1_1, conf::SIZE_PREFIX, conf::NEVER_BUNDLE, udp(a, b)});
  },
      [=](auto ctx) {
    return make_osc_protocol(
        ctx, {conf::MIRROR, conf::OSC1_1, conf::SIZE_PREFIX, conf::NEVER_BUNDLE, udp(b, a)});
  });
}
#endif
