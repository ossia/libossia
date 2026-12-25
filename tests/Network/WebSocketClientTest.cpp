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
#include <vector>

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

struct callback_in_flight
{
  std::atomic_bool entered{false};
  std::atomic_bool release{false};
  std::atomic_bool finished{false};
  std::atomic_int calls{0};

  void run()
  {
    if(calls++ > 0)
      return;
    entered = true;
    wait_until([this] { return release.load(); });
    std::this_thread::sleep_for(100ms);
    finished = true;
  }
};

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

TEST_CASE("ws client: stopped before the handshake, it never opens", "[ws][client]")
{
  ws_test_peer peer;
  boost::asio::io_context ctx;
  websocket_client_beast client{ctx, counting_handler(std::make_shared<std::atomic_int>())};
  signal_counter sig;
  sig.watch(client);

  client.connect(url(peer.port()));
  client.stop();
  pump_for(ctx, 300ms);

  CHECK(peer.handshakes == 0);
  CHECK(sig.open == 0);
  CHECK_FALSE(client.connected());
}

TEST_CASE("ws client: stop() is final", "[ws][client]")
{
  ws_test_peer peer;
  boost::asio::io_context ctx;
  websocket_client_beast client{ctx, counting_handler(std::make_shared<std::atomic_int>())};
  signal_counter sig;
  sig.watch(client);

  client.stop();
  client.connect(url(peer.port()));
  pump_for(ctx, 300ms);

  CHECK(peer.accepted == 0);
  CHECK(sig.open == 0);
  CHECK_FALSE(client.connected());
}

TEST_CASE(
    "ws client: destroyed while connected on a running context, nothing is called "
    "afterwards",
    "[ws][client][lifetime]")
{
  ws_test_peer peer;
  context_thread net;
  auto received = std::make_shared<std::atomic_int>(0);

  for(int iteration = 0; iteration < 20; iteration++)
  {
    auto client = std::make_unique<websocket_client_beast>(net.ctx, counting_handler(received));
    signal_counter sig;
    sig.watch(*client);
    client->connect(url(peer.port()));
    REQUIRE(wait_until([&] { return sig.open == 1; }));

    const int before = *received;
    for(int i = 0; i < 50; i++)
      peer.send(i % 2, std::string(64, 'x'));
    REQUIRE(wait_until([&] { return *received > before; }));

    client.reset();
    const int after_destroy = *received;
    const int closes = sig.close;
    peer.send(true, "late");
    if(iteration % 2)
      peer.close_all();
    else
      peer.drop_all();
    std::this_thread::sleep_for(20ms);
    CHECK(*received == after_destroy);
    CHECK(sig.close == closes);
  }
}

TEST_CASE("ws client: destroyed while a message callback runs", "[ws][client][lifetime]")
{
  ws_test_peer peer;
  context_thread net;
  {
    auto cb = std::make_shared<callback_in_flight>();
    auto client = std::make_unique<websocket_client_beast>(
        net.ctx,
        ws_client_message_handler{
            [cb](const ws_connection_handle&, ws_opcode, std::string&) { cb->run(); }});
    signal_counter sig;
    sig.watch(*client);
    client->connect(url(peer.port()));
    REQUIRE(wait_until([&] { return sig.open == 1; }));
    peer.send(true, "first");
    peer.send(true, "second");
    REQUIRE(wait_until([&] { return cb->entered.load(); }));

    cb->release = true;
    client.reset();
    CHECK(cb->finished);
    std::this_thread::sleep_for(50ms);
    CHECK(cb->calls == 1);
  }
}

TEST_CASE("ws client: destroyed while connecting", "[ws][client][lifetime]")
{
  ws_test_peer peer{ws_test_peer::mode::silent};
  boost::asio::io_context ctx;
  auto received = std::make_shared<std::atomic_int>(0);
  signal_counter sig;
  {
    auto client = std::make_unique<websocket_client_beast>(ctx, counting_handler(received));
    sig.watch(*client);
    client->connect(url(peer.port()));
    REQUIRE(pump_until(ctx, [&] { return peer.accepted == 1; }));
  }
  peer.drop_all();
  pump_for(ctx, 200ms);
  CHECK(sig.fail == 0);
  CHECK(sig.close == 0);
  CHECK(*received == 0);
}

