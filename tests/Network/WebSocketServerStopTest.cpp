#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/sockets/websocket_server.hpp>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

namespace
{
using tcp = boost::asio::ip::tcp;

bool can_connect(uint16_t port)
{
  boost::asio::io_context ctx;
  tcp::socket s{ctx};
  boost::system::error_code ec;
  s.connect({boost::asio::ip::address_v4::loopback(), port}, ec);
  return !ec;
}

//! Connects to a port and leaves, over and over, from several threads
struct visitors
{
  std::atomic<uint16_t> port{};
  std::atomic_bool running{true};
  std::atomic_int visits{};
  std::vector<std::thread> threads;

  visitors()
  {
    for(int i = 0; i < 4; i++)
      threads.emplace_back([this] {
        while(running)
        {
          if(const uint16_t p = port; p && can_connect(p))
            visits++;
          else
            std::this_thread::yield();
        }
      });
  }

  ~visitors()
  {
    running = false;
    for(auto& t : threads)
      t.join();
  }
};

uint16_t listen(ossia::net::websocket_server& server)
{
  server.set_open_handler([](auto&&) {});
  server.set_close_handler([](auto&&) {});
  server.set_message_handler(
      [](auto&&...) { return ossia::net::server_reply{std::string{}}; });
  server.listen(0);
  boost::system::error_code ec;
  return server.impl().get_local_endpoint(ec).port();
}

constexpr int rounds = 1500;
}

TEST_CASE("a WebSocket server stops while clients connect", "[websocket]")
{
  visitors v;
  for(int i = 0; i < rounds; i++)
  {
    ossia::net::websocket_server server;
    const auto port = listen(server);
    REQUIRE(port != 0);
    std::thread network{[&] { server.run(); }};

    v.port = port;
    std::this_thread::sleep_for(std::chrono::microseconds(200 + (i * 37) % 800));
    v.port = 0;
    server.stop();
    network.join();
  }
  CHECK(v.visits > 0);
}

TEST_CASE("a WebSocket server on a shared context stops while clients connect", "[websocket]")
{
  auto ctx = std::make_shared<ossia::net::network_context>();
  auto work = boost::asio::make_work_guard(ctx->context);
  std::thread network{[&] { ctx->context.run(); }};
  {
    visitors v;
    for(int i = 0; i < rounds; i++)
    {
      ossia::net::websocket_server server{ctx};
      const auto port = listen(server);
      REQUIRE(port != 0);

      v.port = port;
      std::this_thread::sleep_for(std::chrono::microseconds(200 + (i * 37) % 800));
      v.port = 0;
      server.stop();
    }
    CHECK(v.visits > 0);
  }
  work.reset();
  ctx->context.stop();
  network.join();
}

TEST_CASE("a stopped WebSocket server no longer listens", "[websocket]")
{
  ossia::net::websocket_server server;
  const auto port = listen(server);
  std::thread network{[&] { server.run(); }};
  CHECK(can_connect(port));
  CHECK(can_connect(port));
  server.stop();
  CHECK_FALSE(can_connect(port));
  network.join();
}
