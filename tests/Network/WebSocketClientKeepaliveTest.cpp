// The beast WebSocket client sees a server gone without closing by its
// silence: it pings it at its ping interval, keeps a server that answers or
// sends anything, even a part of a frame, and closes the connection once
// nothing has come for the whole idle timeout.
#include <ossia/detail/config.hpp>

#include <ossia/network/sockets/websocket_client_beast.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include "include_catch.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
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

  client(
      const std::string& url, std::chrono::milliseconds idle,
      std::chrono::milliseconds ping = ossia::net::websocket_client_beast::default_ping_interval)
  {
    ws.set_idle_timeout(idle);
    ws.set_ping_interval(ping);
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
  client c{s.url(), 500ms, 200ms};
  REQUIRE(wait_for([&] { return c.ws.connected(); }, 2000ms));

  // Four idle timeouts without a message: the pongs keep the connection
  std::this_thread::sleep_for(2000ms);
  INFO("pings received by the server: " << s.pings.load());
  CHECK(c.ws.connected());
  CHECK(!c.closed);
  CHECK(s.pings >= 6);
}

TEST_CASE("ws_client_pings_at_its_interval", "[websocket]")
{
  // The pings follow their own interval, well under half the idle timeout
  silent_server s{true};
  client c{s.url(), 4000ms, 100ms};
  REQUIRE(wait_for([&] { return c.ws.connected(); }, 2000ms));
  std::this_thread::sleep_for(1000ms);
  INFO("pings received by the server: " << s.pings.load());
  CHECK(s.pings >= 6);
  CHECK(s.pings <= 12);
  CHECK(c.ws.connected());
}

TEST_CASE("ws_client_ping_interval_that_does_not_fit_the_idle_timeout", "[websocket]")
{
  // 0, or not below the idle timeout, would leave a server at rest without
  // ping until it is dropped: half the idle timeout is used
  for(auto ping : {0ms, 500ms, 5000ms})
  {
    silent_server s{true};
    client c{s.url(), 500ms, ping};
    REQUIRE(wait_for([&] { return c.ws.connected(); }, 2000ms));
    std::this_thread::sleep_for(1500ms);
    INFO("ping interval " << ping.count() << " ms, pings " << s.pings.load());
    CHECK(c.ws.connected());
    CHECK(!c.closed);
    CHECK(s.pings >= 2);
  }
}

