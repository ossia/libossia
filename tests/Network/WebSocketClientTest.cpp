#include <ossia/detail/config.hpp>

#include <ossia/network/common/websocket_log_sink.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/sockets/websocket_client_beast.hpp>
#include <ossia/network/sockets/websocket_common.hpp>
#include <ossia/network/sockets/websocket_factory.hpp>
#include <ossia/network/sockets/websocket_header_client.hpp>
#include <ossia/network/sockets/websocket_simple_beast.hpp>
#include <ossia/protocols/osc/osc_factory.hpp>
#include <ossia/protocols/oscquery/oscquery_mirror_asio.hpp>

#include "WebSocketTestPeer.hpp"
#include "include_catch.hpp"

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

using namespace std::chrono_literals;
using namespace ossia::net;
using ossia::test::pump_for;
using ossia::test::pump_until;
using ossia::test::wait_until;
using ossia::test::ws_test_peer;

namespace
{
struct signal_counter
{
  std::atomic_int open{0};
  std::atomic_int close{0};
  std::atomic_int fail{0};
  void on_open() { open++; }
  void on_close() { close++; }
  void on_fail() { fail++; }

  template <typename T>
  void watch(T& s)
  {
    s.on_open.template connect<&signal_counter::on_open>(*this);
    s.on_close.template connect<&signal_counter::on_close>(*this);
    s.on_fail.template connect<&signal_counter::on_fail>(*this);
  }
};

std::string url(uint16_t port, std::string_view scheme = "ws")
{
  return std::string(scheme) + "://127.0.0.1:" + std::to_string(port);
}

auto counting_handler(std::shared_ptr<std::atomic_int> n)
{
  return ws_client_message_handler{
      [n](const ws_connection_handle&, ws_opcode, std::string&) { (*n)++; }};
}

struct context_thread
{
  boost::asio::io_context ctx;
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{
      ctx.get_executor()};
  std::thread thread{[this] { ctx.run(); }};
  ~context_thread()
  {
    work.reset();
    ctx.stop();
    thread.join();
  }
};
}

TEST_CASE("parse_websocket_uri", "[ws][uri]")
{
  auto a = parse_websocket_uri("ws://[::1]:5678/foo");
  CHECK(a.host == "::1");
  CHECK(a.port == "5678");
  CHECK(a.path == "/foo");

  auto b = parse_websocket_uri("ws://host:5678?HOST_INFO");
  CHECK(b.host == "host");
  CHECK(b.port == "5678");
  CHECK(b.path == "/?HOST_INFO");

  auto c = parse_websocket_uri("ws://user@host:5678/");
  CHECK(c.host == "host");
  CHECK(c.port == "5678");

  auto d = parse_websocket_uri("WS://host:1");
  CHECK(d.host == "host");
  CHECK(d.port == "1");
  CHECK_FALSE(d.secure);

  auto e = parse_websocket_uri("ws://[fe80::1%25eth0]:5678/");
  CHECK(e.host == "fe80::1%eth0");
  CHECK(e.port == "5678");

  auto f = parse_websocket_uri("wss://example.com");
  CHECK(f.secure);
  CHECK(f.port == "443");
  CHECK(f.path == "/");

  auto g = parse_websocket_uri("example.com:1234/a/b?c#d");
  CHECK(g.host == "example.com");
  CHECK(g.port == "1234");
  CHECK(g.path == "/a/b?c");
}
