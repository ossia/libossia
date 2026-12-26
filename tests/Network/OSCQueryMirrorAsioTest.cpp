#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/exceptions.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/network/sockets/websocket_client_interface.hpp>
#include <ossia/protocols/oscquery/oscquery_client_asio.hpp>
#include <ossia/protocols/oscquery/oscquery_mirror_asio.hpp>
#include <ossia/protocols/oscquery/oscquery_mirror_asio_dense.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "BeastServerTestUtils.hpp"
#include "WebSocketTestPeer.hpp"
#include "include_catch.hpp"

#include <boost/asio/ip/udp.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
using namespace ossia::net;
using mirror_protocol = ossia::oscquery_asio::oscquery_mirror_asio_protocol;
using ossia::test::pump_for;
using ossia::test::pump_until;
using ossia::test::ws_test_peer;

namespace
{
std::string url(uint16_t port, std::string_view scheme = "ws")
{
  return std::string(scheme) + "://127.0.0.1:" + std::to_string(port);
}

uint16_t free_udp_port()
{
  boost::asio::io_context io;
  boost::asio::ip::udp::socket s{io, {boost::asio::ip::udp::v4(), 0}};
  return s.local_endpoint().port();
}

struct oscquery_test_server
{
  explicit oscquery_test_server(uint16_t ws_port = 0)
  {
    auto proto = std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(
        ctx, 0, ws_port);
    protocol = proto.get();
    device = std::make_unique<generic_device>(std::move(proto), "server");
    auto& node = create_node(device->get_root_node(), "/f");
    param = node.create_parameter(ossia::val_type::FLOAT);
    param->push_value(0.25f);
    thread = std::thread{[c = ctx] { c->run(); }};
  }

  ~oscquery_test_server()
  {
    ctx->context.stop();
    thread.join();
    device.reset();
  }

  uint16_t ws_port() const { return uint16_t(protocol->get_ws_port()); }
  uint16_t osc_port() const { return uint16_t(protocol->get_osc_port()); }

  std::shared_ptr<network_context> ctx = std::make_shared<network_context>();
  ossia::oscquery_asio::oscquery_server_protocol* protocol{};
  std::unique_ptr<generic_device> device;
  parameter_base* param{};
  std::thread thread;
};

struct streaming_spy_server final : ossia::oscquery_asio::oscquery_server_protocol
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
};
}

TEST_CASE(
    "asio mirror: stop() before the handshake, it never opens", "[oscquery][mirror]")
{
  ws_test_peer peer;
  auto ctx = std::make_shared<network_context>();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(peer.port()));
  auto& p = *proto;
  std::atomic_int opened{};
  auto on_open = [&] { opened++; };
  p.on_connection_open.connect<decltype(on_open)>(on_open);
  generic_device dev{std::move(proto), "mirror"};

  p.stop();
  pump_for(ctx->context, 300ms);

  CHECK(opened == 0);
  CHECK_FALSE(p.connected());
  CHECK(peer.handshakes == 0);
  p.on_connection_open.disconnect<decltype(on_open)>(on_open);
}

TEST_CASE("asio mirror: destroyed without a device", "[oscquery][mirror]")
{
  auto ctx = std::make_shared<network_context>();
  for(auto scheme : {"ws", "http"})
  {
    auto proto = std::make_unique<mirror_protocol>(ctx, url(1, scheme));
    proto->stop();
    proto.reset();
    SUCCEED();
  }
}

TEST_CASE("legacy mirror: destroyed without a device", "[oscquery][mirror]")
{
  auto proto = std::make_unique<ossia::oscquery::oscquery_mirror_protocol>(url(1));
  proto.reset();
  SUCCEED();
}

namespace
{
//! A legacy mirror connected to a scripted server that announced `host_info`,
//! once the mirror has handled it
struct legacy_mirror_on_peer
{
  explicit legacy_mirror_on_peer(const std::string& host_info)
      : proto{new ossia::oscquery::oscquery_mirror_protocol(
          url(peer.port()), free_udp_port())}
      , dev{std::unique_ptr<ossia::oscquery::oscquery_mirror_protocol>(proto), "mirror"}
  {
    proto->set_command_callback([this] { handled = true; });
    peer.send(true, host_info);
    peer.send(true, R"_({"COMMAND":"PATH_ADDED"})_");
    REQUIRE(ossia::test::wait_until([&] { return handled.load(); }));
    param = create_node(dev.get_root_node(), "/f").create_parameter(ossia::val_type::FLOAT);
  }

  ws_test_peer peer;
  std::atomic_bool handled{};
  ossia::oscquery::oscquery_mirror_protocol* proto{};
  generic_device dev;
  parameter_base* param{};
};

const std::string osc_f_half{"/f\0\0,f\0\0\x3f\0\0\0", 12};
}

