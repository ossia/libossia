#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/exceptions.hpp>
#include <ossia/network/sockets/websocket_server_beast.hpp>
#include <ossia/network/sockets/websocket_simple_beast.hpp>

#include <boost/asio/read.hpp>
#include <boost/asio/read_until.hpp>

#include "BeastServerTestUtils.hpp"
#include "include_catch.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace beast_test;
using namespace ossia::net;
namespace websocket = boost::beast::websocket;

namespace
{
//! What the handlers of a server saw; shared so that a handler running after
//! the server is gone writes here and not into freed memory
struct server_log
{
  std::atomic_int opened{};
  std::atomic_int closed{};
  std::atomic_int messages{};
  std::atomic_int after_stop{};
  std::atomic_bool stopped{};
  std::mutex mutex;
  std::vector<std::string> open_endpoints, close_endpoints, local_ips;
  std::vector<std::size_t> sizes;
};

std::unique_ptr<websocket_server_beast> make_server(
    const network_context_ptr& ctx, const std::shared_ptr<server_log>& log,
    std::function<server_reply(const std::string&)> reply = {})
{
  auto server = std::make_unique<websocket_server_beast>(ctx);
  auto* srv = server.get();
  server->set_open_handler([log, srv](ws_connection_handle h) {
    if(log->stopped)
    {
      log->after_stop++;
      return;
    }
    std::lock_guard l{log->mutex};
    log->open_endpoints.push_back(srv->get_remote_endpoint(h));
    log->opened++;
  });
  server->set_close_handler([log, srv](ws_connection_handle h) {
    if(log->stopped)
    {
      log->after_stop++;
      return;
    }
    std::lock_guard l{log->mutex};
    log->close_endpoints.push_back(srv->get_remote_endpoint(h));
    log->closed++;
  });
  server->set_message_handler(
      [log, srv, reply](const ws_connection_handle& h, ws_opcode, const std::string& s)
          -> server_reply {
    if(log->stopped)
    {
      log->after_stop++;
      return {};
    }
    {
      std::lock_guard l{log->mutex};
      log->local_ips.push_back(srv->get_local_ip(h));
      log->sizes.push_back(s.size());
    }
    log->messages++;
    if(reply)
      return reply(s);
    return {};
  });
  return server;
}
}

TEST_CASE("ws_server_stop_with_ws_client", "[ws_server][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log);
  const auto port = free_port();
  server->listen(port);

  ws_peer peer;
  REQUIRE(peer.connect(port));
  REQUIRE(wait_until([&] { return log->opened == 1; }));

  server.reset();
  log->stopped = true;

  // Stopping closes every connection, the shared context keeps running
  CHECK(peer.read_until_closed(5s));
  CHECK(runner.responsive());
  CHECK(log->after_stop == 0);
  CHECK(runner.escaped == 0);
}

TEST_CASE("ws_server_stop_with_pending_http", "[ws_server][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log, [](const std::string&) {
    return server_reply{std::string{"ok"}};
  });
  const auto port = free_port();
  server->listen(port);

  // A browser's speculative connection: accepted, nothing sent yet
  boost::asio::io_context io;
  tcp::socket idle{io};
  idle.connect({boost::asio::ip::make_address("127.0.0.1"), port});
  // Connections are accepted in order: once a later one is served, the idle
  // one has been accepted
  REQUIRE(http_exchange(port, get_request("/")).status() == 200);
  const int served = log->messages;

  server.reset();
  log->stopped = true;

  // The server closed it
  boost::system::error_code ec;
  std::array<char, 16> buf;
  bool closed = false;
  idle.async_read_some(
      boost::asio::buffer(buf), [&](boost::system::error_code e, std::size_t) {
    closed = true;
    ec = e;
  });
  io.run_for(3s);
  CHECK(closed);

  boost::asio::write(idle, boost::asio::buffer(get_request("/")), ec);
  CHECK(runner.responsive());
  CHECK(log->messages == served);
  CHECK(log->after_stop == 0);
}

TEST_CASE("ws_server_port_in_use_is_reported", "[ws_server][listen]")
{
  auto ctx = std::make_shared<network_context>();
  boost::asio::io_context io;
  tcp::acceptor busy{io, {tcp::v4(), 0}};
  const auto port = busy.local_endpoint().port();

  websocket_server_beast server{ctx};
  CHECK_THROWS(server.listen(port));

  // Two servers of ours on one port
  websocket_server_beast first{ctx};
  const auto p2 = free_port();
  first.listen(p2);
  websocket_server_beast second{ctx};
  CHECK_THROWS(second.listen(p2));
}

TEST_CASE("ws_server_http_slow_reader", "[ws_server][http]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log, [](const std::string&) {
    server_reply r;
    r.type = server_reply::data_type::json;
    r.data.assign(64 * 1024 * 1024, 'x');
    return r;
  });
  const auto port = free_port();
  server->listen(port);

  // Asks for a large reply and never reads it
  boost::asio::io_context io;
  tcp::socket s{io};
  s.connect({boost::asio::ip::make_address("127.0.0.1"), port});
  boost::asio::write(s, boost::asio::buffer(get_request("/")));
  REQUIRE(wait_until([&] { return log->messages == 1; }));

  CHECK(runner.responsive(1s));
  CHECK(http_exchange(port, get_request("/small"), 3s).status() == 200);

  s.close();
  server.reset();
}

namespace
{
//! Reads a large HTTP reply in parts; every read has a deadline
struct timed_reply_reader
{
  boost::asio::io_context& io;
  tcp::socket& s;
  std::string head;
  std::size_t body{};
  boost::system::error_code ec;

