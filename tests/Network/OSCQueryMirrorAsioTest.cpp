#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/exceptions.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/protocols/oscquery/oscquery_client_asio.hpp>
#include <ossia/protocols/oscquery/oscquery_mirror_asio.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "BeastServerTestUtils.hpp"
#include "WebSocketTestPeer.hpp"
#include "include_catch.hpp"

#include <boost/asio/ip/udp.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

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