TEST_CASE(
    "legacy mirror: values stay on the WebSocket for an IPv6 OSC server",
    "[oscquery][mirror][ipv6]")
{
  legacy_mirror_on_peer m{
      R"_({"NAME":"v6","OSC_IP":"2001:db8::1","OSC_PORT":1234,"OSC_TRANSPORT":"UDP","EXTENSIONS":{}})_"};
  CHECK(m.proto->push(*m.param, ossia::value{0.5f}));
  CHECK(ossia::test::wait_until([&] {
    auto msgs = m.peer.messages();
    return std::ranges::find(msgs, osc_f_half) != msgs.end();
  }));
}

TEST_CASE(
    "legacy mirror: an IPv4-mapped OSC address is sent to over UDP",
    "[oscquery][mirror][ipv6]")
{
  boost::asio::io_context io;
  boost::asio::ip::udp::socket sink{io, {boost::asio::ip::address_v4::loopback(), 0}};
  legacy_mirror_on_peer m{
      R"_({"NAME":"mapped","OSC_IP":"::ffff:127.0.0.1","OSC_PORT":)_"
      + std::to_string(sink.local_endpoint().port())
      + R"_(,"OSC_TRANSPORT":"UDP","EXTENSIONS":{}})_"};
  CHECK(m.proto->push(*m.param, ossia::value{0.5f}));

  std::array<char, 64> buf{};
  std::size_t received = 0;
  sink.async_receive(boost::asio::buffer(buf), [&](auto ec, std::size_t n) {
    if(!ec)
      received = n;
  });
  io.run_for(2s);
  CHECK(std::string(buf.data(), received) == osc_f_half);
}

TEST_CASE("asio mirror: open and close slots see the new state", "[oscquery][mirror]")
{
  ws_test_peer peer;
  auto ctx = std::make_shared<network_context>();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(peer.port()));
  auto& p = *proto;
  int connected_in_open = -1;
  int connected_in_close = -1;
  auto on_open = [&] { connected_in_open = p.connected(); };
  auto on_close = [&] { connected_in_close = p.connected(); };
  p.on_connection_open.connect<decltype(on_open)>(on_open);
  p.on_connection_closed.connect<decltype(on_close)>(on_close);
  generic_device dev{std::move(proto), "mirror"};

  REQUIRE(pump_until(ctx->context, [&] { return connected_in_open != -1; }));
  CHECK(connected_in_open == 1);
  peer.close_all();
  REQUIRE(pump_until(ctx->context, [&] { return connected_in_close != -1; }));
  CHECK(connected_in_close == 0);

  p.on_connection_open.disconnect<decltype(on_open)>(on_open);
  p.on_connection_closed.disconnect<decltype(on_close)>(on_close);
}

TEST_CASE("asio mirror: secure schemes open no connection", "[oscquery][mirror][tls]")
{
  for(auto scheme : {"wss", "https", "WSS", "Https"})
  {
    INFO(scheme);
    ws_test_peer peer;
    auto ctx = std::make_shared<network_context>();
    auto proto = std::make_unique<mirror_protocol>(ctx, url(peer.port(), scheme));
    auto& p = *proto;
    std::atomic_int failed{};
    auto on_fail = [&] { failed++; };
    p.on_connection_failure.connect<decltype(on_fail)>(on_fail);
    generic_device dev{std::move(proto), "mirror"};

    CHECK_FALSE(p.update(dev.get_root_node()));
    pump_for(ctx->context, 200ms);
    CHECK(peer.accepted == 0);
    CHECK(failed == 1);
    CHECK_FALSE(p.connected());
    p.on_connection_failure.disconnect<decltype(on_fail)>(on_fail);
  }
}

TEST_CASE("legacy mirror: secure schemes are rejected", "[oscquery][mirror][tls]")
{
  for(auto scheme : {"wss", "https", "WSS"})
  {
    INFO(scheme);
    CHECK_THROWS_AS(
        std::make_unique<ossia::oscquery::oscquery_mirror_protocol>(url(1, scheme)),
        ossia::connection_error);
  }
}

TEST_CASE("asio mirror: connect() after stop() mirrors again", "[oscquery][mirror]")
{
  oscquery_test_server server;
  auto ctx = std::make_shared<network_context>();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(server.ws_port()));
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};

  REQUIRE(p.update(dev.get_root_node()));
  REQUIRE(find_node(dev.get_root_node(), "/f"));

  p.stop();
  p.connect();
  REQUIRE(pump_until(ctx->context, [&] { return p.connected(); }));

  auto& g = create_node(server.device->get_root_node(), "/g");
  g.create_parameter(ossia::val_type::INT);
  CHECK(p.update(dev.get_root_node()));
  CHECK(find_node(dev.get_root_node(), "/g"));
}