  //! The status line and the headers; what came after them counts as body
  bool read_head(ms timeout)
  {
    bool done = false;
    std::size_t n = 0;
    io.restart();
    boost::asio::async_read_until(
        s, boost::asio::dynamic_buffer(head), "\r\n\r\n",
        [&](boost::system::error_code e, std::size_t k) {
      ec = e;
      n = k;
      done = true;
    });
    if(!finish(done, timeout))
      return false;
    body = head.size() - n;
    head.resize(n);
    return true;
  }

  //! n more bytes of the body
  bool read_body(std::size_t n, ms timeout)
  {
    std::vector<char> part(n);
    bool done = false;
    io.restart();
    boost::asio::async_read(
        s, boost::asio::buffer(part), [&](boost::system::error_code e, std::size_t k) {
      ec = e;
      body += k;
      done = true;
    });
    return finish(done, timeout);
  }

  bool finish(const bool& done, ms timeout)
  {
    io.run_for(timeout);
    if(!done)
    {
      boost::system::error_code ignored;
      s.close(ignored);
      io.restart();
      io.run_for(1s);
      ec = boost::asio::error::timed_out;
    }
    return !ec;
  }

  int status() const
  {
    return head.starts_with("HTTP/1.1 ") ? std::atoi(head.c_str() + 9) : 0;
  }
};
}

TEST_CASE("ws_server_http_reply_is_bounded_by_silence", "[ws_server][http]")
{
  constexpr std::size_t size = 64 * 1024 * 1024;
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  websocket_server_beast server{ctx};
  websocket_server_limits lim;
  lim.http_response_timeout = 1000ms;
  server.set_limits(lim);
  server.set_message_handler([](const ws_connection_handle&, ws_opcode, const std::string&) {
    server_reply r;
    r.type = server_reply::data_type::json;
    r.data.assign(size, 'x');
    return r;
  });
  server.listen(0);

  boost::asio::io_context io;
  tcp::socket s{io};
  s.open(tcp::v4());
  s.set_option(tcp::socket::receive_buffer_size(64 * 1024));
  s.connect({boost::asio::ip::make_address("127.0.0.1"), server.local_port()});
  boost::asio::write(s, boost::asio::buffer(get_request("/")));

  timed_reply_reader r{io, s};
  REQUIRE(r.read_head(5s));
  CHECK(r.status() == 200);
  CHECK(r.head.find("Content-Length: " + std::to_string(size) + "\r\n") != std::string::npos);
  const std::size_t part = size / 40;
  auto next_part = [&] { return r.read_body(std::min(part, size - r.body), 5s); };

  SECTION("a client that keeps reading gets the whole reply")
  {
    // 4 s in all, four times the limit
    while(r.body < size && next_part())
      std::this_thread::sleep_for(100ms);
    CHECK(r.body == size);
  }
  SECTION("a client that stops reading does not")
  {
    REQUIRE(next_part());
    std::this_thread::sleep_for(3s);
    while(r.body < size && next_part())
      ;
    CHECK(r.body < size);
  }
}

TEST_CASE("ws_server_http_idle_connection_times_out", "[ws_server][http]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log);
  const auto port = free_port();
  server->listen(port);

  // Connects and never sends a request: dropped like websocketpp's 5 s open
  // handshake timeout did
  auto r = http_exchange(port, "", 8s);
  CHECK(r.closed);
  CHECK(r.data.empty());
}

TEST_CASE("ws_server_http_head_and_errors", "[ws_server][http]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log, [](const std::string& s) -> server_reply {
    if(s == "/nope")
      throw ossia::node_not_found_error{"/nope"};
    if(s == "/bad")
      throw ossia::bad_request_error{"bad"};
    if(s == "/err")
      throw std::runtime_error{"err"};
    if(s == "/int")
      throw 42;
    rapidjson::StringBuffer b;
    b.Put('{');
    b.Put('}');
    return server_reply{b};
  });
  const auto port = free_port();
  server->listen(port);

  auto get = http_exchange(port, get_request("/ok"));
  CHECK(get.status() == 200);
  CHECK(get.body() == "{}");
  CHECK(get.headers().find("Access-Control-Allow-Origin: *") != std::string::npos);
  CHECK(get.headers().find("application/json") != std::string::npos);

  auto head = http_exchange(port, get_request("/ok", "HEAD"));
  INFO(head.data);
  CHECK(head.status() == 200);
  CHECK(head.body().empty());
  CHECK(head.headers().find("Content-Length: 2") != std::string::npos);

  auto nope = http_exchange(port, get_request("/nope"));
  CHECK(nope.status() == 404);
  CHECK(nope.headers().find("Access-Control-Allow-Origin: *") != std::string::npos);
  CHECK(http_exchange(port, get_request("/bad")).status() == 400);
  CHECK(http_exchange(port, get_request("/err")).status() == 500);
  CHECK(http_exchange(port, get_request("/int")).status() == 500);

  CHECK(runner.escaped == 0);
  CHECK(http_exchange(port, get_request("/ok")).status() == 200);
}

