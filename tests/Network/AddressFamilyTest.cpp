#include <ossia/detail/config.hpp>
#include <ossia/detail/variant.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/base/parameter_data.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/resolve.hpp>
#include <ossia/network/resolve_transport.hpp>
#include <ossia/network/sockets/tcp_socket.hpp>
#include <ossia/network/sockets/udp_socket.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>

#include "include_catch.hpp"

#include <chrono>
#include <functional>
#include <string>
#include <thread>

#if defined(OSSIA_PROTOCOL_OSC)
#include <ossia/protocols/osc/osc_factory.hpp>
#endif

#if defined(OSSIA_PROTOCOL_OSCQUERY)
#include <ossia/protocols/oscquery/http_requests.hpp>
#include <ossia/protocols/oscquery/oscquery_mirror_asio.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>
#endif

namespace asio = boost::asio;
using namespace std::chrono_literals;

namespace
{
bool has_ipv6_loopback()
{
  asio::io_context ctx;
  boost::system::error_code ec;
  asio::ip::udp::socket s{ctx};
  s.open(asio::ip::udp::v6(), ec);
  if(ec)
    return false;
  s.bind({asio::ip::address_v6::loopback(), 0}, ec);
  return !ec;
}

template <typename Proto>
uint16_t free_port(typename Proto::endpoint ep)
{
  asio::io_context ctx;
  typename Proto::socket s{ctx};
  s.open(ep.protocol());
  s.bind(ep);
  return s.local_endpoint().port();
}

uint16_t free_udp_port()
{
  return free_port<asio::ip::udp>({asio::ip::address_v4::loopback(), 0});
}
uint16_t free_tcp_port()
{
  return free_port<asio::ip::tcp>({asio::ip::address_v4::loopback(), 0});
}

bool pump_until(
    asio::io_context& ctx, const std::function<bool()>& f,
    std::chrono::milliseconds d = 3000ms)
{
  const auto end = std::chrono::steady_clock::now() + d;
  while(!f() && std::chrono::steady_clock::now() < end)
  {
    ctx.restart();
    ctx.run_for(10ms);
  }
  return f();
}

bool wait_until(const std::function<bool()>& f, std::chrono::milliseconds d = 3000ms)
{
  const auto end = std::chrono::steady_clock::now() + d;
  while(!f() && std::chrono::steady_clock::now() < end)
    std::this_thread::sleep_for(10ms);
  return f();
}

struct counter
{
  int calls{};
  void inc() { ++calls; }
};
}

TEST_CASE("resolve_sync_v4_prefers_ipv4", "[resolve]")
{
  auto r = ossia::resolve_sync_v4<asio::ip::udp>("localhost", "1234");
  REQUIRE(r);
  CHECK(r->host == "127.0.0.1");
  CHECK(r->family == asio::ip::udp::v4().family());

  auto ip = ossia::resolve_sync_v4<asio::ip::tcp>("127.0.0.1", "1234");
  REQUIRE(ip);
  CHECK(ip->host == "127.0.0.1");
  CHECK(ip->family == asio::ip::tcp::v4().family());
}

TEST_CASE("resolve_sync_v4_ipv6_literals", "[resolve]")
{
  for(std::string host : {"::1", "[::1]"})
  {
    INFO(host);
    auto r = ossia::resolve_sync_v4<asio::ip::udp>(host, "1234");
    REQUIRE(r);
    CHECK(r->host == "::1");
    CHECK(r->family == asio::ip::udp::v6().family());
  }
}

TEST_CASE("resolve_sync_v4_ipv6_zone", "[resolve]")
{
#if defined(__APPLE__)
  const std::string lo = "lo0";
#else
  const std::string lo = "lo";
#endif
  for(std::string host : {"fe80::1%" + lo, "[fe80::1%25" + lo + "]"})
  {
    INFO(host);
    auto r = ossia::resolve_sync_v4<asio::ip::udp>(host, "1234");
    REQUIRE(r);
    CHECK(r->host == "fe80::1%" + lo);
  }
}

