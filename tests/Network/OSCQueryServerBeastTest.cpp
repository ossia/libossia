#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/local/local.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include <boost/asio/ip/udp.hpp>
#include <boost/asio/ip/v6_only.hpp>

#include "BeastServerTestUtils.hpp"
#include "include_catch.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#if defined(__linux__)
#include <pthread.h>
#endif

using namespace beast_test;
using namespace ossia::net;
using asio_server = ossia::oscquery_asio::oscquery_server_protocol;
using legacy_server = ossia::oscquery::oscquery_server_protocol;

namespace
{
struct signal_log
{
  std::mutex mutex;
  std::vector<std::string> connected, disconnected;
  std::atomic_bool gone{};
  std::atomic_int after_gone{};
  void on_connected(const std::string& s)
  {
    if(gone)
      after_gone++;
    std::lock_guard l{mutex};
    connected.push_back(s);
  }
  void on_disconnected(const std::string& s)
  {
    if(gone)
      after_gone++;
    std::lock_guard l{mutex};
    disconnected.push_back(s);
  }
  std::size_t count_disconnected()
  {
    std::lock_guard l{mutex};
    return disconnected.size();
  }
};

template <typename Proto>
void connect_signals(Proto& p, signal_log& log)
{
  p.onClientConnected.template connect<&signal_log::on_connected>(log);
  p.onClientDisconnected.template connect<&signal_log::on_disconnected>(log);
}

const std::string osc_val_42{"/val\0\0\0\0,i\0\0\0\0\0*", 16};
}

TEST_CASE("oscquery_legacy_server_destroyed_with_idle_tcp_client", "[oscquery][lifetime]")
{
  const auto ws_port = free_port();
  auto dev = std::make_shared<generic_device>(
      std::make_unique<legacy_server>(0, ws_port), "dev");

  boost::asio::io_context io;
  tcp::socket idle{io};
  idle.connect({boost::asio::ip::make_address("127.0.0.1"), ws_port});
  REQUIRE(http_exchange(ws_port, get_request("/")).status() == 200);

  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(returns_within([dev = std::move(dev)]() mutable { dev.reset(); }, 10s));
  CHECK(std::chrono::steady_clock::now() - t0 < 2s);
}

TEST_CASE("oscquery_legacy_server_destroyed_with_ws_client", "[oscquery][lifetime]")
{
  const auto ws_port = free_port();
  auto dev = std::make_shared<generic_device>(
      std::make_unique<legacy_server>(0, ws_port), "dev");

  // Connected, never reads
  ws_peer peer;
  REQUIRE(peer.connect(ws_port));

  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(returns_within([dev = std::move(dev)]() mutable { dev.reset(); }, 10s));
  CHECK(std::chrono::steady_clock::now() - t0 < 2s);
}

namespace
{
//! A legacy server device with one WebSocket client, once it is connected
struct legacy_server_with_client
{
  legacy_server_with_client()
  {
    auto p = std::make_unique<legacy_server>(0, ws_port);
    proto = p.get();
    connect_signals(*p, log);
    dev = std::make_shared<generic_device>(std::move(p), "dev");
    REQUIRE(peer.connect(ws_port));
    REQUIRE(wait_until([&] {
      std::lock_guard l{log.mutex};
      return log.connected.size() == 1;
    }));
  }

  //! The close the client reads once it reads again
  bool reads_close(boost::beast::websocket::close_code expected)
  {
    boost::beast::flat_buffer buffer;
    peer.run_op(
        [&](auto done) {
      peer.ws.async_read(buffer, [done](boost::system::error_code ec, std::size_t) {
        done(ec);
      });
    },
        3s);
    return peer.error == boost::beast::websocket::error::closed
           && peer.ws.reason().code == expected;
  }

  const uint16_t ws_port = free_port();
  signal_log log;
  legacy_server* proto{};
  std::shared_ptr<generic_device> dev;
  ws_peer peer;
};
}

TEST_CASE("oscquery_legacy_server_stops_at_once_with_a_silent_ws_client", "[oscquery][lifetime]")
{
  // Connected, never reads, so never answers the close
  legacy_server_with_client s;
  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(returns_within([dev = std::move(s.dev)]() mutable { dev.reset(); }, 10s));
  CHECK(std::chrono::steady_clock::now() - t0 < 500ms);
}