TEST_CASE("ws_server_endpoints", "[ws_server][endpoints]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log);
  const auto port = free_port();
  server->listen(port);

  SECTION("HTTP request")
  {
    http_exchange(port, get_request("/"));
    std::lock_guard l{log->mutex};
    REQUIRE(log->local_ips.size() == 1);
    CHECK(log->local_ips[0] == "127.0.0.1");
  }

  SECTION("IPv4 WebSocket client")
  {
    std::string client;
    {
      ws_peer peer;
      REQUIRE(peer.connect(port));
      client = "127.0.0.1:" + std::to_string(peer.local_port());
      REQUIRE(peer.write("hello"));
      REQUIRE(wait_until([&] { return log->messages == 1; }));
      peer.ws.close(websocket::close_code::normal);
    }
    REQUIRE(wait_until([&] { return log->closed >= 1; }));
    std::lock_guard l{log->mutex};
    CHECK(log->local_ips[0] == "127.0.0.1");
    REQUIRE(log->open_endpoints.size() == 1);
    CHECK(log->open_endpoints[0] == client);
    REQUIRE(log->close_endpoints.size() == 1);
    CHECK(log->close_endpoints[0] == client);
  }

  SECTION("IPv6 WebSocket client")
  {
    ws_peer peer;
    if(!peer.connect(port, "::1"))
    {
      SKIP("no IPv6 loopback");
    }
    REQUIRE(peer.write("hello"));
    REQUIRE(wait_until([&] { return log->messages == 1; }));
    std::lock_guard l{log->mutex};
    CHECK(log->local_ips[0] == "::1");
    CHECK(log->open_endpoints[0] == "[::1]:" + std::to_string(peer.local_port()));
  }
}

TEST_CASE("ws_server_close_handler_runs_once", "[ws_server][endpoints]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  std::optional<ws_connection_handle> hdl;
  std::atomic_int closed{};
  auto server = make_server(ctx, log);
  const auto port = free_port();
  server->listen(port);

  server->set_open_handler([&](ws_connection_handle h) {
    hdl = h;
    log->opened++;
  });

  {
    ws_peer peer;
    REQUIRE(peer.connect(port));
    REQUIRE(wait_until([&] { return log->opened == 1; }));
    // A write in flight and a read pending when the peer resets the connection
    std::string big(1024 * 1024, 'x');
    for(int i = 0; i < 16; i++)
      server->send_binary_message(*hdl, big);
    peer.ws.next_layer().set_option(boost::asio::socket_base::linger{true, 0});
    peer.ws.next_layer().close();
  }
  REQUIRE(wait_until([&] { return log->closed >= 1; }));
  CHECK(runner.responsive());
  CHECK(log->closed == 1);
}

TEST_CASE("ws_server_stop_sends_close_frame", "[ws_server][close]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log);
  const auto port = free_port();
  server->listen(port);

  ws_peer peer;
  REQUIRE(peer.connect(port));
  REQUIRE(wait_until([&] { return log->opened == 1; }));
  server->stop();
  log->stopped = true;

  CHECK(!peer.read(5s));
  CHECK(peer.error == websocket::error::closed);
  CHECK(peer.ws.reason().code == websocket::close_code::going_away);
}

TEST_CASE("ws_server_large_message", "[ws_server][limits]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log);
  const auto port = free_port();
  server->listen(port);

  // websocketpp accepted messages up to 32 000 000 bytes
  ws_peer peer;
  REQUIRE(peer.connect(port));
  REQUIRE(peer.write(std::string(20 * 1024 * 1024, 'x'), false));
  REQUIRE(wait_until([&] { return log->messages == 1; }));
  std::lock_guard l{log->mutex};
  CHECK(log->sizes[0] == 20 * 1024 * 1024);
}

TEST_CASE("ws_server_outbound_queue_is_bounded", "[ws_server][limits]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  std::optional<ws_connection_handle> hdl;
  std::atomic_int closed{};
  auto server = make_server(ctx, log);
  const auto port = free_port();
  server->listen(port);

  server->set_open_handler([&](ws_connection_handle h) {
    hdl = h;
    log->opened++;
  });
  server->set_close_handler([&](ws_connection_handle) { closed++; });

  // A client that never reads
  ws_peer peer;
  REQUIRE(peer.connect(port));
  REQUIRE(wait_until([&] { return log->opened == 1; }));

  const std::string chunk(64 * 1024, 'x');
  for(int i = 0; i < 2048 && closed == 0; i++)
    server->send_binary_message(*hdl, chunk);

  // It is dropped instead of queueing 128 MB
  CHECK(wait_until([&] { return closed == 1; }, 10s));
}

TEST_CASE("ws_server_small_messages_to_a_client_that_does_not_read", "[ws_server][limits]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  std::optional<ws_connection_handle> hdl;
  std::atomic_int closed{};
  auto server = make_server(ctx, log);
  server->set_open_handler([&](ws_connection_handle h) {
    hdl = h;
    log->opened++;
  });
  server->set_close_handler([&](ws_connection_handle) { closed++; });
  websocket_server_limits lim;
  lim.write_queue_max = 4 * 1024 * 1024;
  lim.close_timeout = 100ms;
  server->set_limits(lim);
  server->listen(0);

  ws_peer peer;
  REQUIRE(peer.connect(server->local_port()));
  REQUIRE(wait_until([&] { return log->opened == 1; }));

  const std::string small(20, 'x');
  int sent = 0;
  for(; sent < 1'000'000 && closed == 0; sent++)
  {
    server->send_binary_message(*hdl, small);
    if(sent % 1000 == 999)
      std::this_thread::sleep_for(5ms);
  }

  CHECK(wait_until([&] { return closed == 1; }, 10s));
  CAPTURE(sent);
  CHECK(sent < 250000);
}