TEST_CASE(
    "asio mirror: reconnections keep only the clients that are still used",
    "[oscquery][mirror][lifetime]")
{
  oscquery_test_server server;
  auto ctx = std::make_shared<network_context>();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(server.ws_port()));
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(p.update(dev.get_root_node()));

  for(int i = 0; i < 20; i++)
  {
    p.connect();
    REQUIRE(pump_until(ctx->context, [&] { return p.connected(); }));
  }
  CHECK(p.spent_clients() == 0);

  {
    auto held = p.ws_client();
    REQUIRE(held);
    p.connect();
    REQUIRE(pump_until(ctx->context, [&] { return p.connected(); }));
    CHECK(p.spent_clients() == 1);
    held->send_message(std::string("{}"));
    CHECK_FALSE(held->connected());
  }

  p.connect();
  REQUIRE(pump_until(ctx->context, [&] { return p.connected(); }));
  CHECK(p.spent_clients() == 0);
}

TEST_CASE(
    "asio mirror: no UDP sender from a reconnection to the next HOST_INFO",
    "[oscquery][mirror]")
{
  oscquery_test_server server;
  auto ctx = std::make_shared<network_context>();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(server.ws_port()));
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(p.update(dev.get_root_node()));
  REQUIRE(pump_until(ctx->context, [&] { return p.osc_connected(); }));
  auto* first = p.current_osc_sender();

  p.connect();
  CHECK_FALSE(p.osc_connected());
  REQUIRE(pump_until(ctx->context, [&] { return p.osc_connected(); }));
  CHECK(p.current_osc_sender() == first);

  p.stop();
  CHECK_FALSE(p.osc_connected());
}

TEST_CASE(
    "asio mirror: after a reconnect, values go to the new OSC port",
    "[oscquery][mirror]")
{
  auto first = std::make_unique<oscquery_test_server>();
  const auto ws_port = first->ws_port();
  const auto first_osc_port = first->osc_port();

  auto ctx = std::make_shared<network_context>();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(ws_port));
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(p.update(dev.get_root_node()));
  REQUIRE(pump_until(ctx->context, [&] {
    return p.osc_connected() && p.get_host_info().osc_port == first_osc_port;
  }));

  p.stop();
  first.reset();
  oscquery_test_server second{ws_port};
  REQUIRE(second.osc_port() != first_osc_port);
  p.connect();
  REQUIRE(pump_until(
      ctx->context, [&] { return p.get_host_info().osc_port == second.osc_port(); }));

  auto mirrored = find_node(dev.get_root_node(), "/f");
  REQUIRE(mirrored);
  auto param = mirrored->get_parameter();
  REQUIRE(param);
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  bool received = false;
  while(!received && std::chrono::steady_clock::now() < deadline)
  {
    param->push_value(0.75f);
    pump_for(ctx->context, 20ms);
    received = second.param->value() == ossia::value{0.75f};
  }
  CHECK(received);
}

TEST_CASE(
    "asio mirror: requests OSC streaming whether HOST_INFO or the WebSocket comes first",
    "[oscquery][mirror]")
{
  auto server_ctx = std::make_shared<network_context>();
  auto server_proto = std::make_unique<streaming_spy_server>(server_ctx, 0, 0);
  auto& server = *server_proto;
  generic_device server_dev{std::move(server_proto), "server"};
  auto server_param
      = create_node(server_dev.get_root_node(), "/f").create_parameter(ossia::val_type::FLOAT);
  server_param->set_critical(false);
  std::thread server_thread{[c = server_ctx] { c->run(); }};

  {
    auto ctx = std::make_shared<network_context>();
    auto proto = std::make_unique<mirror_protocol>(
        ctx, url(uint16_t(server.get_ws_port())));
    auto& p = *proto;
    generic_device dev{std::move(proto), "mirror"};
    REQUIRE(p.update(dev.get_root_node()));
    auto mirrored = find_node(dev.get_root_node(), "/f");
    REQUIRE(mirrored);
    REQUIRE(mirrored->get_parameter());

    CHECK(pump_until(ctx->context, [&] { return server.streaming_clients() == 1; }, 3000ms));

    bool received = false;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while(!received && std::chrono::steady_clock::now() < deadline)
    {
      server_param->push_value(0.5f);
      pump_for(ctx->context, 20ms);
      received = mirrored->get_parameter()->value() == ossia::value{0.5f};
    }
    CHECK(received);
    p.stop();
  }

  server_ctx->context.stop();
  server_thread.join();
}