TEST_CASE("oscquery_legacy_server_destroyed_closes_its_clients", "[oscquery][lifetime]")
{
  legacy_server_with_client s;
  REQUIRE(returns_within([dev = std::move(s.dev)]() mutable { dev.reset(); }, 10s));
  CHECK(s.reads_close(boost::beast::websocket::close_code::going_away));
}

TEST_CASE("oscquery_legacy_server_stopped_closes_its_clients", "[oscquery][lifetime]")
{
  legacy_server_with_client s;
  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(returns_within([&] { s.proto->stop(); }, 10s));
  CHECK(std::chrono::steady_clock::now() - t0 < 500ms);
  CHECK(s.reads_close(boost::beast::websocket::close_code::going_away));
}

TEST_CASE("oscquery_legacy_server_created_and_destroyed_at_once", "[oscquery][lifetime]")
{
  for(int i = 0; i < 200; i++)
  {
    generic_device dev{std::make_unique<legacy_server>(0, 0), "dev"};
  }
  SUCCEED();
}

TEST_CASE("oscquery_asio_server_destroyed_with_ws_client", "[oscquery][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  signal_log log;
  const auto ws_port = free_port();
  {
    auto proto = std::make_unique<asio_server>(ctx, 0, ws_port);
    connect_signals(*proto, log);
    generic_device dev{std::move(proto), "dev"};

    ws_peer peer;
    REQUIRE(peer.connect(ws_port));
    REQUIRE(wait_until([&] {
      std::lock_guard l{log.mutex};
      return log.connected.size() == 1;
    }));

    ws_peer pending;
    REQUIRE(pending.connect(ws_port));
  }
  log.gone = true;
  CHECK(runner.responsive());
  CHECK(runner.escaped == 0);
  CHECK(log.after_gone == 0);
}

TEST_CASE("oscquery_asio_server_client_idle_timeout_drops_a_silent_client", "[oscquery][limits]")
{
  // The client reads nothing, so it answers no ping
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  signal_log log;
  const auto ws_port = free_port();
  auto proto = std::make_unique<asio_server>(ctx, 0, ws_port);
  proto->set_client_idle_timeout(300ms);
  connect_signals(*proto, log);
  generic_device dev{std::move(proto), "dev"};

  ws_peer peer;
  REQUIRE(peer.connect(ws_port));
  CHECK(wait_until([&] { return log.count_disconnected() == 1; }, 3s));
}

TEST_CASE("oscquery_ws_port_in_use_is_reported", "[oscquery][listen]")
{
  auto ctx = std::make_shared<network_context>();
  const auto ws_port = free_port();

  generic_device a{std::make_unique<asio_server>(ctx, 0, ws_port), "a"};
  CHECK_THROWS(generic_device{std::make_unique<asio_server>(ctx, 0, ws_port), "b"});
  CHECK_THROWS(generic_device{std::make_unique<legacy_server>(0, ws_port), "c"});
}

TEST_CASE("oscquery_host_info_ws_ip", "[oscquery][host_info]")
{
  const auto ws_port = free_port();
  auto check = [&] {
    auto http = http_exchange(ws_port, get_request("/?HOST_INFO"));
    INFO(http.data);
    CHECK(http.body().find("\"WS_IP\":\"127.0.0.1\"") != std::string::npos);

    ws_peer peer;
    REQUIRE(peer.connect(ws_port));
    REQUIRE(peer.write("/?HOST_INFO"));
    auto ws = peer.read();
    REQUIRE(ws);
    INFO(*ws);
    CHECK(ws->find("\"WS_IP\":\"127.0.0.1\"") != std::string::npos);
  };

  SECTION("legacy")
  {
    generic_device dev{std::make_unique<legacy_server>(0, ws_port), "dev"};
    check();
  }
  SECTION("asio")
  {
    auto ctx = std::make_shared<network_context>();
    context_runner runner{ctx};
    generic_device dev{std::make_unique<asio_server>(ctx, 0, ws_port), "dev"};
    check();
  }
}