TEST_CASE("ws_server_burst_of_small_messages_is_sent", "[ws_server][limits]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  std::optional<ws_connection_handle> hdl;
  auto server = make_server(ctx, log);
  server->set_open_handler([&](ws_connection_handle h) {
    hdl = h;
    log->opened++;
  });
  server->set_close_handler([&](ws_connection_handle) { log->closed++; });
  server->listen(0);

  ws_peer peer;
  REQUIRE(peer.connect(server->local_port()));
  REQUIRE(wait_until([&] { return log->opened == 1; }));

  constexpr int count = 100000;
  std::atomic_bool release{false};
  boost::asio::post(ctx->context, [&] {
    while(!release)
      std::this_thread::yield();
  });
  for(int i = 0; i < count; i++)
    server->send_message(*hdl, "message number " + std::to_string(i));
  release = true;

  for(int i = 0; i < count; i++)
  {
    auto r = peer.read();
    REQUIRE(r);
    REQUIRE(*r == "message number " + std::to_string(i));
  }
  CHECK(log->closed == 0);
}

TEST_CASE("ws_server_stopped_by_a_handler_while_another_client_waits", "[ws_server][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  std::atomic_bool first_message{true}, in{false}, done{false};
  context_runner first{ctx}, second{ctx};
  websocket_server_beast server{ctx};
  server.set_message_handler(
      [&](const ws_connection_handle&, ws_opcode, const std::string&) {
    if(first_message.exchange(false))
    {
      in = true;
      std::this_thread::sleep_for(300ms);
      server.stop();
      done = true;
    }
    return server_reply{};
  });
  server.listen(0);

  ws_peer p, q;
  REQUIRE(p.connect(server.local_port()));
  REQUIRE(q.connect(server.local_port()));
  REQUIRE(p.write("x"));
  REQUIRE(wait_until([&] { return in.load(); }, 5s));
  REQUIRE(q.write("y"));
  CHECK(wait_until([&] { return done.load(); }, 5s));
}

TEST_CASE("ws_server_stop_races_clients", "[ws_server][lifetime]")
{
  for(int round = 0; round < 10; round++)
  {
    auto ctx = std::make_shared<network_context>();
    auto log = std::make_shared<server_log>();
    auto server = make_server(ctx, log, [](const std::string& s) {
      return server_reply{std::string{s}};
    });
    const auto port = free_port();
    server->listen(port);

    std::atomic_bool done{};
    std::vector<std::thread> threads;
    for(int i = 0; i < 2; i++)
      threads.emplace_back([&] {
        try
        {
          ctx->context.run();
        }
        catch(...)
        {
        }
      });
    for(int i = 0; i < 4; i++)
      threads.emplace_back([&, port] {
        while(!done)
        {
          ws_peer peer;
          if(!peer.connect(port, "127.0.0.1", 1s))
            continue;
          peer.write("x", true, 1s);
          peer.read(100ms);
        }
      });

    REQUIRE(wait_until([&] { return log->messages > 4; }));
    server.reset();
    log->stopped = true;
    std::this_thread::sleep_for(50ms);
    done = true;
    for(std::size_t i = 2; i < threads.size(); i++)
      threads[i].join();
    ctx->context.stop();
    threads[0].join();
    threads[1].join();
    CHECK(log->after_stop == 0);
  }
}

namespace
{
std::string masked_text_frame(std::string_view payload)
{
  std::string f;
  f.push_back(char(0x81));
  f.push_back(char(0x80 | payload.size()));
  const char mask[4] = {1, 2, 3, 4};
  f.append(mask, 4);
  for(std::size_t i = 0; i < payload.size(); i++)
    f.push_back(payload[i] ^ mask[i % 4]);
  return f;
}

const std::string upgrade_request
    = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
      "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";

//! Reads from a raw socket until `needle` was received or the deadline
bool read_until_contains(
    boost::asio::io_context& io, tcp::socket& s, std::string& data,
    const std::string& needle, ms timeout = 5s)
{
  std::array<char, 4096> buf;
  bool failed = false;
  std::function<void()> next = [&] {
    s.async_read_some(
        boost::asio::buffer(buf), [&](boost::system::error_code ec, std::size_t n) {
      data.append(buf.data(), n);
      if(ec)
        failed = true;
      else if(data.find(needle) == std::string::npos)
        next();
    });
  };
  next();
  io.restart();
  const auto end = std::chrono::steady_clock::now() + timeout;
  while(!failed && data.find(needle) == std::string::npos
        && io.run_one_until(end) > 0)
    ;
  if(data.find(needle) != std::string::npos)
    return true;
  boost::system::error_code ec;
  s.cancel(ec);
  io.restart();
  io.run_for(100ms);
  return false;
}
}

TEST_CASE("ws_server_frames_sent_with_the_upgrade", "[ws_server][wire]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log, [](const std::string& s) {
    return server_reply{"echo:" + s};
  });
  server->listen(0);

  boost::asio::io_context io;
  tcp::socket s{io};
  s.connect({boost::asio::ip::make_address("127.0.0.1"), server->local_port()});

  // Two whole frames and the start of a third in the segment of the request
  const auto third = masked_text_frame("third");
  boost::asio::write(
      s, boost::asio::buffer(
             upgrade_request + masked_text_frame("hello") + masked_text_frame("world")
             + third.substr(0, 4)));

  std::string received;
  REQUIRE(read_until_contains(io, s, received, "echo:world"));
  CHECK(received.find("101") != std::string::npos);
  CHECK(received.find("echo:hello") < received.find("echo:world"));

  boost::asio::write(s, boost::asio::buffer(third.substr(4)));
  CHECK(read_until_contains(io, s, received, "echo:third"));
  CHECK(log->messages == 3);
}

