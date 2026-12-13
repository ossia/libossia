// The beast WebSocket client sees a server gone without closing by its
// silence: it pings it every ping interval, keeps a server that answers,
// and closes the connection once nothing has come for the idle timeout.
#include <ossia/detail/config.hpp>

#include <ossia/network/sockets/websocket_client_beast.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include "include_catch.hpp"

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

using namespace std::chrono_literals;
namespace websocket = boost::beast::websocket;
using tcp = boost::asio::ip::tcp;

namespace
{
template <typename F>
bool wait_for(F f, std::chrono::milliseconds timeout)
{
  const auto end = std::chrono::steady_clock::now() + timeout;
  while(std::chrono::steady_clock::now() < end)
  {
    if(f())
      return true;
    std::this_thread::sleep_for(5ms);
  }
  return f();
}

// A server that takes one connection and sends nothing. Alive, it reads, and
// so answers the pings; frozen, it reads nothing after the handshake, as a
// machine gone would.
struct silent_server
{
  boost::asio::io_context ctx;
  tcp::acceptor acceptor{ctx, {boost::asio::ip::make_address("127.0.0.1"), 0}};
  std::atomic_int pings{0};
  std::atomic_bool done{false};
  std::thread thread;

  explicit silent_server(bool alive)
  {
    thread = std::thread{[this, alive] {
      boost::beast::error_code ec;
      tcp::socket socket{ctx};
      acceptor.accept(socket, ec);
      if(ec)
        return;
      websocket::stream<tcp::socket> ws{std::move(socket)};
      ws.control_callback([this](websocket::frame_type kind, boost::beast::string_view) {
        if(kind == websocket::frame_type::ping)
          pings++;
      });
      ws.accept(ec);
      if(ec)
        return;
      if(alive)
      {
        boost::beast::flat_buffer buffer;
        // Returns when the client closes the connection
        ws.read(buffer, ec);
      }
      else
      {
        while(!done)
          std::this_thread::sleep_for(10ms);
      }
    }};
  }
  ~silent_server()
  {
    done = true;
    boost::beast::error_code ec;
    acceptor.close(ec);
    thread.join();
  }
  std::string url() const
  {
    return "ws://127.0.0.1:" + std::to_string(acceptor.local_endpoint().port());
  }
};

struct client
{
  boost::asio::io_context ctx;
  ossia::net::websocket_client_beast ws{ctx};
  std::atomic_bool closed{false};
  std::thread thread;

  client(const std::string& url, std::chrono::milliseconds ping, std::chrono::milliseconds idle)
  {
    ws.set_ping_interval(ping);
    ws.set_idle_timeout(idle);
    ws.on_close.connect<&client::on_closed>(*this);
    ws.connect(url);
    thread = std::thread{[this] { ctx.run(); }};
  }
  ~client()
  {
    ws.stop();
    ctx.stop();
    thread.join();
  }
  void on_closed() { closed = true; }
};
}

TEST_CASE("ws_client_keepalive_defaults", "[websocket]")
{
  using c = ossia::net::websocket_client_beast;
  CHECK(c::default_ping_interval == 5000ms);
  CHECK(c::default_idle_timeout == 15000ms);
}

TEST_CASE("ws_client_keeps_a_silent_server_that_answers_pings", "[websocket]")
{
  silent_server s{true};
  client c{s.url(), 100ms, 500ms};
  REQUIRE(wait_for([&] { return c.ws.connected(); }, 2000ms));

  // Four idle timeouts without a message: the pongs keep the connection
  std::this_thread::sleep_for(2000ms);
  INFO("pings received by the server: " << s.pings.load());
  CHECK(c.ws.connected());
  CHECK(!c.closed);
  CHECK(s.pings >= 10);
}

TEST_CASE("ws_client_leaves_a_frozen_server", "[websocket]")
{
  silent_server s{false};
  client c{s.url(), 100ms, 500ms};
  REQUIRE(wait_for([&] { return c.ws.connected(); }, 2000ms));
  const auto opened = std::chrono::steady_clock::now();

  // Nothing comes back, not even a pong: the client leaves after the idle
  // timeout, not before
  REQUIRE(wait_for([&] { return c.closed.load(); }, 3000ms));
  const auto after = std::chrono::steady_clock::now() - opened;
  INFO("closed after " << std::chrono::duration_cast<std::chrono::milliseconds>(after).count() << " ms");
  CHECK(after >= 450ms);
  CHECK(after < 1500ms);
  CHECK(!c.ws.connected());
}
