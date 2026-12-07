// Non-critical values streamed over UDP reach clients that connect to the
// dual-stack WebSocket server over IPv6 loopback, whatever family their UDP
// receiver has.
#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/protocols/oscquery/oscquery_client_asio.hpp>
#include <ossia/protocols/oscquery/oscquery_mirror_asio.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "BeastServerTestUtils.hpp"
#include "include_catch.hpp"

#include <boost/asio/ip/udp.hpp>

#include <atomic>
#include <bit>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

using namespace ossia::net;
using namespace std::chrono_literals;
using beast_test::context_runner;
using beast_test::wait_until;

namespace
{
bool has_ipv6_loopback()
{
  boost::asio::io_context io;
  boost::system::error_code ec;
  boost::asio::ip::tcp::socket s{io};
  s.open(boost::asio::ip::tcp::v6(), ec);
  if(ec)
    return false;
  s.bind({boost::asio::ip::address_v6::loopback(), 0}, ec);
  return !ec;
}

uint16_t free_udp_port()
{
  boost::asio::io_context io;
  boost::asio::ip::udp::socket s{io, {boost::asio::ip::udp::v4(), 0}};
  return s.local_endpoint().port();
}

struct spy_server final : ossia::oscquery_asio::oscquery_server_protocol
{
  using oscquery_server_protocol::oscquery_server_protocol;
  int streaming_clients()
  {
    ossia::lock_t lock{m_clientsMutex};
    int n = 0;
    for(auto& c : m_clients)
      n += bool(c->osc_socket);
    return n;
  }
  std::string first_client_ip()
  {
    ossia::lock_t lock{m_clientsMutex};
    return m_clients.empty() ? std::string{} : m_clients.front()->client_ip;
  }
};

struct test_server
{
  explicit test_server(bool legacy)
  {
    const auto ws_port = beast_test::free_port();
    port = ws_port;
    if(legacy)
    {
      auto p = std::make_unique<ossia::oscquery::oscquery_server_protocol>(
          free_udp_port(), ws_port);
      p->disable_zeroconf();
      device = std::make_unique<generic_device>(std::move(p), "server");
    }
    else
    {
      auto p = std::make_unique<spy_server>(ctx, free_udp_port(), ws_port, false);
      spy = p.get();
      device = std::make_unique<generic_device>(std::move(p), "server");
    }
    param = create_node(device->get_root_node(), "/f")
                .create_parameter(ossia::val_type::FLOAT);
    param->set_critical(false);
    runner.emplace(ctx);
  }

  ~test_server()
  {
    runner.reset();
    device.reset();
  }

  //! Pushes values until `received` counts `n` of them, false at the deadline
  bool streams(const std::function<int()>& received, int n = 10)
  {
    const int start = received();
    float v = 0.f;
    return wait_until([&] {
      param->push_value(v += 1.f);
      std::this_thread::sleep_for(5ms);
      return received() - start >= n;
    }, 5s);
  }

  network_context_ptr ctx = std::make_shared<network_context>();
  std::unique_ptr<generic_device> device;
  spy_server* spy{};
  parameter_base* param{};
  uint16_t port{};
  std::optional<context_runner> runner;
};

struct udp_sink
{
  udp_sink()
      : socket{io, {boost::asio::ip::udp::v4(), 0}}
  {
    socket.non_blocking(true);
  }
  uint16_t port() const { return socket.local_endpoint().port(); }
  int received()
  {
    char buf[1024];
    boost::system::error_code ec;
    while(!ec)
      if(socket.receive(boost::asio::buffer(buf), 0, ec) > 0 && !ec)
        count++;
    return count;
  }
  boost::asio::io_context io;
  boost::asio::ip::udp::socket socket;
  int count{};
};

// Reads the peer's WebSocket on a thread, so that Beast answers the server's pings
struct answers_pings
{
  explicit answers_pings(beast_test::ws_peer& p)
      : peer{p}
  {
    read();
    peer.io.restart();
    thread = std::thread{[this] { peer.io.run(); }};
  }
  ~answers_pings()
  {
    boost::asio::post(peer.io, [this] {
      boost::system::error_code ec;
      boost::beast::get_lowest_layer(peer.ws).close(ec);
    });
    thread.join();
  }
  void read()
  {
    peer.ws.async_read(buffer, [this](boost::system::error_code ec, std::size_t) {
      buffer.clear();
      if(!ec)
        read();
    });
  }
  beast_test::ws_peer& peer;
  boost::beast::flat_buffer buffer;
  std::thread thread;
};

void mirror_receives(bool legacy_server, bool legacy_mirror, const std::string& host)
{
  test_server server{legacy_server};
  const auto url = "ws://" + host + ":" + std::to_string(server.port);
  INFO(
      url << ", server " << (legacy_server ? "legacy" : "asio") << ", mirror "
          << (legacy_mirror ? "legacy" : "asio"));

  auto ctx = std::make_shared<network_context>();
  std::unique_ptr<generic_device> mirror;
  if(legacy_mirror)
    mirror = std::make_unique<generic_device>(
        std::make_unique<ossia::oscquery::oscquery_mirror_protocol>(url, free_udp_port()),
        "mirror");
  else
    mirror = std::make_unique<generic_device>(
        std::make_unique<ossia::oscquery_asio::oscquery_mirror_asio_protocol>(ctx, url),
        "mirror");
  std::optional<context_runner> runner;
  if(!legacy_mirror)
    runner.emplace(ctx);

  REQUIRE(mirror->get_protocol().update(mirror->get_root_node()));
  auto node = find_node(mirror->get_root_node(), "/f");
  REQUIRE(node);
  std::atomic_int got{};
  auto cb = node->get_parameter()->add_callback([&](const ossia::value&) { got++; });

  const bool asio_mirror_given_a_name = !legacy_mirror && host == "localhost";
  if(server.spy && !asio_mirror_given_a_name)
    REQUIRE(wait_until([&] { return server.spy->streaming_clients() == 1; }));
  CHECK(server.streams([&] { return got.load(); }));

  node->get_parameter()->remove_callback(cb);
  mirror->get_protocol().stop();
  runner.reset();
  mirror.reset();
}
}

