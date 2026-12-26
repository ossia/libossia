#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/sockets/websocket_server_beast.hpp>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>
#include <boost/asio/read.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

namespace
{
using tcp = boost::asio::ip::tcp;

bool can_connect(uint16_t port, bool talk = false)
{
  boost::asio::io_context ctx;
  tcp::socket s{ctx};
  boost::system::error_code ec;
  s.connect({boost::asio::ip::address_v4::loopback(), port}, ec);
  boost::system::error_code self_ec;
  if(!ec && s.local_endpoint(self_ec) == s.remote_endpoint(self_ec))
  {
    std::fprintf(stderr, "SELF-CONNECT\n");
    return false;
  }
  if(!ec && talk)
  {
    static const std::string req
        = "GET / HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
          "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n\r\n";
    boost::system::error_code e;
    boost::asio::write(s, boost::asio::buffer(req), e);
    char b[16];
    s.read_some(boost::asio::buffer(b), e);
  }
  if(!ec)
  {
    boost::system::error_code e;
    s.set_option(boost::asio::socket_base::linger{true, 0}, e);
  }
  return !ec;
}

//! Whether a connection to the port succeeds within 200 ms. A listening port
//! on the loopback accepts at once; Windows retries a refused connection for
//! about 2 s, which this does not wait for.
bool connects_quickly(uint16_t port)
{
  boost::asio::io_context ctx;
  tcp::socket s{ctx};
  bool done = false;
  boost::system::error_code ec;
  s.async_connect(
      {boost::asio::ip::address_v4::loopback(), port},
      [&](boost::system::error_code e) {
    ec = e;
    done = true;
  });
  ctx.run_for(std::chrono::milliseconds(200));
  if(!done)
    return false;
  boost::system::error_code self_ec;
  if(!ec && s.local_endpoint(self_ec) == s.remote_endpoint(self_ec))
    return false;
  if(!ec)
  {
    boost::system::error_code e;
    s.set_option(boost::asio::socket_base::linger{true, 0}, e);
  }
  return !ec;
}

bool still_listening(uint16_t port)
{
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
  while(connects_quickly(port))
  {
    if(std::chrono::steady_clock::now() > end)
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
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
      threads.emplace_back([this, i] {
        while(running)
        {
          if(const uint16_t p = port; p && can_connect(p, i == 0))
            visits++;
          else
            std::this_thread::yield();
        }
      });
  }

  //! On a loaded machine the visitors may miss every short window: the first
  //! round waits until one of them has connected
  void wait_for_a_visit(int round)
  {
    if(round != 0)
      return;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while(visits == 0 && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  ~visitors()
  {
    running = false;
    for(auto& t : threads)
      t.join();
  }
};

uint16_t listen(ossia::net::websocket_server_beast& server)
{
  server.set_open_handler([](auto&&) {});
  server.set_close_handler([](auto&&) {});
  server.set_message_handler(
      [](auto&&...) { return ossia::net::server_reply{std::string{}}; });
  server.listen(0);
  return server.local_port();
}

#if defined(_WIN32) || defined(__APPLE__)
constexpr int rounds = 60;
#else
constexpr int rounds = 1500;
#endif

//! Runs a context on threads, and stops and joins them however the test
//! leaves, a failed REQUIRE or an exception from listen() included
struct context_threads
{
  std::shared_ptr<ossia::net::network_context> ctx
      = std::make_shared<ossia::net::network_context>();
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work
      = boost::asio::make_work_guard(ctx->context);
  std::vector<std::thread> threads;

  explicit context_threads(int n)
  {
    for(int i = 0; i < n; i++)
      threads.emplace_back([this] { ctx->context.run(); });
  }
  ~context_threads()
  {
    work.reset();
    ctx->context.stop();
    for(auto& t : threads)
      t.join();
  }
};

void shared_context(int n_threads)
{
  context_threads network{n_threads};
  auto& ctx = network.ctx;
  int still_bound = 0;
  {
    visitors v;
    for(int i = 0; i < rounds; i++)
    {
      ossia::net::websocket_server_beast server{ctx};
      const auto port = listen(server);
      REQUIRE(port != 0);

      v.port = port;
      std::this_thread::sleep_for(std::chrono::microseconds(200 + (i * 37) % 800));
      v.wait_for_a_visit(i);
      v.port = 0;
      server.stop();
      still_bound += still_listening(port);
    }
    CHECK(v.visits > 0);
  }
  CHECK(still_bound == 0);
}
}

TEST_CASE("a Beast WebSocket server stops while clients connect", "[websocket]")
{
  visitors v;
  for(int i = 0; i < rounds; i++)
  {
    auto ctx = std::make_shared<ossia::net::network_context>();
    ossia::net::websocket_server_beast server{ctx};
    const auto port = listen(server);
    REQUIRE(port != 0);
    std::thread network{[&] { server.run(); }};

    v.port = port;
    std::this_thread::sleep_for(std::chrono::microseconds(200 + (i * 37) % 800));
    v.wait_for_a_visit(i);
    v.port = 0;
    server.stop();
    network.join(); // run() returns once every connection has closed
  }
  CHECK(v.visits > 0);
}

TEST_CASE("a Beast WebSocket server on a shared context stops while clients connect", "[websocket]")
{
  shared_context(1);
}

TEST_CASE("a Beast WebSocket server stops while 3 threads run its context", "[websocket]")
{
  shared_context(3);
}

TEST_CASE("a Beast WebSocket server stopped by its own open handler", "[websocket]")
{
  context_threads network{1};
  auto& ctx = network.ctx;
  for(int i = 0; i < 300; i++)
  {
    ossia::net::websocket_server_beast server{ctx};
    std::atomic_bool stopped{};
    server.set_open_handler([&](auto&&) { server.stop(); stopped = true; });
    server.set_message_handler(
        [](auto&&...) { return ossia::net::server_reply{std::string{}}; });
    server.listen(0);
    can_connect(server.local_port(), true);
    for(int k = 0; k < 2000 && !stopped; k++)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(stopped);
    CHECK_FALSE(still_listening(server.local_port()));
  }
}

TEST_CASE("a stopped Beast WebSocket server no longer listens", "[websocket]")
{
  auto ctx = std::make_shared<ossia::net::network_context>();
  ossia::net::websocket_server_beast server{ctx};
  const auto port = listen(server);
  std::thread network{[&] { server.run(); }};
  CHECK(can_connect(port));
  CHECK(can_connect(port));
  server.stop();
  CHECK_FALSE(still_listening(port));
  network.join();
}