TEST_CASE(
    "ws client: destroyed while its failure is being reported", "[ws][client][lifetime]")
{
  context_thread net;
  boost::asio::ip::tcp::acceptor closed{
      net.ctx, {boost::asio::ip::address_v4::loopback(), 0}};
  const auto port = closed.local_endpoint().port();
  closed.close();

  struct slot
  {
    callback_in_flight* cb;
    void on_fail() { cb->run(); }
  };
  callback_in_flight cb;
  slot s{&cb};
  auto client = std::make_unique<websocket_client_beast>(net.ctx);
  client->on_fail.connect<&slot::on_fail>(s);
  client->connect(url(port));
  REQUIRE(wait_until([&] { return cb.entered.load(); }));

  cb.release = true;
  client.reset();
  CHECK(cb.finished);
}

TEST_CASE("ws client: a close from the server is reported once", "[ws][client]")
{
  ws_test_peer peer;
  boost::asio::io_context ctx;
  websocket_client_beast client{ctx, counting_handler(std::make_shared<std::atomic_int>())};
  signal_counter sig;
  sig.watch(client);

  client.connect(url(peer.port()));
  REQUIRE(pump_until(ctx, [&] { return sig.open == 1; }));
  peer.close_all();
  REQUIRE(pump_until(ctx, [&] { return sig.close >= 1; }));
  pump_for(ctx, 100ms);
  client.stop();
  pump_for(ctx, 100ms);
  CHECK(sig.close == 1);
  CHECK(sig.fail == 0);
  CHECK_FALSE(client.connected());
}

TEST_CASE("ws client: stop() closes with a close frame", "[ws][client]")
{
  ws_test_peer peer;
  boost::asio::io_context ctx;
  websocket_client_beast client{ctx, counting_handler(std::make_shared<std::atomic_int>())};
  signal_counter sig;
  sig.watch(client);

  client.connect(url(peer.port()));
  REQUIRE(pump_until(ctx, [&] { return sig.open == 1; }));
  client.send_message(std::string("last words"));
  client.stop();
  REQUIRE(pump_until(
      ctx, [&] { return peer.closed_by_client_frame + peer.closed_without_frame > 0; }));
  CHECK(peer.closed_by_client_frame == 1);
  CHECK(peer.messages() == std::vector<std::string>{"last words"});
  CHECK(sig.close == 0);
}

TEST_CASE("ws client: a connection refused is one failure", "[ws][client]")
{
  uint16_t port{};
  {
    boost::asio::io_context io;
    boost::asio::ip::tcp::acceptor a{io, {boost::asio::ip::address_v4::loopback(), 0}};
    port = a.local_endpoint().port();
  }
  boost::asio::io_context ctx;
  websocket_client_beast client{ctx, counting_handler(std::make_shared<std::atomic_int>())};
  signal_counter sig;
  sig.watch(client);
  client.connect(url(port));
  REQUIRE(pump_until(ctx, [&] { return sig.fail >= 1; }));
  pump_for(ctx, 100ms);
  CHECK(sig.fail == 1);
  CHECK(sig.open == 0);
  CHECK(sig.close == 0);
}

TEST_CASE("ws client: a 20 MB message is received", "[ws][client][limits]")
{
  ws_test_peer peer;
  boost::asio::io_context ctx;
  std::size_t size{};
  websocket_client_beast client{
      ctx, ws_client_message_handler{
               [&](const ws_connection_handle&, ws_opcode, std::string& s) {
    size = s.size();
  }}};
  signal_counter sig;
  sig.watch(client);
  client.connect(url(peer.port()));
  REQUIRE(pump_until(ctx, [&] { return sig.open == 1; }));
  peer.send(true, std::string(20'000'000, 'a'));
  REQUIRE(pump_until(ctx, [&] { return size > 0 || sig.close > 0; }, 15000ms));
  CHECK(size == 20'000'000);
  CHECK(sig.close == 0);
}

TEST_CASE("ws client: a server that never answers the handshake fails in time", "[ws][client][limits]")
{
  ws_test_peer peer{ws_test_peer::mode::silent};
  boost::asio::io_context ctx;
  websocket_client_beast client{ctx, counting_handler(std::make_shared<std::atomic_int>())};
  client.set_connect_timeout(200ms);
  signal_counter sig;
  sig.watch(client);
  const auto t0 = std::chrono::steady_clock::now();
  client.connect(url(peer.port()));
  REQUIRE(pump_until(ctx, [&] { return sig.fail >= 1; }, 3000ms));
  CHECK(std::chrono::steady_clock::now() - t0 >= 200ms);
  CHECK(peer.accepted == 1);
  CHECK(sig.open == 0);
}