TEST_CASE(
    "asio mirror: destroyed while its context runs on another thread",
    "[oscquery][mirror][lifetime]")
{
  oscquery_test_server server;
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};

  std::atomic_bool flooding{true};
  std::atomic<uint16_t> target{};
  std::thread flood{[&] {
    boost::asio::io_context io;
    boost::asio::ip::udp::socket s{io, {boost::asio::ip::udp::v4(), 0}};
    const char msg[] = "/f\0\0,f\0\0\0\0\0\0";
    boost::system::error_code ec;
    while(flooding)
      if(auto port = target.load())
        s.send_to(
            boost::asio::buffer(msg, sizeof(msg) - 1),
            {boost::asio::ip::address_v4::loopback(), port}, 0, ec);
  }};

  for(int i = 0; i < 20; i++)
  {
    const auto port = free_udp_port();
    auto proto = std::make_unique<mirror_protocol>(ctx, url(server.ws_port()), port);
    auto& p = *proto;
    generic_device dev{std::move(proto), "mirror"};
    REQUIRE(p.update(dev.get_root_node()));
    target = port;
    std::this_thread::sleep_for(5ms);
  }
  flooding = false;
  flood.join();

  CHECK(runner.responsive());
  CHECK(runner.escaped == 0);
}

TEST_CASE(
    "asio mirror: connect() after stop() with a fixed OSC port", "[oscquery][mirror]")
{
  oscquery_test_server server;
  auto ctx = std::make_shared<network_context>();
  auto proto
      = std::make_unique<mirror_protocol>(ctx, url(server.ws_port()), free_udp_port());
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(p.update(dev.get_root_node()));

  p.stop();
  REQUIRE_NOTHROW(p.connect());
  REQUIRE(pump_until(ctx->context, [&] { return p.connected(); }));
  CHECK(p.update(dev.get_root_node()));
}

namespace
{
bool udp_port_bound(uint16_t port)
{
  boost::asio::io_context io;
  boost::asio::ip::udp::socket s{io};
  s.open(boost::asio::ip::udp::v4());
  boost::system::error_code ec;
  s.bind({boost::asio::ip::udp::v4(), port}, ec);
  return bool(ec);
}

void send_osc_float(uint16_t port, float value = 1.f)
{
  std::string msg("/f\0\0,f\0\0", 8);
  uint32_t bits;
  std::memcpy(&bits, &value, 4);
  for(int shift = 24; shift >= 0; shift -= 8)
    msg += char((bits >> shift) & 0xFF);
  boost::asio::io_context io;
  boost::asio::ip::udp::socket s{io, {boost::asio::ip::udp::v4(), 0}};
  s.send_to(
      boost::asio::buffer(msg), {boost::asio::ip::address_v4::loopback(), port});
}

void from_value_callback(std::function<void(mirror_protocol&)> action)
{
  oscquery_test_server server;
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  const auto port = free_udp_port();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(server.ws_port()), port);
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(p.update(dev.get_root_node()));
  auto node = find_node(dev.get_root_node(), "/f");
  REQUIRE(node);

  std::atomic_int entered{}, returned{};
  node->get_parameter()->add_callback([&](const ossia::value&) {
    if(entered++ == 0)
    {
      action(p);
      returned++;
    }
  });
  send_osc_float(port);

  const bool done = beast_test::wait_until([&] { return returned > 0; }, 5s);
  CHECK(entered > 0);
  CHECK(done);
  CHECK(runner.responsive(2s));
  if(!done)
  {
    std::fprintf(stderr, "the network thread is blocked in the value callback\n");
    std::_Exit(1);
  }
}
}

TEST_CASE("asio mirror: a value callback can stop it", "[oscquery][mirror][lifetime]")
{
  from_value_callback([](mirror_protocol& p) { p.stop(); });
}

TEST_CASE("asio mirror: a value callback can reconnect it", "[oscquery][mirror][lifetime]")
{
  from_value_callback([](mirror_protocol& p) { p.connect(); });
}

TEST_CASE(
    "asio mirror: a fixed OSC port is free once the mirror is destroyed",
    "[oscquery][mirror][lifetime]")
{
  oscquery_test_server server;
  const auto port = free_udp_port();

  SECTION("context running on another thread")
  {
    auto ctx = std::make_shared<network_context>();
    beast_test::context_runner runner{ctx};
    for(int i = 0; i < 30; i++)
    {
      INFO(i);
      std::unique_ptr<generic_device> dev;
      REQUIRE_NOTHROW(
          dev = std::make_unique<generic_device>(
              std::make_unique<mirror_protocol>(ctx, url(server.ws_port()), port),
              "mirror"));
      std::this_thread::sleep_for(10ms);
      dev.reset();
      CHECK_FALSE(udp_port_bound(port));
    }
    CHECK(runner.responsive());
    CHECK(runner.escaped == 0);
  }

  SECTION("context not run between the mirrors")
  {
    auto ctx = std::make_shared<network_context>();
    for(int i = 0; i < 5; i++)
    {
      INFO(i);
      std::unique_ptr<generic_device> dev;
      REQUIRE_NOTHROW(
          dev = std::make_unique<generic_device>(
              std::make_unique<mirror_protocol>(ctx, url(server.ws_port()), port),
              "mirror"));
      dev.reset();
      CHECK_FALSE(udp_port_bound(port));
    }
  }
}