namespace
{
std::string client_frame(
    uint8_t first, std::string_view payload, bool masked = true, int length_bytes = 0)
{
  std::string f;
  f.push_back(char(first));
  const uint64_t n = payload.size();
  const char m = masked ? char(0x80) : 0;
  if(length_bytes == 0)
    length_bytes = n < 126 ? 1 : n < 65536 ? 2 : 8;
  if(length_bytes == 1)
  {
    f.push_back(char(m | n));
  }
  else if(length_bytes == 2)
  {
    f.push_back(char(m | 126));
    f.push_back(char(n >> 8));
    f.push_back(char(n & 0xff));
  }
  else
  {
    f.push_back(char(m | 127));
    for(int i = 7; i >= 0; i--)
      f.push_back(char((n >> (8 * i)) & 0xff));
  }
  if(!masked)
    return f + std::string(payload);
  const char key[4] = {char(0x5a), char(0xa5), char(0x3c), char(0xc3)};
  f.append(key, 4);
  for(std::size_t i = 0; i < n; i++)
    f.push_back(char(payload[i] ^ key[i % 4]));
  return f;
}

std::string close_frame_with(uint16_t code)
{
  const char f[4] = {char(0x88), 2, char(code >> 8), char(code & 0xff)};
  return std::string(f, 4);
}
}

TEST_CASE("ws_server_reads_frames_across_its_read_buffer", "[ws_server][wire]")
{
  std::vector<std::pair<ws_opcode, std::string>> expected;
  std::string wire = upgrade_request;
  int k = 0;
  auto make_payload = [&](std::size_t n) {
    std::string p(n, '\0');
    for(std::size_t i = 0; i < n; i++)
      p[i] = char('a' + (i * 11 + k) % 26);
    return p;
  };
  auto add = [&](std::size_t n) {
    auto p = make_payload(n);
    const bool text = k++ % 2;
    wire += client_frame(text ? 0x81 : 0x82, p);
    expected.emplace_back(text ? ws_opcode::text : ws_opcode::binary, std::move(p));
  };

  std::size_t limit = 250000;
  std::string tail;
  uint16_t close_code = 0;
  std::string pong;
  SECTION("all valid") { }
  SECTION("fragments and a ping between whole frames")
  {
    tail = client_frame(0x02, "ab") + client_frame(0x89, "p") + client_frame(0x80, "cd");
    pong = std::string{char(0x8a), 1, 'p'};
  }
  SECTION("then an unmasked frame")
  {
    tail = client_frame(0x82, "unmasked", false);
    close_code = 1002;
  }
  SECTION("then a reserved bit")
  {
    tail = client_frame(0xC2, "rsv");
    close_code = 1002;
  }
  SECTION("then a 16-bit length that fits in 7 bits")
  {
    tail = client_frame(0x82, "short", true, 2);
    close_code = 1002;
  }
  SECTION("then a 64-bit length that fits in 16 bits")
  {
    tail = client_frame(0x82, make_payload(300), true, 8);
    close_code = 1002;
  }
  SECTION("then a frame over the size limit, larger than the read buffer")
  {
    tail = client_frame(0x82, make_payload(250001));
    close_code = 1009;
  }
  SECTION("then a frame over the size limit, within the read buffer")
  {
    limit = 1000;
    tail = client_frame(0x82, make_payload(1001));
    close_code = 1009;
  }

  for(std::size_t n : {0, 1, 125, 126, 127, 1000, 4096, 65535, 65536, 65537, 70000, 200000})
    if(n <= limit)
      add(n);
  for(int i = 0; i < 3000; i++)
    add(std::size_t(i * 37) % 300);
  wire += tail;
  if(!pong.empty())
  {
    expected.emplace_back(ws_opcode::binary, "abcd");
    for(int i = 0; i < 10; i++)
      add(10);
  }
  if(close_code)
    wire += client_frame(0x82, "late");

  std::mutex mutex;
  std::vector<std::pair<ws_opcode, std::string>> received;
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto server = std::make_unique<websocket_server_beast>(ctx);
  websocket_server_limits limits;
  limits.read_message_max = limit;
  server->set_limits(limits);
  server->set_message_handler(
      [&](const ws_connection_handle&, ws_opcode op, const std::string& s) {
    std::lock_guard l{mutex};
    received.emplace_back(op, s);
    return server_reply{};
  });
  server->listen(0);

  boost::asio::io_context io;
  tcp::socket s{io};
  s.connect({boost::asio::ip::make_address("127.0.0.1"), server->local_port()});
  bool written = false;
  boost::asio::async_write(
      s, boost::asio::buffer(wire),
      [&](boost::system::error_code, std::size_t) { written = true; });
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  while(!written && io.run_one_until(deadline) > 0)
    ;
  REQUIRE(written);

  std::string reply;
  if(close_code)
  {
    CHECK(read_until_contains(io, s, reply, close_frame_with(close_code), 20s));
    std::this_thread::sleep_for(200ms);
    boost::system::error_code ec;
    std::array<char, 4096> buf;
    while(!ec)
      s.read_some(boost::asio::buffer(buf), ec);
    UNSCOPED_INFO("after close frame: " << ec.message());
    CHECK(ec == boost::asio::error::eof);
    ec = {};
    boost::asio::write(s, boost::asio::buffer("x", 1), ec);
    UNSCOPED_INFO("write after close frame: " << ec.message());
    CHECK(!ec);
  }
  else if(!pong.empty())
    CHECK(read_until_contains(io, s, reply, pong, 20s));
  CHECK(wait_until([&] {
    std::lock_guard l{mutex};
    return received.size() >= expected.size();
  }, 20s));

  std::lock_guard l{mutex};
  REQUIRE(received.size() == expected.size());
  for(std::size_t i = 0; i < expected.size(); i++)
  {
    INFO("message " << i);
    REQUIRE(received[i] == expected[i]);
  }
}