TEST_CASE("ws client: a message over the limit closes the connection", "[ws][client][limits]")
{
  ws_test_peer peer;
  boost::asio::io_context ctx;
  auto received = std::make_shared<std::atomic_int>(0);
  websocket_client_beast client{ctx, counting_handler(received)};
  client.set_read_message_max(1000);
  signal_counter sig;
  sig.watch(client);
  client.connect(url(peer.port()));
  REQUIRE(pump_until(ctx, [&] { return sig.open == 1; }));
  peer.send(true, std::string(999, 'a'));
  peer.send(true, std::string(2000, 'a'));
  REQUIRE(pump_until(ctx, [&] { return sig.close == 1; }));
  CHECK(*received == 1);
}

TEST_CASE("ws client: the Host header of an IPv6 literal is bracketed", "[ws][client][uri]")
{
  std::unique_ptr<ws_test_peer> peer;
  try
  {
    peer = std::make_unique<ws_test_peer>(ws_test_peer::mode::websocket, true);
  }
  catch(...)
  {
    SKIP("no IPv6 loopback");
  }
  boost::asio::io_context ctx;
  websocket_client_beast client{ctx, counting_handler(std::make_shared<std::atomic_int>())};
  signal_counter sig;
  sig.watch(client);
  client.connect("ws://[::1]:" + std::to_string(peer->port()) + "/");
  REQUIRE(pump_until(ctx, [&] { return sig.open == 1 || sig.fail == 1; }));
  CHECK(sig.open == 1);
  CHECK(peer->host_header() == "[::1]:" + std::to_string(peer->port()));
}

TEST_CASE("ws client: secure schemes fail closed", "[ws][client][tls]")
{
  for(std::string_view scheme : {"wss", "https", "WSS"})
  {
    CAPTURE(scheme);
    ws_test_peer peer{ws_test_peer::mode::silent};
    boost::asio::io_context ctx;
    auto client
        = make_websocket_client(ctx, counting_handler(std::make_shared<std::atomic_int>()));
    signal_counter sig;
    sig.watch(*client);
    client->connect(url(peer.port(), scheme));
    CHECK(sig.fail == 0);
    CHECK(pump_until(ctx, [&] { return sig.fail >= 1; }, 1000ms));
    pump_for(ctx, 100ms);
    CHECK(sig.fail == 1);
    CHECK(sig.open == 0);
    CHECK(peer.accepted == 0);
  }
}

namespace
{
struct recording_client
{
  explicit recording_client(boost::asio::io_context& ctx)
      : client{
            ctx, ws_client_message_handler{
                     [this](const ws_connection_handle&, ws_opcode, std::string& m) {
                       received.push_back(m);
                     }}}
  {
    sig.watch(client);
  }
  std::vector<std::string> received;
  websocket_client_beast client;
  signal_counter sig;
};
}

TEST_CASE("ws client: reconnect during the handshake", "[ws][client][reconnect]")
{
  ws_test_peer stalled{ws_test_peer::mode::silent};
  ws_test_peer peer;
  boost::asio::io_context ctx;
  recording_client c{ctx};

  c.client.connect(url(stalled.port()));
  REQUIRE(pump_until(ctx, [&] { return stalled.accepted == 1; }));
  c.client.connect(url(peer.port()));
  REQUIRE(pump_until(ctx, [&] { return c.sig.open == 1; }));
  c.client.send_message(std::string("after"));
  REQUIRE(pump_until(ctx, [&] { return peer.messages().size() == 1; }));
  stalled.drop_all();
  pump_for(ctx, 50ms);

  CHECK(peer.messages() == std::vector<std::string>{"after"});
  CHECK(peer.handshakes == 1);
  CHECK(c.sig.open == 1);
  CHECK(c.sig.fail == 0);
  CHECK(c.sig.close == 0);
  CHECK(c.client.connected());
}

TEST_CASE("ws client: reconnect while a read is pending", "[ws][client][reconnect]")
{
  ws_test_peer first;
  ws_test_peer second;
  boost::asio::io_context ctx;
  recording_client c{ctx};

  c.client.connect(url(first.port()));
  REQUIRE(pump_until(ctx, [&] { return c.sig.open == 1; }));
  first.send(true, "from first");
  REQUIRE(pump_until(ctx, [&] { return c.received.size() == 1; }));

  c.client.connect(url(second.port()));
  REQUIRE(pump_until(ctx, [&] { return c.sig.open == 2; }));
  first.send(true, "late from first");
  second.send(true, "from second");
  REQUIRE(pump_until(ctx, [&] { return c.received.size() >= 2; }));
  pump_for(ctx, 50ms);

  CHECK(c.received == std::vector<std::string>{"from first", "from second"});
  CHECK(c.sig.close == 0);
  CHECK(c.sig.fail == 0);
}