TEST_CASE(
    "a WebSocket client on ::1 gets the stream on its IPv4 receiver",
    "[oscquery][ipv6][streaming]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");

  for(bool legacy : {false, true})
  {
    INFO((legacy ? "legacy server" : "asio server"));
    test_server server{legacy};
    udp_sink sink;
    beast_test::ws_peer client;
    REQUIRE(client.connect(server.port, "::1"));
    client.ws.text(true);
    client.ws.write(boost::asio::buffer(
        R"({"COMMAND":"START_OSC_STREAMING","DATA":{"LOCAL_SERVER_PORT":)"
        + std::to_string(sink.port()) + R"(,"LOCAL_SENDER_PORT":5555}})"));
    client.ws.write(boost::asio::buffer(std::string(R"({"COMMAND":"LISTEN","DATA":"/f"})")));
    answers_pings reading{client};
    if(server.spy)
      REQUIRE(wait_until([&] { return server.spy->streaming_clients() == 1; }));
    CHECK(server.streams([&] { return sink.received(); }));
  }
}

TEST_CASE(
    "mirrors given localhost or ::1 receive streamed values", "[oscquery][ipv6][streaming]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");

  for(std::string host : {"localhost", "[::1]", "127.0.0.1"})
    for(bool legacy_server : {false, true})
      for(bool legacy_mirror : {false, true})
        mirror_receives(legacy_server, legacy_mirror, host);
}

TEST_CASE(
    "the legacy mirror reaches a dual-stack server over IPv4",
    "[oscquery][ipv6][streaming]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");
  boost::asio::io_context io;
  boost::system::error_code ec;
  bool v6_first = false;
  for(auto& r : boost::asio::ip::tcp::resolver{io}.resolve("localhost", "1", ec))
  {
    v6_first = r.endpoint().address().is_v6();
    break;
  }
  if(!v6_first)
    SKIP("localhost does not resolve to ::1 first");

  test_server server{false};
  generic_device mirror{
      std::make_unique<ossia::oscquery::oscquery_mirror_protocol>(
          "ws://localhost:" + std::to_string(server.port), free_udp_port()),
      "mirror"};
  REQUIRE(wait_until([&] { return !server.spy->first_client_ip().empty(); }));
  CHECK(server.spy->first_client_ip() == "127.0.0.1");
  mirror.get_protocol().stop();
}

TEST_CASE(
    "the asio mirror receives OSC over IPv4 and IPv6", "[oscquery][ipv6][streaming]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");

  test_server server{false};
  auto ctx = std::make_shared<network_context>();
  const auto port = free_udp_port();
  auto proto = std::make_unique<ossia::oscquery_asio::oscquery_mirror_asio_protocol>(
      ctx, "ws://127.0.0.1:" + std::to_string(server.port), port);
  auto& p = *proto;
  generic_device mirror{std::move(proto), "mirror"};
  context_runner runner{ctx};
  REQUIRE(p.update(mirror.get_root_node()));
  auto node = find_node(mirror.get_root_node(), "/f");
  REQUIRE(node);

  boost::asio::io_context io;
  float v = 0.f;
  for(auto addr : {boost::asio::ip::make_address("127.0.0.1"),
                   boost::asio::ip::make_address("::1")})
  {
    INFO(addr.to_string());
    boost::asio::ip::udp::socket s{io, {addr, 0}};
    v += 1.f;
    std::string msg{"/f\0\0,f\0\0", 8};
    const auto bits = std::bit_cast<uint32_t>(v);
    for(int shift : {24, 16, 8, 0})
      msg.push_back(char((bits >> shift) & 0xff));
    CHECK(wait_until([&] {
      s.send_to(boost::asio::buffer(msg), {addr, port});
      return node->get_parameter()->value() == ossia::value{v};
    }, 2s));
  }
  p.stop();
}