TEST_CASE("ws_server_context_stopped_during_the_handshake_reply", "[ws_server][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  auto server = std::make_unique<websocket_server_beast>(ctx);
  server->listen(0);

  boost::asio::io_context io;
  tcp::socket s{io};
  s.connect({boost::asio::ip::make_address("127.0.0.1"), server->local_port()});
  boost::asio::write(s, boost::asio::buffer(upgrade_request));

  // One handler at a time: stop once the reply is on the wire, before the
  // completion of its write runs
  const auto end = std::chrono::steady_clock::now() + 5s;
  boost::system::error_code ec;
  while(s.available(ec) == 0 && !ec && std::chrono::steady_clock::now() < end)
    ctx->context.run_one_for(10ms);
  REQUIRE(s.available(ec) > 0);

  server.reset();
  ctx.reset();

  // Destroying the context destroys the pending operations; the connection
  // goes with them and closes its socket
  std::array<char, 4096> buf;
  bool closed = false;
  std::function<void()> next = [&] {
    s.async_read_some(
        boost::asio::buffer(buf), [&](boost::system::error_code e, std::size_t) {
      if(e)
        closed = true;
      else
        next();
    });
  };
  next();
  io.run_for(3s);
  CHECK(closed);
}

TEST_CASE("ws_server_reply_queue_is_bounded", "[ws_server][limits]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log, [](const std::string&) {
    return server_reply{std::string(1024 * 1024, 'x')};
  });
  websocket_server_limits lim;
  lim.write_queue_max = 1024 * 1024;
  lim.close_timeout = 100ms;
  server->set_limits(lim);
  server->listen(0);

  // Asks for 64 MiB of replies and never reads them
  ws_peer peer;
  REQUIRE(peer.connect(server->local_port()));
  for(int i = 0; i < 64 && log->closed == 0; ++i)
    if(!peer.write("x"))
      break;

  CHECK(wait_until([&] { return log->closed == 1; }, 5s));
  CAPTURE(log->messages.load());
  CHECK(log->messages < 64);
}

TEST_CASE("ws_server_reply_within_the_bound_is_sent", "[ws_server][limits]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  auto server = make_server(ctx, log, [](const std::string&) {
    return server_reply{std::string(2 * 1024 * 1024, 'x')};
  });
  websocket_server_limits lim;
  lim.write_queue_max = 1024 * 1024;
  server->set_limits(lim);
  server->listen(0);

  // A reply larger than the bound is sent when nothing else is queued
  ws_peer peer;
  REQUIRE(peer.connect(server->local_port()));
  for(int i = 0; i < 3; ++i)
  {
    REQUIRE(peer.write("x"));
    auto r = peer.read();
    REQUIRE(r);
    CHECK(r->size() == 2 * 1024 * 1024);
  }
  CHECK(log->closed == 0);
}

TEST_CASE("ws_server_handler_exceptions_stay_inside", "[ws_server][handlers]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  std::atomic_int opened{}, closed{}, messages{};
  websocket_server_beast server{ctx};
  server.set_open_handler([&](ws_connection_handle) {
    opened++;
    throw std::runtime_error("open handler");
  });
  server.set_close_handler([&](ws_connection_handle) {
    closed++;
    throw std::runtime_error("close handler");
  });
  server.set_message_handler(
      [&](const ws_connection_handle&, ws_opcode, const std::string&) {
    messages++;
    return server_reply{};
  });
  server.listen(0);

  ws_peer peer;
  REQUIRE(peer.connect(server.local_port()));
  REQUIRE(wait_until([&] { return opened == 1; }));
  CHECK(peer.write("hello"));
  CHECK(wait_until([&] { return messages == 1; }));

  boost::system::error_code ec;
  boost::beast::get_lowest_layer(peer.ws).close(ec);
  CHECK(wait_until([&] { return closed == 1; }));
  CHECK(runner.responsive());
  CHECK(runner.escaped == 0);
  server.stop();
}

TEST_CASE("ws_simple_server_serves_websocket_only", "[ws_server][simple]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  std::atomic_int frames{};
  websocket_simple_server_beast srv{{.port = 0}, ctx};
  srv.listen([&](const unsigned char*, std::size_t) { ++frames; });

  auto r = http_exchange(srv.m_server.local_port(), get_request("/hello"));
  CHECK(r.status() == 426);
  CHECK(frames == 0);

  ws_peer peer;
  REQUIRE(peer.connect(srv.m_server.local_port()));
  REQUIRE(peer.write("/hello", false));
  CHECK(wait_until([&] { return frames == 1; }));
  srv.close();
}

namespace
{
std::string burst_message(int thread, int seq)
{
  static constexpr std::size_t sizes[] = {1, 20, 125, 126, 127, 300, 4000};
  static constexpr std::size_t large[] = {65535, 65536, 70000};
  auto m = std::to_string(thread) + ":" + std::to_string(seq) + ":";
  const auto size = seq % 250 == 7 ? large[(seq / 250) % std::size(large)]
                                   : sizes[seq % std::size(sizes)];
  m.resize(std::max(m.size(), size), 'x');
  return m;
}

bool burst_is_text(int seq)
{
  return seq % 3 != 0;
}
}