TEST_CASE("resolved_localhost_reaches_an_ipv4_receiver", "[resolve]")
{
  asio::io_context ctx;
  asio::ip::udp::socket receiver{ctx, {asio::ip::address_v4::loopback(), 0}};
  const auto port = receiver.local_endpoint().port();

  ossia::net::udp_configuration conf;
  conf.remote = ossia::net::outbound_socket_configuration{.host = "localhost", .port = port};
  ossia::net::osc_transport_configuration t{conf};
  ossia::resolve_host_in_transport(t);
  auto& resolved = *ossia::get<ossia::net::udp_configuration>(t).remote;
  INFO(resolved.host);

  ossia::net::udp_send_socket sender{resolved, ctx};
  sender.connect();
  sender.write("ping", 4);

  receiver.non_blocking(true);
  char buf[16];
  std::size_t got = 0;
  boost::system::error_code ec;
  wait_until([&] {
    if(got == 0)
      got = receiver.receive(asio::buffer(buf), 0, ec);
    return got == 4;
  });
  CHECK(got == 4);
}

TEST_CASE("url_to_host_and_port_ipv6", "[resolve]")
{
  auto check = [](std::string_view url, std::string_view host, std::string_view port) {
    INFO(url);
    auto r = ossia::url_to_host_and_port(url);
    CHECK(r.host == host);
    CHECK(r.port == port);
  };
  check("127.0.0.1:5678", "127.0.0.1", "5678");
  check("ws://127.0.0.1:5678", "127.0.0.1", "5678");
  check("http://example.com", "example.com", "80");
  check("ws://[::1]:5678", "::1", "5678");
  check("[::1]:5678", "::1", "5678");
  check("[::1]", "::1", "80");
  check("::1", "::1", "80");
  check("ws://[fe80::1%25lo]:1234", "fe80::1%25lo", "1234");
  check("ws://[fe80::1%lo]:1234", "fe80::1%lo", "1234");
}

#if defined(OSSIA_PROTOCOL_OSCQUERY)
TEST_CASE("asio_to_ip_ipv6", "[resolve]")
{
  CHECK(ossia::oscquery_asio::asio_to_ip("ws://127.0.0.1:5678") == "127.0.0.1");
  CHECK(ossia::oscquery_asio::asio_to_ip("127.0.0.1") == "127.0.0.1");
  CHECK(ossia::oscquery_asio::asio_to_ip("ws://[::1]:5678") == "::1");
  CHECK(ossia::oscquery_asio::asio_to_ip("[::1]:5678") == "::1");
  CHECK(ossia::oscquery_asio::asio_to_ip("::1") == "::1");
  CHECK(ossia::oscquery_asio::asio_to_ip("fe80::1%lo") == "fe80::1%lo");
}
#endif

TEST_CASE("udp_dual_stack_receiver", "[ipv6]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");

  asio::io_context ctx;
  ossia::net::udp_receive_socket r{{.bind = "::", .port = 0}, ctx};
  r.open();
  const auto port = r.m_socket.local_endpoint().port();
  std::vector<std::string> received;
  r.receive([&](const char* msg, std::size_t sz) { received.emplace_back(msg, sz); });

  ossia::net::udp_send_socket v6{{.host = "::1", .port = port}, ctx};
  v6.connect();
  v6.write("six", 3);
  REQUIRE(pump_until(ctx, [&] { return received.size() == 1; }));

  ossia::net::udp_send_socket v4{{.host = "127.0.0.1", .port = port}, ctx};
  v4.connect();
  v4.write("four", 4);
  REQUIRE(pump_until(ctx, [&] { return received.size() == 2; }));
  CHECK(received[0] == "six");
  CHECK(received[1] == "four");

  r.close();
  v4.close();
  v6.close();
  ctx.restart();
  ctx.run_for(50ms);
}

TEST_CASE("udp_ipv6_multicast_group_parses", "[ipv6]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");

  asio::io_context ctx;
  ossia::net::udp_receive_socket r{
      {.bind = "::", .port = 0, .multicast_group = "ff02::1:4242"}, ctx};
  try
  {
    r.open();
  }
  catch(const boost::system::system_error& e)
  {
    INFO(e.what());
    CHECK(e.code() != asio::error::invalid_argument);
    CHECK(e.code() != asio::error::address_family_not_supported);
  }
}