TEST_CASE("ws client: a server that does not read is left once 64 MiB wait for it", "[ws][client]")
{
  ws_test_peer deaf{ws_test_peer::mode::deaf};
  boost::asio::io_context ctx;
  recording_client c{ctx};

  c.client.connect(url(deaf.port()));
  REQUIRE(pump_until(ctx, [&] { return c.sig.open == 1; }));
  const std::string chunk(1024 * 1024, 'x');
  for(int i = 0; i < 80 && c.client.connected(); i++)
  {
    c.client.send_binary_message(chunk);
    pump_for(ctx, 1ms);
  }
  CHECK(pump_until(ctx, [&] { return c.sig.close + c.sig.fail >= 1; }));
  CHECK(!c.client.connected());
}

TEST_CASE("ws client: reconnect while a write is in flight", "[ws][client][reconnect]")
{
  ws_test_peer deaf{ws_test_peer::mode::deaf};
  ws_test_peer peer;
  boost::asio::io_context ctx;
  recording_client c{ctx};

  c.client.connect(url(deaf.port()));
  REQUIRE(pump_until(ctx, [&] { return c.sig.open == 1; }));
  c.client.send_message(std::string(32 * 1024 * 1024, 'x'));
  c.client.send_message(std::string("queued behind"));
  pump_for(ctx, 100ms);

  c.client.connect(url(peer.port()));
  REQUIRE(pump_until(ctx, [&] { return c.sig.open == 2; }));
  c.client.send_message(std::string("after"));
  REQUIRE(pump_until(ctx, [&] { return peer.messages().size() == 1; }));
  pump_for(ctx, 50ms);

  CHECK(peer.messages() == std::vector<std::string>{"after"});
  CHECK(c.sig.close == 0);
  CHECK(c.sig.fail == 0);
}

TEST_CASE(
    "ws client: a send that a reconnection overtakes does not reach the next peer",
    "[ws][client][reconnect]")
{
  const std::string big(24 * 1024 * 1024, 'a');
  int stale = 0;
  for(int i = 0; i < 10; i++)
  {
    ws_test_peer first;
    ws_test_peer second;
    context_thread t;
    websocket_client_beast c{t.ctx, ws_client_message_handler{}};
    signal_counter sig;
    sig.watch(c);

    c.connect(url(first.port()));
    REQUIRE(wait_until([&] { return sig.open == 1; }));

    std::atomic_bool sending{false};
    std::thread producer{[&] {
      sending = true;
      c.send_message(big);
    }};
    while(!sending)
      ;
    c.connect(url(second.port()));
    const bool reopened = wait_until([&] { return sig.open == 2; });
    producer.join();
    REQUIRE(reopened);

    c.send_message(std::string("after"));
    REQUIRE(wait_until([&] {
      auto m = second.messages();
      return !m.empty() && m.back() == "after";
    }));
    for(auto& m : second.messages())
      stale += m.size() == big.size();
  }
  CHECK(stale == 0);
}

TEST_CASE(
    "ws client: the peer drops while a write is in flight", "[ws][client][reconnect]")
{
  ws_test_peer deaf{ws_test_peer::mode::deaf};
  ws_test_peer peer;
  boost::asio::io_context ctx;
  recording_client c{ctx};

  c.client.connect(url(deaf.port()));
  REQUIRE(pump_until(ctx, [&] { return c.sig.open == 1; }));
  c.client.send_message(std::string(32 * 1024 * 1024, 'x'));
  c.client.send_message(std::string("queued behind"));
  pump_for(ctx, 100ms);

  deaf.drop_all();
  REQUIRE(pump_until(ctx, [&] { return c.sig.close == 1; }));
  CHECK_FALSE(c.client.connected());
  pump_for(ctx, 100ms);
  CHECK(c.sig.close == 1);

  c.client.connect(url(peer.port()));
  REQUIRE(pump_until(ctx, [&] { return c.sig.open == 2; }));
  c.client.send_message(std::string("after"));
  REQUIRE(pump_until(ctx, [&] { return peer.messages().size() == 1; }));
  CHECK(peer.messages() == std::vector<std::string>{"after"});
}