TEST_CASE(
    "asio mirror: connect() keeps receiving on its fixed OSC port",
    "[oscquery][mirror][lifetime]")
{
  oscquery_test_server server;
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  const auto port = free_udp_port();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(server.ws_port()), port);
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(p.update(dev.get_root_node()));
  auto param = find_node(dev.get_root_node(), "/f")->get_parameter();

  for(int i = 0; i < 20; i++)
  {
    INFO(i);
    std::promise<void> busy;
    if(i % 2)
      boost::asio::post(
          ctx->context, [f = busy.get_future().share()] { f.wait_for(2s); });
    REQUIRE_NOTHROW(p.connect());
    busy.set_value();
    CHECK(runner.responsive());
    CHECK(udp_port_bound(port));

    const float v = i + 1;
    const bool received = beast_test::wait_until([&] {
      send_osc_float(port, v);
      return param->value() == ossia::value{v};
    }, 2s);
    CHECK(received);
  }
  CHECK(runner.escaped == 0);
}

TEST_CASE(
    "asio mirror: destroyed while several threads run its context",
    "[oscquery][mirror][lifetime]")
{
  oscquery_test_server server;
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  std::vector<std::thread> more;
  std::atomic_int escaped{};
  for(int i = 0; i < 3; i++)
    more.emplace_back([&] {
      for(;;)
      {
        try
        {
          ctx->context.run();
          return;
        }
        catch(...)
        {
          escaped++;
        }
      }
    });

  std::atomic_bool flooding{true};
  std::atomic<uint16_t> target{};
  std::thread flood{[&] {
    boost::asio::io_context io;
    boost::asio::ip::udp::socket s{io, {boost::asio::ip::udp::v4(), 0}};
    const char msg[] = "/f\0\0,f\0\0\0\0\0\0";
    boost::system::error_code ec;
    while(flooding)
      if(auto port = target.load())
        s.send_to(
            boost::asio::buffer(msg, sizeof(msg) - 1),
            {boost::asio::ip::address_v4::loopback(), port}, 0, ec);
  }};

  for(int i = 0; i < 100; i++)
  {
    const auto port = free_udp_port();
    generic_device dev{
        std::make_unique<mirror_protocol>(ctx, url(server.ws_port()), port), "mirror"};
    target = port;
    std::this_thread::sleep_for(3ms);
  }
  flooding = false;
  flood.join();

  CHECK(runner.responsive());
  runner.guard.reset();
  ctx->context.stop();
  for(auto& t : more)
    t.join();
  CHECK(runner.escaped == 0);
  CHECK(escaped == 0);
}

using dense_protocol = ossia::oscquery_asio::oscquery_mirror_asio_protocol_dense;

namespace
{
//! Answers every HTTP request with a HOST_INFO whose OSC port is a UDP socket
//! the test reads, or "/" with namespace_body if there is one
struct host_info_stub
{
  //! osc_ip: the address it announces, where its UDP socket is bound
  explicit host_info_stub(std::string ns = {}, std::string osc_ip = "127.0.0.1")
      : namespace_body{std::move(ns)}
  {
    namespace asio = boost::asio;
    const auto address = asio::ip::make_address(osc_ip);
    sink.open(address.is_v6() ? asio::ip::udp::v6() : asio::ip::udp::v4());
    sink.bind({address, 0});
    sink.non_blocking(true);
    body = R"_({"NAME":"stub","OSC_IP":")_" + osc_ip
           + R"_(","OSC_TRANSPORT":"UDP","OSC_PORT":)_"
           + std::to_string(sink.local_endpoint().port()) + R"_(,"EXTENSIONS":{}})_";
    asio::co_spawn(ioc, accept_loop(), asio::detached);
    thread = std::thread{[this] { ioc.run(); }};
  }

  ~host_info_stub()
  {
    ioc.stop();
    thread.join();
  }

  uint16_t port() const { return acceptor.local_endpoint().port(); }

  int drain()
  {
    int n = 0;
    char buf[65536];
    boost::system::error_code ec;
    while(sink.receive(boost::asio::buffer(buf), 0, ec) > 0 || !ec)
      n++;
    return n;
  }

  boost::asio::awaitable<void> accept_loop()
  {
    namespace asio = boost::asio;
    for(;;)
    {
      auto [ec, sock] = co_await acceptor.async_accept(asio::as_tuple(asio::use_awaitable));
      if(ec)
        co_return;
      asio::co_spawn(ioc, serve(std::move(sock)), asio::detached);
    }
  }

  boost::asio::awaitable<void> serve(boost::asio::ip::tcp::socket sock)
  {
    namespace asio = boost::asio;
    namespace http = boost::beast::http;
    boost::beast::flat_buffer buf;
    for(;;)
    {
      http::request<http::string_body> req;
      auto [ec, n] = co_await http::async_read(sock, buf, req, asio::as_tuple(asio::use_awaitable));
      if(ec)
        co_return;
      http::response<http::string_body> res{http::status::ok, req.version()};
      res.set(http::field::content_type, "application/json");
      res.body() = req.target() == "/" && !namespace_body.empty() ? namespace_body : body;
      res.keep_alive(req.keep_alive());
      res.prepare_payload();
      auto [wec, wn] = co_await http::async_write(sock, res, asio::as_tuple(asio::use_awaitable));
      replied++;
      if(wec || !res.keep_alive())
        co_return;
    }
  }

  boost::asio::io_context ioc;
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{
      ioc.get_executor()};
  boost::asio::ip::tcp::acceptor acceptor{
      ioc, {boost::asio::ip::address_v4::loopback(), 0}};
  boost::asio::ip::udp::socket sink{ioc};
  std::string body;
  std::string namespace_body;
  std::atomic_int replied{};
  std::thread thread;
};
}