TEST_CASE("ws_client_leaves_a_frozen_server", "[websocket]")
{
  silent_server s{false};
  client c{s.url(), 500ms};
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

TEST_CASE("ws_client_without_idle_timeout_keeps_a_frozen_server", "[websocket]")
{
  silent_server s{false};
  client c{s.url(), 0ms};
  REQUIRE(wait_for([&] { return c.ws.connected(); }, 2000ms));
  std::this_thread::sleep_for(1500ms);
  CHECK(c.ws.connected());
  CHECK(!c.closed);
}

TEST_CASE("ws_client_destroyed_with_a_ping_in_flight", "[websocket]")
{
  // The context keeps running after the client is gone, as a device's shared
  // network context does: what the keepalive left pending reaches nothing
  silent_server s{false};
  boost::asio::io_context ctx;
  auto ws = std::make_unique<ossia::net::websocket_client_beast>(ctx);
  ws->set_idle_timeout(100ms);
  ws->connect(s.url());
  std::thread t{[&] { ctx.run_for(1500ms); }};
  REQUIRE(wait_for([&] { return ws->connected(); }, 1000ms));
  std::this_thread::sleep_for(70ms);
  ws->stop();
  ws.reset();
  t.join();
  ctx.restart();
  ctx.run_for(300ms);
}

namespace
{
// Accepts connections one after the other. Each is given to `serve`, on the
// server's thread, as the bare socket once the handshake is done, so that it
// can write the bytes of a frame by hand.
struct scripted_server
{
  boost::asio::io_context ctx;
  tcp::acceptor acceptor{ctx, {boost::asio::ip::make_address("127.0.0.1"), 0}};
  std::atomic_bool done{false};
  std::thread thread;

  template <typename F>
  explicit scripted_server(int connections, F serve)
  {
    thread = std::thread{[this, connections, serve] {
      for(int i = 0; i < connections && !done; i++)
      {
        boost::beast::error_code ec;
        tcp::socket socket{ctx};
        acceptor.accept(socket, ec);
        if(ec)
          return;
        websocket::stream<tcp::socket> ws{std::move(socket)};
        ws.accept(ec);
        if(ec)
          return;
        serve(i, ws.next_layer(), done);
      }
    }};
  }
  ~scripted_server()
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

void write_bytes(tcp::socket& s, std::string_view bytes)
{
  boost::beast::error_code ec;
  boost::asio::write(s, boost::asio::buffer(bytes.data(), bytes.size()), ec);
}
}

TEST_CASE("ws_client_keeps_a_server_sending_a_long_frame_slowly", "[websocket]")
{
  // The server reads nothing, so answers no ping, but a long frame arrives a
  // few bytes at a time: each part counts as something received
  scripted_server s{1, [](int, tcp::socket& sock, std::atomic_bool& done) {
    write_bytes(sock, std::string_view{"\x82\x7e\x03\xe8", 4});
    for(int i = 0; i < 30 && !done; i++)
    {
      write_bytes(sock, "abcd");
      std::this_thread::sleep_for(100ms);
    }
    while(!done)
      std::this_thread::sleep_for(10ms);
  }};
  client c{s.url(), 500ms, 200ms};
  REQUIRE(wait_for([&] { return c.ws.connected(); }, 2000ms));
  std::this_thread::sleep_for(2000ms);
  CHECK(c.ws.connected());
  CHECK(!c.closed);
}

TEST_CASE("ws_client_reconnected_after_a_part_of_a_message", "[websocket]")
{
  // The first connection drops in the middle of a message: what had come of
  // it is not put in front of the message of the next connection
  scripted_server s{2, [](int i, tcp::socket& sock, std::atomic_bool& done) {
    if(i == 0)
    {
      write_bytes(sock, std::string_view{"\x81\x0astale", 7});
      std::this_thread::sleep_for(100ms);
      boost::beast::error_code ec;
      sock.shutdown(tcp::socket::shutdown_both, ec);
      sock.close(ec);
      return;
    }
    write_bytes(sock, std::string_view{"\x81\x05hello", 7});
    while(!done)
      std::this_thread::sleep_for(10ms);
  }};

  std::mutex m;
  std::vector<std::string> messages;
  boost::asio::io_context ctx;
  ossia::net::websocket_client_beast ws{
      ctx, [&](const ossia::net::ws_connection_handle&, ossia::net::ws_opcode,
               const std::string& msg) {
    std::lock_guard lck{m};
    messages.push_back(msg);
  }};
  struct close_counter
  {
    std::atomic_int n{0};
    void on_close() { n++; }
  } closes;
  ws.set_idle_timeout(500ms);
  ws.on_close.connect<&close_counter::on_close>(closes);
  ws.connect(s.url());
  auto guard = boost::asio::make_work_guard(ctx);
  std::thread t{[&] { ctx.run(); }};
  REQUIRE(wait_for([&] { return closes.n.load() == 1; }, 3000ms));
  ws.connect(s.url());
  CHECK(wait_for([&] {
    std::lock_guard lck{m};
    return !messages.empty();
  }, 3000ms));
  {
    std::lock_guard lck{m};
    REQUIRE(messages.size() == 1);
    CHECK(messages[0] == "hello");
  }
  ws.stop();
  guard.reset();
  ctx.stop();
  t.join();
}

TEST_CASE("ws_client_stopped_on_another_thread_arms_no_more_keepalive", "[websocket]")
{
  // Once stop() has run, from a thread that is not the context's, nothing of
  // the keepalive is left to keep the context running
  silent_server s{true};
  boost::asio::io_context ctx;
  ossia::net::websocket_client_beast ws{ctx};
  ws.set_idle_timeout(400ms);
  ws.set_ping_interval(20ms);
  ws.connect(s.url());
  auto ran_out = std::async(std::launch::async, [&] { ctx.run(); });
  REQUIRE(wait_for([&] { return ws.connected(); }, 2000ms));
  std::this_thread::sleep_for(100ms);
  ws.stop();
  CHECK(ran_out.wait_for(2000ms) == std::future_status::ready);
  ctx.stop();
  ran_out.wait();
}