TEST_CASE("oscquery_client_signals", "[oscquery][signals]")
{
  const auto ws_port = free_port();
  signal_log log;
  auto check = [&] {
    std::string client;
    {
      ws_peer peer;
      REQUIRE(peer.connect(ws_port));
      client = "127.0.0.1:" + std::to_string(peer.local_port());
      peer.ws.close(boost::beast::websocket::close_code::normal);
    }
    REQUIRE(wait_until([&] { return log.count_disconnected() >= 1; }));
    CHECK(wait_until([&] { return log.count_disconnected() > 1; }, 200ms) == false);
    std::lock_guard l{log.mutex};
    REQUIRE(log.connected.size() == 1);
    CHECK(log.connected[0] == client);
    REQUIRE(log.disconnected.size() == 1);
    CHECK(log.disconnected[0] == client);
  };

  SECTION("legacy")
  {
    auto proto = std::make_unique<legacy_server>(0, ws_port);
    connect_signals(*proto, log);
    generic_device dev{std::move(proto), "dev"};
    check();
  }
  SECTION("asio")
  {
    auto ctx = std::make_shared<network_context>();
    context_runner runner{ctx};
    auto proto = std::make_unique<asio_server>(ctx, 0, ws_port);
    connect_signals(*proto, log);
    generic_device dev{std::move(proto), "dev"};
    check();
  }
}

TEST_CASE("oscquery_http_status", "[oscquery][http]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  const auto ws_port = free_port();
  generic_device dev{std::make_unique<asio_server>(ctx, 0, ws_port), "dev"};
  dev.create_child("foo");

  CHECK(http_exchange(ws_port, get_request("/foo")).status() == 200);
  CHECK(http_exchange(ws_port, get_request("/nope")).status() == 404);
  // LISTEN needs a WebSocket client
  CHECK(http_exchange(ws_port, get_request("/foo?LISTEN=true")).status() == 400);
}

TEST_CASE("oscquery_http_slow_reader", "[oscquery][http]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  const auto ws_port = free_port();
  generic_device dev{std::make_unique<asio_server>(ctx, 0, ws_port), "dev"};
  auto p = dev.create_child("big")->create_parameter(ossia::val_type::STRING);
  p->set_value(std::string(48 * 1024 * 1024, 'x'));

  boost::asio::io_context io;
  tcp::socket s{io};
  s.connect({boost::asio::ip::make_address("127.0.0.1"), ws_port});
  boost::asio::write(s, boost::asio::buffer(get_request("/")));

  // Once the reply has started, the rest of it waits for this peer
  std::array<char, 4096> first;
  std::size_t got = 0;
  s.async_read_some(
      boost::asio::buffer(first),
      [&](boost::system::error_code, std::size_t n) { got = n; });
  io.run_for(30s);
  REQUIRE(got > 0);
  CHECK(runner.responsive(5s));
  s.close();
}

TEST_CASE("oscquery_port_zero", "[oscquery][ports]")
{
  SECTION("legacy")
  {
    generic_device dev{std::make_unique<legacy_server>(0, 0), "dev"};
    auto& proto = static_cast<legacy_server&>(dev.get_protocol());
    const int ws_port = proto.get_ws_port();
    REQUIRE(ws_port != 0);
    REQUIRE(proto.get_osc_port() != 0);
    auto http = http_exchange(ws_port, get_request("/?HOST_INFO"));
    INFO(http.data);
    CHECK(
        http.body().find("\"WS_PORT\":" + std::to_string(ws_port)) != std::string::npos);
    CHECK(
        http.body().find("\"OSC_PORT\":" + std::to_string(proto.get_osc_port()))
        != std::string::npos);
  }

  SECTION("asio")
  {
    auto ctx = std::make_shared<network_context>();
    context_runner runner{ctx};
    generic_device dev{std::make_unique<asio_server>(ctx, 0, 0), "dev"};
    auto& proto = static_cast<asio_server&>(dev.get_protocol());
    auto param = dev.create_child("val")->create_parameter(ossia::val_type::INT);
    const int ws_port = proto.get_ws_port();
    const int osc_port = proto.get_osc_port();
    REQUIRE(ws_port != 0);
    REQUIRE(osc_port != 0);
    auto http = http_exchange(ws_port, get_request("/?HOST_INFO"));
    INFO(http.data);
    CHECK(
        http.body().find("\"WS_PORT\":" + std::to_string(ws_port)) != std::string::npos);
    CHECK(
        http.body().find("\"OSC_PORT\":" + std::to_string(osc_port))
        != std::string::npos);

    // The advertised OSC port is the one that receives
    boost::asio::io_context io;
    boost::asio::ip::udp::socket udp{io, boost::asio::ip::udp::v4()};
    udp.send_to(
        boost::asio::buffer(osc_val_42),
        {boost::asio::ip::make_address("127.0.0.1"), (uint16_t)osc_port});
    CHECK(wait_until([&] { return param->value() == ossia::value{42}; }));
  }
}

