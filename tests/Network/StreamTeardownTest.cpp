#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/sockets/framing.hpp>

#include "include_catch.hpp"

#include <boost/asio/ip/tcp.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#if defined(OSSIA_PROTOCOL_OSC)

using namespace std::chrono_literals;
using namespace ossia::net;

namespace
{
uint16_t free_tcp_port()
{
  boost::asio::io_context io;
  boost::asio::ip::tcp::acceptor a{io, {boost::asio::ip::address_v4::loopback(), 0}};
  return a.local_endpoint().port();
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

#endif