TEST_CASE(
    "asio mirror: a HOST_INFO handled while it stops publishes no UDP sender",
    "[oscquery][mirror][lifetime]")
{
  host_info_stub stub;
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  int published_after_stop = 0;
  for(int i = 0; i < 1000; i++)
  {
    const int before = stub.replied;
    auto proto = std::make_unique<mirror_protocol>(ctx, url(stub.port()));
    auto& p = *proto;
    generic_device dev{std::move(proto), "mirror"};
    while(stub.replied == before)
      std::this_thread::yield();
    p.stop();
    std::promise<void> drained;
    boost::asio::post(ctx->context, [&] { drained.set_value(); });
    drained.get_future().wait();
    published_after_stop += p.osc_connected();
  }
  CHECK(published_after_stop == 0);
  CHECK(runner.escaped == 0);
}

TEST_CASE("dense asio mirror: sends nothing once stopped", "[oscquery][mirror][dense]")
{
  host_info_stub stub;
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  auto proto = std::make_unique<dense_protocol>(ctx, url(stub.port()));
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};

  REQUIRE(beast_test::wait_until([&] { return stub.drain() > 0; }));
  p.stop();
  stub.drain();
  CHECK_FALSE(beast_test::wait_until([&] { return stub.drain() > 0; }, 300ms));

  p.connect();
  CHECK(beast_test::wait_until([&] { return stub.drain() > 0; }));
  CHECK(runner.escaped == 0);
}

TEST_CASE(
    "dense asio mirror: destroyed while its context runs", "[oscquery][mirror][dense]")
{
  host_info_stub stub;
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  for(int i = 0; i < 20; i++)
  {
    generic_device dev{std::make_unique<dense_protocol>(ctx, url(stub.port())), "mirror"};
    REQUIRE(beast_test::wait_until([&] { return stub.drain() > 0; }));
  }
  CHECK(runner.responsive());
  CHECK(runner.escaped == 0);
}

TEST_CASE("dense asio mirror: receives OSC sent over IPv6", "[oscquery][mirror][dense]")
{
  oscquery_test_server server;
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  const auto port = free_udp_port();
  auto proto = std::make_unique<dense_protocol>(ctx, url(server.ws_port()), port);
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(p.update(dev.get_root_node()));
  auto node = find_node(dev.get_root_node(), "/f");
  REQUIRE(node);

  boost::asio::io_context io;
  boost::asio::ip::udp::socket s{io, {boost::asio::ip::udp::v6(), 0}};
  const char msg[] = "/f\0\0,f\0\0\x3f\x80\0\0";
  const bool received = beast_test::wait_until([&] {
    s.send_to(
        boost::asio::buffer(msg, sizeof(msg) - 1),
        {boost::asio::ip::address_v6::loopback(), port});
    return node->get_parameter()->value() == ossia::value{1.f};
  }, 2s);
  CHECK(received);
}

TEST_CASE(
    "dense asio mirror: destroyed under a UDP flood while its context runs",
    "[oscquery][mirror][dense][lifetime]")
{
  host_info_stub stub;
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};

  std::atomic_bool flooding{true};
  std::atomic<uint16_t> target{};
  std::thread flood{[&] {
    boost::asio::io_context io;
    boost::asio::ip::udp::socket s{io, {boost::asio::ip::udp::v4(), 0}};
    const char msg[] = "/f\0\0,f\0\0\0\0\0\0";
    boost::system::error_code ec;
    while(flooding)
      if(auto port = target.load())
        s.send_to(
            boost::asio::buffer(msg, sizeof(msg) - 1),
            {boost::asio::ip::address_v4::loopback(), port}, 0, ec);
  }};

  for(int i = 0; i < 30; i++)
  {
    const auto port = free_udp_port();
    generic_device dev{
        std::make_unique<dense_protocol>(ctx, url(stub.port()), port), "mirror"};
    target = port;
    std::this_thread::sleep_for(5ms);
  }
  flooding = false;
  flood.join();

  CHECK(runner.responsive());
  CHECK(runner.escaped == 0);
}