TEST_CASE("ws simple client: open, close and failure reach its signals", "[ws][simple]")
{
  SECTION("open then close by the server")
  {
    ws_test_peer peer;
    boost::asio::io_context ctx;
    websocket_simple_client_beast client{{.url = url(peer.port())}, ctx};
    signal_counter sig;
    sig.watch(client);
    client.connect();
    client.receive([](const unsigned char*, std::size_t) {});
    REQUIRE(pump_until(ctx, [&] { return sig.open == 1; }));
    CHECK(client.connected());
    peer.close_all();
    REQUIRE(pump_until(ctx, [&] { return sig.close == 1; }));
    CHECK(sig.fail == 0);
  }
  SECTION("failure")
  {
    uint16_t port{};
    {
      boost::asio::io_context io;
      boost::asio::ip::tcp::acceptor a{io, {boost::asio::ip::address_v4::loopback(), 0}};
      port = a.local_endpoint().port();
    }
    boost::asio::io_context ctx;
    websocket_simple_client_beast client{{.url = url(port)}, ctx};
    signal_counter sig;
    sig.watch(client);
    client.connect();
    client.receive([](const unsigned char*, std::size_t) {});
    REQUIRE(pump_until(ctx, [&] { return sig.fail == 1; }));
    CHECK(sig.open == 0);
  }
  SECTION("close() while connecting")
  {
    ws_test_peer peer{ws_test_peer::mode::silent};
    boost::asio::io_context ctx;
    websocket_simple_client_beast client{{.url = url(peer.port())}, ctx};
    signal_counter sig;
    sig.watch(client);
    client.connect();
    client.receive([](const unsigned char*, std::size_t) {});
    REQUIRE(pump_until(ctx, [&] { return peer.accepted == 1; }));
    client.close();
    pump_for(ctx, 100ms);
    peer.drop_all();
    pump_for(ctx, 100ms);
    CHECK(sig.open == 0);
    CHECK_FALSE(client.connected());
  }
}

TEST_CASE("ws simple client: secure schemes fail closed", "[ws][simple][tls]")
{
  for(std::string_view scheme : {"wss", "https"})
  {
    CAPTURE(scheme);
    ws_test_peer peer{ws_test_peer::mode::silent};
    boost::asio::io_context ctx;
    websocket_simple_client_beast client{{.url = url(peer.port(), scheme)}, ctx};
    signal_counter sig;
    sig.watch(client);
    client.connect();
    client.receive([](const unsigned char*, std::size_t) {});
    CHECK(pump_until(ctx, [&] { return sig.fail >= 1; }, 1000ms));
    CHECK(sig.fail == 1);
    CHECK(peer.accepted == 0);
  }
}

TEST_CASE("OSC over WebSocket client protocol: on_connection_open", "[ws][simple][osc]")
{
  using conf = ossia::net::osc_protocol_configuration;
  ws_test_peer peer;
  auto ctx = std::make_shared<network_context>();
  auto proto = ossia::net::make_osc_protocol(
      ctx, {conf::MIRROR, conf::OSC1_1, conf::SIZE_PREFIX, conf::NEVER_BUNDLE,
            ossia::net::ws_client_configuration{url(peer.port())}});
  std::atomic_int opened{0};
  struct obs
  {
    std::atomic_int& n;
    void inc() { n++; }
  } o{opened};
  proto->on_connection_open.connect<&obs::inc>(o);
  ossia::net::generic_device client{std::move(proto), "b"};
  REQUIRE(pump_until(ctx->context, [&] { return opened == 1; }));
}