#if defined(__linux__)
TEST_CASE("oscquery_legacy_server_thread_stack", "[oscquery][thread]")
{
  // The WebSocket handlers of the threaded server run on an ossia::thread
  const auto ws_port = free_port();
  generic_device dev{std::make_unique<legacy_server>(0, ws_port), "dev"};
  auto param = dev.create_child("val")->create_parameter(ossia::val_type::INT);
  std::atomic<std::size_t> stack{};
  param->add_callback([&](const ossia::value&) {
    pthread_attr_t attr;
    if(pthread_getattr_np(pthread_self(), &attr) == 0)
    {
      std::size_t sz{};
      pthread_attr_getstacksize(&attr, &sz);
      pthread_attr_destroy(&attr);
      stack = sz;
    }
  });

  ws_peer peer;
  REQUIRE(peer.connect(ws_port));
  REQUIRE(peer.write(osc_val_42, false));
  REQUIRE(wait_until([&] { return stack != 0; }));
  CHECK(stack >= 16 * 1024 * 1024);
}
#endif

TEST_CASE("oscquery_critical_push_reaches_every_ws_client", "[oscquery][push]")
{
  const auto ws_port = free_port();
  auto check = [&](generic_device& dev) {
    auto param = dev.create_child("val")->create_parameter(ossia::val_type::INT);
    param->set_critical(true);

    ws_peer a, b;
    REQUIRE(a.connect(ws_port));
    REQUIRE(b.connect(ws_port));
    // Both are known to the server once each got an answer
    for(auto* p : {&a, &b})
    {
      REQUIRE(p->write("/?HOST_INFO"));
      REQUIRE(p->read());
    }

    param->push_value(42);
    for(auto* p : {&a, &b})
    {
      auto msg = p->read();
      REQUIRE(msg);
      CHECK(!p->ws.got_text());
      CHECK(*msg == osc_val_42);
    }
  };

  SECTION("legacy")
  {
    generic_device dev{std::make_unique<legacy_server>(0, ws_port), "dev"};
    check(dev);
  }
  SECTION("asio")
  {
    auto ctx = std::make_shared<network_context>();
    context_runner runner{ctx};
    generic_device dev{std::make_unique<asio_server>(ctx, 0, ws_port), "dev"};
    check(dev);
  }
}

TEST_CASE("oscquery_asio_listen_retry_after_port_in_use", "[oscquery][listen]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  generic_device dev{"dev"};
  auto param = dev.create_child("val")->create_parameter(ossia::val_type::INT);

  boost::asio::io_context io;
  tcp::acceptor busy{io, {tcp::v4(), 0}};
  asio_server proto{ctx, 0, busy.local_endpoint().port()};
  REQUIRE_THROWS(proto.set_device(dev));
  busy.close();
  REQUIRE_NOTHROW(proto.set_device(dev));

  auto http = http_exchange(proto.get_ws_port(), get_request("/?HOST_INFO"));
  CHECK(http.status() == 200);

  boost::asio::ip::udp::socket udp{io, boost::asio::ip::udp::v4()};
  const boost::asio::ip::udp::endpoint to{
      boost::asio::ip::make_address("127.0.0.1"), (uint16_t)proto.get_osc_port()};
  CHECK(wait_until([&] {
    udp.send_to(boost::asio::buffer(osc_val_42), to);
    return param->value() == ossia::value{42};
  }, 3s));
}