namespace
{
struct namespace_reply_fixture
{
  namespace_reply_fixture()
  {
    for(int i = 0; i < 8; i++)
      create_node(server.device->get_root_node(), "/n" + std::to_string(i))
          .create_parameter(ossia::val_type::INT);
  }

  template <typename Protocol, typename F>
  Protocol& make_mirror(F& on_created)
  {
    auto proto = std::make_unique<Protocol>(ctx, url(server.ws_port(), "http"));
    auto& p = *proto;
    dev = std::make_unique<generic_device>(std::move(proto), "mirror");
    dev->on_node_created.connect<F>(on_created);
    return p;
  }

  oscquery_test_server server;
  std::shared_ptr<network_context> ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  beast_test::context_runner second_runner{ctx};
  std::unique_ptr<generic_device> dev;
};

template <typename Protocol>
void stop_during_a_namespace_reply(bool destroy)
{
  namespace_reply_fixture f;
  std::atomic_bool entered{}, stopped{};
  std::atomic_int after_stop{};
  auto on_created = [&](node_base&) {
    if(stopped)
      after_stop++;
    else if(!entered.exchange(true))
      beast_test::wait_until([&] { return stopped.load(); }, 500ms);
  };
  auto& p = f.make_mirror<Protocol>(on_created);
  p.update_async(f.dev->get_root_node());
  REQUIRE(beast_test::wait_until([&] { return entered.load(); }));

  if(destroy)
    f.dev.reset();
  else
    p.stop();
  stopped = true;

  CHECK_FALSE(beast_test::wait_until([&] { return after_stop > 0; }, 300ms));
  CHECK(f.runner.responsive(2s));
  CHECK(f.runner.escaped + f.second_runner.escaped == 0);
  f.dev.reset();
}

template <typename Protocol>
void from_a_namespace_reply(std::function<void(Protocol&)> action)
{
  namespace_reply_fixture f;
  std::atomic_int entered{}, returned{};
  Protocol* proto{};
  auto on_created = [&](node_base&) {
    if(entered++ == 0)
    {
      action(*proto);
      returned++;
    }
  };
  proto = &f.make_mirror<Protocol>(on_created);
  proto->update_async(f.dev->get_root_node());

  const bool done = beast_test::wait_until([&] { return returned > 0; }, 5s);
  CHECK(entered > 0);
  CHECK(done);
  if(!done)
  {
    std::fprintf(stderr, "the network thread is blocked in the reply's callback\n");
    std::_Exit(1);
  }
  CHECK(f.runner.responsive(2s));
  CHECK(f.runner.escaped + f.second_runner.escaped == 0);
  f.dev.reset();
}
}

TEST_CASE(
    "asio mirror: no HTTP reply reaches it once stop() returned",
    "[oscquery][mirror][lifetime]")
{
  stop_during_a_namespace_reply<mirror_protocol>(false);
}

TEST_CASE(
    "asio mirror: destroyed while an HTTP reply is being handled",
    "[oscquery][mirror][lifetime]")
{
  stop_during_a_namespace_reply<mirror_protocol>(true);
}

TEST_CASE(
    "asio mirror: an HTTP reply's callback can stop or reconnect it",
    "[oscquery][mirror][lifetime]")
{
  SECTION("stop") { from_a_namespace_reply<mirror_protocol>([](auto& p) { p.stop(); }); }
  SECTION("connect")
  {
    from_a_namespace_reply<mirror_protocol>([](auto& p) { p.connect(); });
  }
}

TEST_CASE(
    "dense asio mirror: no HTTP reply reaches it once stop() returned",
    "[oscquery][mirror][dense][lifetime]")
{
  stop_during_a_namespace_reply<dense_protocol>(false);
}

TEST_CASE(
    "dense asio mirror: destroyed while an HTTP reply is being handled",
    "[oscquery][mirror][dense][lifetime]")
{
  stop_during_a_namespace_reply<dense_protocol>(true);
}

TEST_CASE(
    "dense asio mirror: an HTTP reply's callback can stop or reconnect it",
    "[oscquery][mirror][dense][lifetime]")
{
  SECTION("stop") { from_a_namespace_reply<dense_protocol>([](auto& p) { p.stop(); }); }
  SECTION("connect")
  {
    from_a_namespace_reply<dense_protocol>([](auto& p) { p.connect(); });
  }
}