TEST_CASE("header-only client: Host header and lifetime", "[ws][header]")
{
  SECTION("the Host header carries a non-default port")
  {
    ws_test_peer peer;
    boost::asio::io_context ctx;
    websocket_simple_header_client client{ctx};
    signal_counter sig;
    sig.watch(client);
    client.connect(url(peer.port()));
    REQUIRE(pump_until(ctx, [&] { return sig.open == 1; }));
    CHECK(peer.host_header() == "127.0.0.1:" + std::to_string(peer.port()));
  }
  SECTION("destroyed while connecting, then the context runs")
  {
    ws_test_peer peer{ws_test_peer::mode::silent};
    boost::asio::io_context ctx;
    signal_counter sig;
    {
      websocket_simple_header_client client{ctx};
      sig.watch(client);
      client.connect(url(peer.port()));
      REQUIRE(pump_until(ctx, [&] { return peer.accepted == 1; }));
    }
    peer.drop_all();
    pump_for(ctx, 200ms);
    CHECK(sig.fail == 0);
  }
  SECTION("destroyed while open, then the server closes")
  {
    ws_test_peer peer;
    boost::asio::io_context ctx;
    signal_counter sig;
    {
      websocket_simple_header_client client{ctx};
      sig.watch(client);
      client.connect(url(peer.port()));
      REQUIRE(pump_until(ctx, [&] { return sig.open == 1; }));
    }
    peer.close_all();
    pump_for(ctx, 200ms);
    CHECK(sig.close == 0);
  }
  SECTION("close() sends a close frame")
  {
    ws_test_peer peer;
    boost::asio::io_context ctx;
    websocket_simple_header_client client{ctx};
    signal_counter sig;
    sig.watch(client);
    client.connect(url(peer.port()));
    REQUIRE(pump_until(ctx, [&] { return sig.open == 1; }));
    client.send_message("bye");
    client.close();
    REQUIRE(pump_until(
        ctx, [&] { return peer.closed_by_client_frame + peer.closed_without_frame > 0; }));
    CHECK(peer.closed_by_client_frame == 1);
    CHECK(peer.messages() == std::vector<std::string>{"bye"});
  }
}

TEST_CASE("header-only client: secure schemes fail closed", "[ws][header][tls]")
{
  for(std::string_view scheme : {"wss", "https"})
  {
    CAPTURE(scheme);
    ws_test_peer peer{ws_test_peer::mode::silent};
    boost::asio::io_context ctx;
    websocket_simple_header_client client{ctx};
    signal_counter sig;
    sig.watch(client);
    client.connect(url(peer.port(), scheme));
    CHECK(sig.fail == 0);
    CHECK(pump_until(ctx, [&] { return sig.fail >= 1 || peer.accepted > 0; }, 1000ms));
    pump_for(ctx, 100ms);
    CHECK(sig.fail == 1);
    CHECK(peer.accepted == 0);
  }
}

TEST_CASE("header-only client: a send that cannot be written is reported", "[ws][header]")
{
  boost::asio::io_context ctx;
  websocket_simple_header_client client{ctx};
  CHECK_FALSE(client.send_message("not connected"));
  CHECK_FALSE(client.send_binary_message("not connected"));
}

TEST_CASE("OSCQuery mirror: connected() once the WebSocket is open", "[ws][mirror]")
{
  SECTION("not before")
  {
    ws_test_peer peer{ws_test_peer::mode::silent};
    auto ctx = std::make_shared<network_context>();
    auto proto = std::make_unique<ossia::oscquery_asio::oscquery_mirror_asio_protocol>(
        ctx, url(peer.port()));
    auto& p = *proto;
    ossia::net::generic_device dev{std::move(proto), "mirror"};
    REQUIRE(pump_until(ctx->context, [&] { return peer.accepted >= 1; }));
    pump_for(ctx->context, 50ms);
    CHECK_FALSE(p.connected());
  }
  SECTION("after")
  {
    ws_test_peer peer;
    auto ctx = std::make_shared<network_context>();
    auto proto = std::make_unique<ossia::oscquery_asio::oscquery_mirror_asio_protocol>(
        ctx, url(peer.port()));
    auto& p = *proto;
    ossia::net::generic_device dev{std::move(proto), "mirror"};
    CHECK(pump_until(ctx->context, [&] { return p.connected(); }));
    CHECK(wait_until([&] { return peer.handshakes == 1; }));
  }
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

TEST_CASE("websocket log sink: teardown does not wait for nothing", "[ws][logger]")
{
  SECTION("connected")
  {
    ws_test_peer peer;
    auto con = std::make_shared<ossia::websocket_threaded_connection>(url(peer.port()));
    REQUIRE(wait_until([&] { return con->socket.connected(); }));
    const auto t0 = std::chrono::steady_clock::now();
    con.reset();
    const auto dt = std::chrono::steady_clock::now() - t0;
    CHECK(dt < 250ms);
  }
  SECTION("never connected")
  {
    uint16_t port{};
    {
      boost::asio::io_context io;
      boost::asio::ip::tcp::acceptor a{io, {boost::asio::ip::address_v4::loopback(), 0}};
      port = a.local_endpoint().port();
    }
    auto con = std::make_shared<ossia::websocket_threaded_connection>(url(port));
    std::this_thread::sleep_for(50ms);
    const auto t0 = std::chrono::steady_clock::now();
    con.reset();
    const auto dt = std::chrono::steady_clock::now() - t0;
    CHECK(dt < 250ms);
  }
}