TEST_CASE(
    "oscquery_asio_parameter_callback_stops_the_server_while_osc_arrives",
    "[oscquery][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  std::atomic_bool first_call{true};
  std::atomic_bool stopped{false};
  context_runner first{ctx}, second{ctx};
  generic_device dev{std::make_unique<asio_server>(ctx, 0, 0), "dev"};
  auto& p = static_cast<asio_server&>(dev.get_protocol());
  auto param = dev.create_child("val")->create_parameter(ossia::val_type::INT);
  const auto osc_port = (uint16_t)p.get_osc_port();
  param->add_callback([&p, &first_call, &stopped, osc_port](const ossia::value&) {
    if(!first_call.exchange(false))
      return;
    boost::asio::io_context io;
    boost::asio::ip::udp::socket udp{io, boost::asio::ip::udp::v4()};
    udp.send_to(
        boost::asio::buffer(osc_val_42),
        {boost::asio::ip::make_address("127.0.0.1"), osc_port});
    std::this_thread::sleep_for(300ms);
    p.stop();
    stopped = true;
  });

  ws_peer peer;
  REQUIRE(peer.connect(p.get_ws_port()));
  REQUIRE(peer.write(osc_val_42, false));
  CHECK(wait_until([&] { return stopped.load(); }, 5s));
}

TEST_CASE("oscquery_asio_multiplex_stop_while_an_echo_waits", "[oscquery][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  std::atomic_bool in_callback{false};
  context_runner runner{ctx};
  auto mux = std::make_unique<ossia::net::multiplex_protocol>();
  auto& m = *mux;
  generic_device dev{std::move(mux), "dev"};
  dev.set_echo(true);
  auto server = std::make_unique<asio_server>(ctx, 0, 0);
  auto& srv = *server;
  m.expose_to(std::move(server));
  const auto osc_port = (uint16_t)srv.get_osc_port();
  REQUIRE(osc_port != 0);
  auto param = dev.create_child("val")->create_parameter(ossia::val_type::INT);
  param->add_callback([&](const ossia::value&) {
    in_callback = true;
    std::this_thread::sleep_for(300ms);
  });

  boost::asio::io_context io;
  boost::asio::ip::udp::socket udp{io, boost::asio::ip::udp::v4()};
  udp.send_to(
      boost::asio::buffer(osc_val_42),
      {boost::asio::ip::make_address("127.0.0.1"), osc_port});
  REQUIRE(wait_until([&] { return in_callback.load(); }, 5s));
  CHECK(returns_within([&] { m.stop(); }, 5s));
}

namespace
{
void send_val_42(uint16_t port)
{
  boost::asio::io_context io;
  boost::asio::ip::udp::socket udp{io, boost::asio::ip::udp::v4()};
  udp.send_to(
      boost::asio::buffer(osc_val_42),
      {boost::asio::ip::make_address("127.0.0.1"), port});
}
}

TEST_CASE(
    "oscquery_asio_udp_callback_stops_the_server_while_a_ws_message_waits",
    "[oscquery][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  std::atomic_bool first_call{true}, in{false}, stopped{false};
  context_runner first{ctx}, second{ctx};
  generic_device dev{std::make_unique<asio_server>(ctx, 0, 0), "dev"};
  auto& p = static_cast<asio_server&>(dev.get_protocol());
  auto param = dev.create_child("val")->create_parameter(ossia::val_type::INT);
  ws_peer peer;
  REQUIRE(peer.connect(p.get_ws_port()));
  param->add_callback([&](const ossia::value&) {
    if(!first_call.exchange(false))
      return;
    in = true;
    std::this_thread::sleep_for(300ms);
    p.stop();
    stopped = true;
  });
  send_val_42((uint16_t)p.get_osc_port());
  REQUIRE(wait_until([&] { return in.load(); }, 5s));
  REQUIRE(peer.write(osc_val_42, false));
  CHECK(wait_until([&] { return stopped.load(); }, 5s));
}

TEST_CASE(
    "oscquery_asio_destructor_waits_for_a_ws_handler_that_stopped_the_server",
    "[oscquery][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  std::atomic_bool in{false};
  auto after = std::make_shared<std::atomic_bool>(false);
  auto slow = [&in, after](const ossia::net::parameter_base&) {
    in = true;
    std::this_thread::sleep_for(300ms);
    *after = true;
  };
  context_runner runner{ctx};
  auto dev = std::make_unique<generic_device>(std::make_unique<asio_server>(ctx, 0, 0), "dev");
  auto& p = static_cast<asio_server&>(dev->get_protocol());
  auto param = dev->create_child("val")->create_parameter(ossia::val_type::INT);
  ws_peer peer;
  REQUIRE(peer.connect(p.get_ws_port()));
  param->add_callback([&p](const ossia::value&) { p.stop(); });
  dev->on_message.connect(slow);
  REQUIRE(peer.write(osc_val_42, false));
  REQUIRE(wait_until([&] { return in.load(); }, 5s));
  dev.reset();
  CHECK(after->load());
}