TEST_CASE(
    "dense asio mirror: its sender waits while an HTTP reply is being handled",
    "[oscquery][mirror][dense][lifetime]")
{
  std::string ns = R"_({"FULL_PATH":"/","CONTENTS":{)_";
  for(int i = 0; i < 4; i++)
  {
    const auto n = std::to_string(i);
    ns += (i ? "," : "") + ("\"n" + n + R"_(":{"FULL_PATH":"/n)_" + n)
          + R"_(","TYPE":"f","VALUE":[0.5]})_";
  }
  ns += "}}";
  host_info_stub stub{ns};
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx}, second_runner{ctx};

  std::atomic_int entered{}, sent_during{-1};
  auto on_created = [&](node_base&) {
    if(entered++ == 0)
    {
      stub.drain();
      std::this_thread::sleep_for(300ms);
      sent_during = stub.drain();
    }
  };
  auto proto = std::make_unique<dense_protocol>(ctx, url(stub.port(), "http"));
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(beast_test::wait_until([&] { return stub.drain() > 0; }));

  dev.on_node_created.connect<decltype(on_created)>(on_created);
  p.update_async(dev.get_root_node());
  REQUIRE(beast_test::wait_until([&] { return sent_during >= 0; }));
  CHECK(sent_during == 0);
  CHECK(beast_test::wait_until([&] { return stub.drain() > 0; }));
  CHECK(runner.escaped + second_runner.escaped == 0);
}

TEST_CASE(
    "asio mirror: values pushed over its WebSocket while it reconnects",
    "[oscquery][mirror]")
{
  std::mutex seen_mutex;
  std::vector<float> seen;
  oscquery_test_server server;
  auto ctx = std::make_shared<network_context>();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(server.ws_port()));
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};

  REQUIRE(p.update(dev.get_root_node()));
  auto* node = find_node(dev.get_root_node(), "/f");
  REQUIRE(node);
  node->set(ossia::net::critical_attribute{}, true);
  auto& param = *node->get_parameter();
  REQUIRE(pump_until(ctx->context, [&] { return p.connected(); }));

  std::atomic_bool done{false};
  std::atomic_int pushed{0};
  std::thread pusher{[&] {
    float v = 0.f;
    while(!done)
    {
      p.push(param, ossia::value{v += 1.f});
      pushed++;
    }
  }};

  for(int i = 0; i < 20; i++)
  {
    p.connect();
    CHECK(pump_until(ctx->context, [&] { return p.connected(); }));
  }
  done = true;
  pusher.join();
  CHECK(pushed > 0);

  server.param->add_callback([&](const ossia::value& v) {
    std::lock_guard l{seen_mutex};
    seen.push_back(ossia::convert<float>(v));
  });
  for(int i = 0; i < 5; i++)
  {
    p.connect();
    REQUIRE(pump_until(ctx->context, [&] { return p.connected(); }));
    const float v = -1000.f - float(i);
    p.push(param, ossia::value{v});
    CHECK(pump_until(ctx->context, [&] {
      std::lock_guard l{seen_mutex};
      return std::find(seen.begin(), seen.end(), v) != seen.end();
    }));
  }
}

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
}

TEST_CASE("asio mirror: over the IPv6 loopback it reaches the legacy server over UDP", "[oscquery][mirror]")
{
  // The legacy server receives OSC on IPv4 only: asked over ::1, its
  // HOST_INFO says 127.0.0.1, where the mirror sends its values
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");
  auto legacy = std::make_unique<ossia::oscquery::oscquery_server_protocol>(0, 0);
  legacy->disable_zeroconf();
  auto& legacy_proto = *legacy;
  generic_device server{std::move(legacy), "legacy"};
  auto server_param
      = create_node(server.get_root_node(), "/f").create_parameter(ossia::val_type::FLOAT);
  REQUIRE(legacy_proto.get_ws_port() > 0);

  auto ctx = std::make_shared<network_context>();
  auto proto = std::make_unique<mirror_protocol>(
      ctx, "ws://[::1]:" + std::to_string(legacy_proto.get_ws_port()));
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(p.update(dev.get_root_node()));
  REQUIRE(pump_until(ctx->context, [&] { return p.osc_connected(); }));
  CHECK(p.get_host_info().osc_ip == std::optional<std::string>{"127.0.0.1"});

  auto param = find_node(dev.get_root_node(), "/f")->get_parameter();
  REQUIRE(param);
  const auto deadline = std::chrono::steady_clock::now() + 3s;
  bool received = false;
  while(!received && std::chrono::steady_clock::now() < deadline)
  {
    param->push_value(0.75f);
    pump_for(ctx->context, 20ms);
    received = server_param->value() == ossia::value{0.75f};
  }
  CHECK(received);
}

TEST_CASE("asio mirror: a server that announces an IPv6 address gets its OSC there", "[oscquery][mirror]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");
  host_info_stub stub{{}, "::1"};
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  auto proto = std::make_unique<mirror_protocol>(ctx, url(stub.port(), "http"));
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(beast_test::wait_until([&] { return p.osc_connected(); }));

  auto& node = ossia::net::create_node(dev.get_root_node(), "/f");
  auto param = node.create_parameter(ossia::val_type::FLOAT);
  CHECK(beast_test::wait_until([&] {
    param->push_value(0.5f);
    return stub.drain() > 0;
  }));
}