TEST_CASE("ws_server_bursts_from_threads_keep_order", "[ws_server][order]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  std::optional<ws_connection_handle> hdl;
  websocket_server_beast* srv{};
  auto server = make_server(ctx, log, [&](const std::string& s) {
    srv->send_message(*hdl, "before:" + s);
    return server_reply{"reply:" + s};
  });
  srv = server.get();
  server->set_open_handler([&](ws_connection_handle h) {
    hdl = h;
    log->opened++;
  });
  server->listen(0);

  ws_peer peer;
  REQUIRE(peer.connect(server->local_port()));
  REQUIRE(wait_until([&] { return log->opened == 1; }));

  constexpr int threads = 4;
  constexpr int per_thread = 2000;
  constexpr int requests = 50;
  std::vector<std::thread> senders;
  for(int t = 0; t < threads; t++)
    senders.emplace_back([&, t] {
      for(int i = 0; i < per_thread; i++)
      {
        const auto m = burst_message(t, i);
        if(burst_is_text(i))
          server->send_message(*hdl, m);
        else
          server->send_binary_message(*hdl, m);
      }
    });
  for(int r = 0; r < requests; r++)
    REQUIRE(peer.write("q" + std::to_string(r)));

  std::vector<int> next(threads, 0);
  int before = 0, replies = 0;
  bool ordered = true;
  int received = 0;
  const int expected = threads * per_thread + 2 * requests;
  while(received < expected)
  {
    auto m = peer.read(10s);
    if(!m)
      break;
    received++;
    if(m->starts_with("before:"))
    {
      ordered &= m->substr(7) == "q" + std::to_string(before);
      ordered &= before == replies;
      before++;
    }
    else if(m->starts_with("reply:"))
    {
      ordered &= m->substr(6) == "q" + std::to_string(replies);
      replies++;
      ordered &= before == replies;
    }
    else
    {
      const int t = std::stoi(*m);
      REQUIRE(t >= 0);
      REQUIRE(t < threads);
      const auto want = burst_message(t, next[t]);
      ordered &= *m == want;
      ordered &= peer.ws.got_text() == burst_is_text(next[t]);
      next[t]++;
    }
    if(!ordered)
    {
      FAIL_CHECK("out of order or altered: " << m->substr(0, 32));
      break;
    }
  }
  for(auto& s : senders)
    s.join();

  CHECK(received == expected);
  for(int t = 0; t < threads; t++)
    CHECK(next[t] == per_thread);
  CHECK(replies == requests);
  CHECK(log->closed == 0);
}

TEST_CASE("ws_server_bound_is_released_as_bursts_are_written", "[ws_server][limits]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  std::optional<ws_connection_handle> hdl;
  auto server = make_server(ctx, log);
  websocket_server_limits lim;
  lim.write_queue_max = 256 * 1024;
  server->set_limits(lim);
  server->set_open_handler([&](ws_connection_handle h) {
    hdl = h;
    log->opened++;
  });
  server->listen(0);

  ws_peer peer;
  REQUIRE(peer.connect(server->local_port()));
  REQUIRE(wait_until([&] { return log->opened == 1; }));

  // Each round queues 4 x 16 KiB, a quarter of the bound, and is read fully
  // before the next: a byte not released would disconnect within 4 rounds
  constexpr int threads = 4;
  constexpr int per_round = 16;
  const std::string chunk(1024, 'x');
  int received = 0;
  for(int round = 0; round < 200; round++)
  {
    std::vector<std::thread> senders;
    for(int t = 0; t < threads; t++)
      senders.emplace_back([&] {
        for(int i = 0; i < per_round; i++)
          server->send_binary_message(*hdl, chunk);
      });
    for(int i = 0; i < threads * per_round; i++)
    {
      auto m = peer.read(5s);
      if(!m)
        break;
      received++;
    }
    for(auto& s : senders)
      s.join();
    if(received != (round + 1) * threads * per_round)
      break;
  }
  CHECK(received == 200 * threads * per_round);
  CHECK(log->closed == 0);
}

TEST_CASE("ws_server_threads_flooding_a_stalled_client_drop_it", "[ws_server][limits]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto log = std::make_shared<server_log>();
  std::optional<ws_connection_handle> hdl;
  auto server = make_server(ctx, log);
  websocket_server_limits lim;
  lim.write_queue_max = 1024 * 1024;
  lim.close_timeout = 100ms;
  server->set_limits(lim);
  server->set_open_handler([&](ws_connection_handle h) {
    hdl = h;
    log->opened++;
  });
  server->listen(0);

  ws_peer peer;
  REQUIRE(peer.connect(server->local_port()));
  REQUIRE(wait_until([&] { return log->opened == 1; }));

  const std::string chunk(16 * 1024, 'x');
  std::vector<std::thread> senders;
  for(int t = 0; t < 4; t++)
    senders.emplace_back([&] {
      for(int i = 0; i < 4096 && log->closed == 0; i++)
        server->send_binary_message(*hdl, chunk);
    });
  for(auto& s : senders)
    s.join();

  CHECK(wait_until([&] { return log->closed == 1; }, 10s));
}

TEST_CASE("ws_server_busy_client_is_not_idle", "[ws_server][limits]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  std::atomic_int handled{}, closed{};
  websocket_server_beast server{ctx};
  websocket_server_limits lim;
  lim.ws_idle_timeout = 1000ms;
  server.set_limits(lim);
  server.set_message_handler([&](const ws_connection_handle&, ws_opcode, const std::string&) {
    handled++;
    const auto until = std::chrono::steady_clock::now() + 1ms;
    while(std::chrono::steady_clock::now() < until)
      ;
    return server_reply{};
  });
  server.set_close_handler([&](ws_connection_handle) { closed++; });
  server.listen(0);

  ws_peer peer;
  REQUIRE(peer.connect(server.local_port()));

  constexpr int per_write = 1500;
  std::string chunk;
  for(int i = 0; i < per_write; i++)
    chunk += client_frame(0x82, std::string(20, 'x'));

  int sent = 0;
  const auto t0 = std::chrono::steady_clock::now();
  while(std::chrono::steady_clock::now() - t0 < 3s && closed == 0)
  {
    if(sent - handled > per_write * 2 / 3)
    {
      std::this_thread::sleep_for(2ms);
      continue;
    }
    const bool written = peer.run_op([&](auto done) {
      boost::asio::async_write(
          peer.ws.next_layer(), boost::asio::buffer(chunk),
          [done](boost::system::error_code ec, std::size_t) { done(ec); });
    }, 10s);
    if(!written || peer.error)
      break;
    sent += per_write;
  }
  INFO("sent " << sent << ", handled " << handled);
  CHECK(closed == 0);

  CHECK(wait_until([&] { return closed > 0; }, 15s));
  CHECK(handled == sent);
}