TEST_CASE(
    "oscquery_asio_multiplex_stopped_from_a_callback_and_another_thread",
    "[oscquery][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  std::atomic_bool in{false}, done{false};
  context_runner runner{ctx};
  auto mux = std::make_unique<ossia::net::multiplex_protocol>();
  auto& m = *mux;
  generic_device dev{std::move(mux), "dev"};
  auto server = std::make_unique<asio_server>(ctx, 0, 0);
  auto& srv = *server;
  m.expose_to(std::move(server));
  auto param = dev.create_child("val")->create_parameter(ossia::val_type::INT);
  param->add_callback([&](const ossia::value&) {
    in = true;
    std::this_thread::sleep_for(300ms);
    m.stop();
    done = true;
  });
  send_val_42((uint16_t)srv.get_osc_port());
  REQUIRE(wait_until([&] { return in.load(); }, 5s));
  CHECK(returns_within([&] { m.stop(); }, 5s));
  CHECK(wait_until([&] { return done.load(); }, 5s));
}

TEST_CASE(
    "oscquery_asio_on_message_stops_the_server_while_another_client_waits",
    "[oscquery][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  std::atomic_bool first_message{true}, in{false}, done{false};
  asio_server* server{};
  auto on_message = [&](const ossia::net::parameter_base&) {
    if(!first_message.exchange(false))
      return;
    in = true;
    std::this_thread::sleep_for(300ms);
    server->stop();
    done = true;
  };
  context_runner first{ctx}, second{ctx};
  generic_device dev{std::make_unique<asio_server>(ctx, 0, 0), "dev"};
  auto& p = static_cast<asio_server&>(dev.get_protocol());
  server = &p;
  dev.create_child("val")->create_parameter(ossia::val_type::INT);
  dev.on_message.connect(on_message);

  ws_peer a, b;
  REQUIRE(a.connect(p.get_ws_port()));
  REQUIRE(b.connect(p.get_ws_port()));
  REQUIRE(a.write(osc_val_42, false));
  REQUIRE(wait_until([&] { return in.load(); }, 5s));
  REQUIRE(b.write(osc_val_42, false));
  CHECK(wait_until([&] { return done.load(); }, 5s));
}

TEST_CASE("oscquery_asio_osc_port_is_free_after_the_server_is_destroyed", "[oscquery][lifetime]")
{
  auto ctx = std::make_shared<network_context>();
  uint16_t port{};
  {
    generic_device dev{std::make_unique<asio_server>(ctx, 0, 0), "dev"};
    port = (uint16_t)static_cast<asio_server&>(dev.get_protocol()).get_osc_port();
  }
  REQUIRE(port != 0);

  boost::asio::io_context io;
  boost::asio::ip::udp::socket udp{io};
  boost::system::error_code ec;
  udp.open(boost::asio::ip::udp::v6(), ec);
  REQUIRE(!ec);
  udp.set_option(boost::asio::ip::v6_only(false), ec);
  udp.bind({boost::asio::ip::address_v6::any(), port}, ec);
  CHECK(!ec);
}

TEST_CASE("oscquery_asio_parameter_callback_stops_the_server", "[oscquery][lifetime]")
{
  auto calls = std::make_shared<std::atomic_int>(0);
  CHECK(returns_within([calls] {
    auto ctx = std::make_shared<network_context>();
    generic_device dev{std::make_unique<asio_server>(ctx, 0, 0), "dev"};
    auto& p = static_cast<asio_server&>(dev.get_protocol());
    auto param = dev.create_child("val")->create_parameter(ossia::val_type::INT);
    param->add_callback([&](const ossia::value&) {
      ++*calls;
      p.stop();
      ++*calls;
    });
    boost::asio::io_context io;
    boost::asio::ip::udp::socket udp{io, boost::asio::ip::udp::v4()};
    udp.send_to(
        boost::asio::buffer(osc_val_42),
        {boost::asio::ip::make_address("127.0.0.1"), (uint16_t)p.get_osc_port()});
    const auto end = std::chrono::steady_clock::now() + 3s;
    while(calls->load() < 2 && std::chrono::steady_clock::now() < end)
      ctx->context.run_for(10ms);
  }, 5s));
  CHECK(calls->load() == 2);
}