TEST_CASE("tcp_client_retries_after_a_refused_connect", "[tcp]")
{
  asio::io_context ctx;
  const auto port = free_tcp_port();
  ossia::net::tcp_client cli{{.host = "127.0.0.1", .port = port}, ctx};
  counter failed, opened;
  cli.on_fail.connect<&counter::inc>(failed);
  cli.on_open.connect<&counter::inc>(opened);

  cli.connect();
  REQUIRE(pump_until(ctx, [&] { return failed.calls == 1; }));
  CHECK(!cli.connected());

  asio::ip::tcp::acceptor acceptor{ctx, {asio::ip::address_v4::loopback(), port}};
  cli.connect();
  CHECK(pump_until(ctx, [&] { return cli.connected(); }));
  CHECK(opened.calls == 1);
  CHECK(failed.calls == 1);

  cli.close();
  pump_until(ctx, [&] { return !cli.connected(); }, 500ms);
  CHECK(!cli.connected());

  cli.connect();
  CHECK(pump_until(ctx, [&] { return opened.calls == 2; }));
  CHECK(cli.connected());
  CHECK(failed.calls == 1);
}

TEST_CASE("tcp_ipv6_listen_and_connect", "[ipv6][tcp]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");

  asio::io_context ctx;
  const auto port = free_port<asio::ip::tcp>({asio::ip::address_v6::loopback(), 0});
  ossia::net::tcp_server srv{{.bind = "::", .port = port}, ctx};

  for(std::string host : {"::1", "127.0.0.1"})
  {
    INFO(host);
    std::optional<asio::ip::tcp::endpoint> peer;
    srv.m_acceptor.async_accept([&](boost::system::error_code ec, asio::ip::tcp::socket s) {
      if(!ec)
        peer = s.remote_endpoint();
    });
    ossia::net::tcp_client cli{{.host = host, .port = port}, ctx};
    cli.connect();
    REQUIRE(pump_until(ctx, [&] { return cli.connected() && peer; }));
    cli.close();
    ctx.restart();
    ctx.run_for(20ms);
  }
}

#if defined(OSSIA_PROTOCOL_OSC)
TEST_CASE("osc_udp_over_ipv6", "[ipv6][osc]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");

  using conf = ossia::net::osc_protocol_configuration;
  using udp = ossia::net::udp_configuration;
  auto ctx = std::make_shared<ossia::net::network_context>();
  const auto pa = free_port<asio::ip::udp>({asio::ip::address_v6::loopback(), 0});
  const auto pb = free_port<asio::ip::udp>({asio::ip::address_v6::loopback(), 0});

  ossia::net::generic_device a{
      ossia::net::make_osc_protocol(
          ctx, {conf::MIRROR, conf::OSC1_1, conf::SLIP, conf::NEVER_BUNDLE,
                udp{{ossia::net::inbound_socket_configuration{"::", pa},
                     ossia::net::outbound_socket_configuration{"::1", pb}}}}),
      "a"};
  ossia::net::generic_device b{
      ossia::net::make_osc_protocol(
          ctx, {conf::MIRROR, conf::OSC1_1, conf::SLIP, conf::NEVER_BUNDLE,
                udp{{ossia::net::inbound_socket_configuration{"::", pb},
                     ossia::net::outbound_socket_configuration{"127.0.0.1", pa}}}}),
      "b"};

  ossia::value at_a, at_b;
  auto on_a = [&](const std::string&, const ossia::value& v) { at_a = v; };
  auto on_b = [&](const std::string&, const ossia::value& v) { at_b = v; };
  a.on_unhandled_message.connect<decltype(on_a)>(on_a);
  b.on_unhandled_message.connect<decltype(on_b)>(on_b);

  a.get_protocol().push_raw({"/to_b", ossia::value{6}});
  b.get_protocol().push_raw({"/to_a", ossia::value{4}});
  CHECK(pump_until(ctx->context, [&] { return at_a == ossia::value{4}; }));
  CHECK(pump_until(ctx->context, [&] { return at_b == ossia::value{6}; }));
}