TEST_CASE("ws_server_idle_client_that_answers_pings_is_kept", "[ws_server][limits]")
{
  // Nothing comes from the client but the pongs to the server's pings, for
  // four idle timeouts
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  std::atomic_int closed{};
  websocket_server_beast server{ctx};
  websocket_server_limits lim;
  lim.ws_idle_timeout = 1000ms;
  server.set_limits(lim);
  server.set_message_handler(
      [](const ws_connection_handle&, ws_opcode, const std::string&) {
    return server_reply{};
  });
  server.set_close_handler([&](ws_connection_handle) { closed++; });
  server.listen(0);

  ws_peer peer;
  REQUIRE(peer.connect(server.local_port()));
  boost::beast::flat_buffer buffer;
  bool read_ended = false;
  peer.io.restart();
  peer.ws.async_read(buffer, [&](boost::system::error_code, std::size_t) {
    read_ended = true;
  });
  peer.io.run_for(4000ms);
  CHECK(!read_ended);
  CHECK(closed == 0);

  boost::system::error_code ec;
  boost::beast::get_lowest_layer(peer.ws).close(ec);
  peer.io.run_for(500ms);
}

TEST_CASE("ws_server_without_idle_timeout_keeps_a_silent_client", "[ws_server][limits]")
{
  CHECK(websocket_server_limits{}.ws_idle_timeout == 300000ms);

  // The client reads nothing, so answers no ping: without a limit it stays
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  std::atomic_int closed{};
  websocket_server_beast server{ctx};
  server.set_message_handler(
      [](const ws_connection_handle&, ws_opcode, const std::string&) {
    return server_reply{};
  });
  server.set_close_handler([&](ws_connection_handle) { closed++; });
  websocket_server_limits no_limit;
  no_limit.ws_idle_timeout = 0ms;
  no_limit.ws_ping_interval = 100ms;
  server.set_limits(no_limit);
  server.listen(0);
  CHECK(server.limits().ws_idle_timeout == 0ms);

  ws_peer peer;
  REQUIRE(peer.connect(server.local_port()));
  std::this_thread::sleep_for(1500ms);
  CHECK(closed == 0);
}

TEST_CASE("ws_server_without_idle_timeout_pings_and_keeps_its_clients", "[ws_server][limits]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  std::atomic_int closed{};
  websocket_server_beast server{ctx};
  websocket_server_limits lim;
  lim.ws_idle_timeout = 0ms;
  lim.ws_ping_interval = 200ms;
  server.set_limits(lim);
  server.set_message_handler(
      [](const ws_connection_handle&, ws_opcode, const std::string&) {
    return server_reply{};
  });
  server.set_close_handler([&](ws_connection_handle) { closed++; });
  server.listen(0);

  ws_peer peer;
  REQUIRE(peer.connect(server.local_port()));
  int pings = 0;
  peer.ws.control_callback([&](boost::beast::websocket::frame_type kind, auto) {
    if(kind == boost::beast::websocket::frame_type::ping)
      pings++;
  });
  boost::beast::flat_buffer buffer;
  bool read_ended = false;
  peer.io.restart();
  peer.ws.async_read(buffer, [&](boost::system::error_code, std::size_t) {
    read_ended = true;
  });
  peer.io.run_for(1500ms);
  INFO("pings: " << pings);
  CHECK(pings >= 4);
  CHECK(!read_ended);
  CHECK(closed == 0);

  boost::system::error_code ec;
  boost::beast::get_lowest_layer(peer.ws).close(ec);
  peer.io.run_for(500ms);
}

TEST_CASE("ws_server_pings_while_clients_leave_and_the_server_stops", "[ws_server][limits]")
{
  // Pings every 2 ms, while clients leave abruptly and the server stops,
  // many times over a context shared with other servers
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  for(int round = 0; round < 40; round++)
  {
    auto server = std::make_unique<websocket_server_beast>(ctx);
    websocket_server_limits lim;
    lim.ws_idle_timeout = 0ms;
    lim.ws_ping_interval = 2ms;
    server->set_limits(lim);
    server->set_message_handler(
        [](const ws_connection_handle&, ws_opcode, const std::string&) {
      return server_reply{};
    });
    server->listen(0);
    const auto port = server->local_port();

    std::vector<std::thread> clients;
    for(int c = 0; c < 4; c++)
      clients.emplace_back([port, c, round] {
        ws_peer peer;
        if(!peer.connect(port))
          return;
        boost::beast::flat_buffer buffer;
        peer.io.restart();
        peer.ws.async_read(buffer, [](boost::system::error_code, std::size_t) {});
        peer.io.run_for(std::chrono::milliseconds(5 + (c * 7 + round) % 20));
        boost::system::error_code ec;
        boost::beast::get_lowest_layer(peer.ws).close(ec);
        peer.io.run_for(2ms);
      });
    std::this_thread::sleep_for(std::chrono::milliseconds(3 + round % 15));
    server->stop();
    server.reset();
    for(auto& t : clients)
      t.join();
  }
  SUCCEED();
}