TEST_CASE("osc_tcp_over_ipv6", "[ipv6][osc]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");

  using conf = ossia::net::osc_protocol_configuration;
  auto ctx = std::make_shared<ossia::net::network_context>();
  const auto port = free_port<asio::ip::tcp>({asio::ip::address_v6::loopback(), 0});

  ossia::net::generic_device server{
      ossia::net::make_osc_protocol(
          ctx, {conf::HOST, conf::OSC1_1, conf::SLIP, conf::NEVER_BUNDLE,
                ossia::net::tcp_server_configuration{{"::", port}}}),
      "server"};
  ossia::net::generic_device client{
      ossia::net::make_osc_protocol(
          ctx, {conf::MIRROR, conf::OSC1_1, conf::SLIP, conf::NEVER_BUNDLE,
                ossia::net::tcp_client_configuration{{"::1", port}}}),
      "client"};
  REQUIRE(pump_until(ctx->context, [&] { return client.get_protocol().connected(); }));
  ctx->context.restart();
  ctx->context.run_for(50ms);

  ossia::value at_server;
  auto on_server = [&](const std::string&, const ossia::value& v) { at_server = v; };
  server.on_unhandled_message.connect<decltype(on_server)>(on_server);
  client.get_protocol().push_raw({"/to_server", ossia::value{66}});
  CHECK(pump_until(ctx->context, [&] { return at_server == ossia::value{66}; }));
}
#endif

#if defined(OSSIA_PROTOCOL_OSCQUERY)
TEST_CASE("oscquery_asio_mirror_over_ipv6", "[ipv6][oscquery]")
{
  if(!has_ipv6_loopback())
    SKIP("no IPv6 loopback");

  const auto osc_port = free_udp_port();
  const auto ws_port = free_tcp_port();
  auto server_ctx = std::make_shared<ossia::net::network_context>();
  auto server_proto
      = new ossia::oscquery_asio::oscquery_server_protocol{server_ctx, osc_port, ws_port};
  auto server = std::make_unique<ossia::net::generic_device>(
      std::unique_ptr<ossia::net::protocol_base>(server_proto), "server");
  auto& node = ossia::net::create_node(server->get_root_node(), "/f");
  auto param = node.create_parameter(ossia::val_type::FLOAT);
  param->push_value(0.25f);
  std::thread server_thread{[c = server_ctx] { c->run(); }};
  struct stop_server
  {
    std::shared_ptr<ossia::net::network_context>& ctx;
    std::thread& thread;
    std::unique_ptr<ossia::net::generic_device>& dev;
    ~stop_server()
    {
      ctx->context.stop();
      thread.join();
      dev.reset();
    }
  } stop{server_ctx, server_thread, server};

  for(std::string url : {"http://[::1]:", "ws://[::1]:"})
  {
    url += std::to_string(ws_port);
    INFO(url);
    auto ctx = std::make_shared<ossia::net::network_context>();
    auto mirror_proto = new ossia::oscquery_asio::oscquery_mirror_asio_protocol{ctx, url, 0};
    ossia::net::generic_device mirror{
        std::unique_ptr<ossia::net::protocol_base>(mirror_proto), "mirror"};

    REQUIRE(mirror_proto->update(mirror.get_root_node()));
    auto mirrored = ossia::net::find_node(mirror.get_root_node(), "/f");
    REQUIRE(mirrored);
    REQUIRE(mirrored->get_parameter());
    REQUIRE(pump_until(ctx->context, [&] { return mirror_proto->osc_connected(); }));

    const float sent = url.starts_with("ws") ? 0.75f : 0.5f;
    mirrored->get_parameter()->push_value(sent);
    CHECK(wait_until([&] {
      ctx->context.restart();
      ctx->context.poll();
      return param->value() == ossia::value{sent};
    }));
  }
}
#endif
