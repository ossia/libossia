#include <ossia/network/context.hpp>
#include <ossia/network/sockets/socketio_client.hpp>
#include <ossia/network/sockets/websocket_server.hpp>

#include <boost/asio/ip/tcp.hpp>

#include "include_catch.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace ossia::net;
using namespace std::chrono_literals;

namespace
{
uint16_t free_tcp_port()
{
  boost::asio::io_context ctx;
  boost::asio::ip::tcp::acceptor a{
      ctx, {boost::asio::ip::make_address("127.0.0.1"), 0}};
  return a.local_endpoint().port();
}

template <typename F>
bool wait_for(F cond, std::chrono::milliseconds d = 5000ms)
{
  const auto deadline = std::chrono::steady_clock::now() + d;
  while(!cond())
  {
    if(std::chrono::steady_clock::now() > deadline)
      return false;
    std::this_thread::sleep_for(2ms);
  }
  return true;
}

struct frame
{
  bool text{};
  std::string data;
  bool operator==(const frame&) const = default;
};

// A Socket.IO server of the test: it opens the Engine.IO session, answers the
// CONNECT of the default namespace with connect_answer, records what it gets
// and sends what it is told
struct peer
{
  explicit peer(std::string open_packet = default_open())
      : open{std::move(open_packet)}
  {
    server.set_open_handler([this](ws_connection_handle hdl) {
      {
        std::lock_guard l{mutex};
        client = hdl;
      }
      server.send_message(hdl, open);
    });
    server.set_close_handler([](ws_connection_handle) { });
    server.set_message_handler(
        [this](const ws_connection_handle& hdl, ws_opcode op, const std::string& msg)
            -> server_reply {
      if(op != ws_opcode::text && op != ws_opcode::binary)
        return {};
      {
        std::lock_guard l{mutex};
        received.push_back({op == ws_opcode::text, msg});
      }
      if(op == ws_opcode::text && msg == "40" && !connect_answer.empty())
        server.send_message(hdl, connect_answer);
      return {};
    });
    server.listen(port);
    thread = std::thread{[this] { ctx->run(); }};
  }

  ~peer()
  {
    server.stop();
    ctx->context.stop();
    thread.join();
  }

  static std::string default_open()
  {
    return R"(0{"sid":"e1","upgrades":[],"pingInterval":25000,"pingTimeout":20000,"maxPayload":1000000})";
  }

  void send(const std::string& text)
  {
    std::lock_guard l{mutex};
    server.send_message(client, text);
  }
  void send_binary(std::string_view bytes)
  {
    std::lock_guard l{mutex};
    server.send_binary_message(client, bytes);
  }
  bool got(const frame& f)
  {
    return wait_for([&] {
      std::lock_guard l{mutex};
      return std::find(received.begin(), received.end(), f) != received.end();
    });
  }
  std::vector<frame> frames()
  {
    std::lock_guard l{mutex};
    return received;
  }

  std::string open;
  std::string connect_answer = R"(40{"sid":"s1"})";
  uint16_t port = free_tcp_port();
  std::shared_ptr<network_context> ctx = std::make_shared<network_context>();
  websocket_server server{ctx};
  std::mutex mutex;
  ws_connection_handle client;
  std::vector<frame> received;
  std::thread thread;
};

struct client_side
{
  client_side()
  {
    client.on_open.connect<&client_side::opened>(*this);
    client.on_close.connect<&client_side::closed>(*this);
    client.on_fail.connect<&client_side::failed>(*this);
    thread = std::thread{[this] { ctx->run(); }};
  }
  ~client_side()
  {
    client.stop();
    ctx->context.stop();
    thread.join();
  }
  void opened() { open_count++; }
  void closed() { close_count++; }
  void failed() { fail_count++; }

  bool got(const frame& f)
  {
    return wait_for([&] {
      std::lock_guard l{mutex};
      return std::find(received.begin(), received.end(), f) != received.end();
    });
  }

  std::shared_ptr<network_context> ctx = std::make_shared<network_context>();
  std::mutex mutex;
  std::vector<frame> received;
  socketio_client client{
      ctx->context, [this](const ws_connection_handle&, ws_opcode op, std::string& msg) {
    std::lock_guard l{mutex};
    received.push_back({op == ws_opcode::text, msg});
  }};
  std::atomic_int open_count{}, close_count{}, fail_count{};
  std::thread thread;
};

std::string uri(const peer& p)
{
  return "ws://127.0.0.1:" + std::to_string(p.port);
}
}

TEST_CASE("socketio_client_engineio_uri", "[socketio]")
{
  CHECK(
      socketio_client::engineio_uri("ws://h:3000")
      == "ws://h:3000/socket.io/?EIO=4&transport=websocket");
  CHECK(
      socketio_client::engineio_uri("http://h:3000/")
      == "http://h:3000/socket.io/?EIO=4&transport=websocket");
  CHECK(
      socketio_client::engineio_uri("ws://h:3000/app/io?token=a")
      == "ws://h:3000/app/io/?token=a&EIO=4&transport=websocket");
  CHECK(
      socketio_client::engineio_uri("ws://[::1]:3000#x")
      == "ws://[::1]:3000/socket.io/?EIO=4&transport=websocket");
}

TEST_CASE("socketio_client_events", "[socketio]")
{
  peer p;
  client_side c;
  c.client.connect(uri(p));
  REQUIRE(wait_for([&] { return c.open_count == 1; }));
  CHECK(c.client.connected());
  CHECK(p.got({true, "40"}));

  // An event "message", with its text as a JSON string
  c.client.send_message(std::string{R"(a "b")"});
  CHECK(p.got({true, R"(42["message","a \"b\""])"}));

  // Received: the argument of "message", other events whole
  p.send(R"(42["message","hello"])");
  CHECK(c.got({true, "hello"}));
  p.send(R"(42["message",{"x":1}])");
  CHECK(c.got({true, R"({"x":1})"}));
  p.send(R"(42["other",1,2])");
  CHECK(c.got({true, R"(["other",1,2])"}));
  p.send(R"(42/admin,["message","not ours"])");

  // Acknowledged
  p.send(R"(4217["message","ack me"])");
  CHECK(c.got({true, "ack me"}));
  CHECK(p.got({true, "4317[]"}));

  // Binary, both ways: the placeholder, then the attachment
  const std::string bytes{"\x00\x01\xff", 3};
  c.client.send_binary_message(bytes);
  CHECK(p.got({false, bytes}));
  {
    auto f = p.frames();
    auto it = std::find(f.begin(), f.end(), frame{false, bytes});
    REQUIRE(it != f.begin());
    CHECK(*(it - 1) == frame{true, R"(451-["message",{"_placeholder":true,"num":0}])"});
  }
  p.send(R"(451-["message",{"_placeholder":true,"num":0}])");
  p.send_binary(bytes);
  CHECK(c.got({false, bytes}));
  p.send(R"(451-3["message",{"_placeholder":true,"num":0}])");
  p.send_binary("ab");
  CHECK(c.got({false, "ab"}));
  CHECK(p.got({true, "433[]"}));

  // Named events, and a request with its acknowledgement
  CHECK(c.client.emit("ev", R"([1,"a"])"));
  CHECK(p.got({true, R"(42["ev",1,"a"])"}));
  CHECK(!c.client.emit("ev", R"({"not":"an array"})"));
  std::mutex reply_mutex;
  std::string reply;
  CHECK(c.client.request("get", "[2]", [&](std::string& r) {
    std::lock_guard l{reply_mutex};
    reply = r;
  }));
  CHECK(p.got({true, R"(420["get",2])"}));
  p.send(R"(430[{"v":3}])");
  CHECK(wait_for([&] {
    std::lock_guard l{reply_mutex};
    return reply == R"([{"v":3}])";
  }));

  // Engine.IO ping
  p.send("2");
  CHECK(p.got({true, "3"}));

  {
    std::lock_guard l{c.mutex};
    CHECK(
        std::find(c.received.begin(), c.received.end(), frame{true, "not ours"})
        == c.received.end());
  }

  // The server disconnects the namespace
  p.send("41");
  REQUIRE(wait_for([&] { return c.close_count == 1; }));
  CHECK(!c.client.connected());
  CHECK(c.fail_count == 0);
}

TEST_CASE("socketio_client_no_ping_closes", "[socketio]")
{
  peer p{
      R"(0{"sid":"e1","upgrades":[],"pingInterval":100,"pingTimeout":100,"maxPayload":1000000})"};
  client_side c;
  c.client.connect(uri(p));
  REQUIRE(wait_for([&] { return c.open_count == 1; }));
  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(wait_for([&] { return c.close_count == 1; }, 3000ms));
  CHECK(std::chrono::steady_clock::now() - t0 < 1000ms);
  CHECK(!c.client.connected());
}

TEST_CASE("socketio_client_pings_keep_it_open", "[socketio]")
{
  peer p{
      R"(0{"sid":"e1","upgrades":[],"pingInterval":100,"pingTimeout":100,"maxPayload":1000000})"};
  client_side c;
  c.client.connect(uri(p));
  REQUIRE(wait_for([&] { return c.open_count == 1; }));
  for(int i = 0; i < 10; i++)
  {
    p.send("2");
    std::this_thread::sleep_for(100ms);
  }
  CHECK(c.close_count == 0);
  CHECK(c.client.connected());
}

TEST_CASE("socketio_client_refused", "[socketio]")
{
  client_side c;
  c.client.connect("ws://127.0.0.1:" + std::to_string(free_tcp_port()));
  REQUIRE(wait_for([&] { return c.fail_count == 1; }, 10000ms));
  CHECK(c.open_count == 0);
  CHECK(c.close_count == 0);
  CHECK(!c.client.connected());
}

TEST_CASE("socketio_client_connect_error", "[socketio]")
{
  peer p;
  p.connect_answer = R"(44{"message":"not authorized"})";
  client_side c;
  c.client.connect(uri(p));
  REQUIRE(wait_for([&] { return c.fail_count == 1; }));
  CHECK(c.open_count == 0);
  CHECK(c.close_count == 0);
}

TEST_CASE("socketio_client_destroyed_while_joining", "[socketio]")
{
  // The server never answers the CONNECT
  peer p;
  p.connect_answer.clear();
  for(int i = 0; i < 20; i++)
  {
    auto ctx = std::make_shared<network_context>();
    std::thread t{[ctx] { ctx->run(); }};
    struct counter
    {
      std::atomic_int n{};
      void count() { n++; }
    } signals;
    {
      socketio_client c{ctx->context};
      c.on_open.connect<&counter::count>(signals);
      c.on_close.connect<&counter::count>(signals);
      c.on_fail.connect<&counter::count>(signals);
      c.connect(uri(p));
      std::this_thread::sleep_for(std::chrono::milliseconds(i));
    }
    const int after = signals.n;
    std::this_thread::sleep_for(5ms);
    CHECK(signals.n == after);
    ctx->context.stop();
    t.join();
  }
}

TEST_CASE("socketio_client_stopped_from_its_handler", "[socketio]")
{
  peer p;
  auto ctx = std::make_shared<network_context>();
  std::thread t{[ctx] { ctx->run(); }};
  std::atomic_bool stopped{};
  {
    socketio_client* self{};
    socketio_client c{
        ctx->context, [&](const ws_connection_handle&, ws_opcode, std::string&) {
      self->stop();
      stopped = true;
    }};
    self = &c;
    c.connect(uri(p));
    REQUIRE(wait_for([&] { return c.connected(); }));
    p.send(R"(42["message","stop"])");
    REQUIRE(wait_for([&] { return stopped.load(); }));
    CHECK(!c.connected());
  }
  ctx->context.stop();
  t.join();
}

namespace
{
// Destroys its client in one of its handlers
struct self_destroying
{
  explicit self_destroying(boost::asio::io_context& ctx)
      : client{std::make_unique<socketio_client>(
            ctx, [this](const ws_connection_handle&, ws_opcode, std::string& m) {
    if(m == "die")
      drop();
  })}
  {
    client->on_open.connect<&self_destroying::opened>(*this);
    client->on_close.connect<&self_destroying::drop>(*this);
  }
  void opened() { open = true; }
  void drop()
  {
    std::lock_guard l{mutex};
    client.reset();
    gone = true;
  }
  bool alive()
  {
    std::lock_guard l{mutex};
    return client != nullptr;
  }

  std::recursive_mutex mutex;
  std::unique_ptr<socketio_client> client;
  std::atomic_bool open{}, gone{};
};
}

TEST_CASE("socketio_client_destroyed_in_its_handlers", "[socketio]")
{
  auto ctx = std::make_shared<network_context>();
  std::thread t{[ctx] { ctx->run(); }};

  SECTION("in the message handler")
  {
    peer p;
    self_destroying d{ctx->context};
    d.client->connect(uri(p));
    REQUIRE(wait_for([&] { return d.open.load(); }));
    p.send(R"(42["message","die"])");
    REQUIRE(wait_for([&] { return d.gone.load(); }));
  }
  SECTION("in on_close")
  {
    peer p;
    self_destroying d{ctx->context};
    d.client->connect(uri(p));
    REQUIRE(wait_for([&] { return d.open.load(); }));
    p.send("41");
    REQUIRE(wait_for([&] { return d.gone.load(); }));
  }
  SECTION("in the reply of a request")
  {
    peer p;
    self_destroying d{ctx->context};
    d.client->connect(uri(p));
    REQUIRE(wait_for([&] { return d.open.load(); }));
    {
      std::lock_guard l{d.mutex};
      REQUIRE(d.client->request("get", "[]", [&](std::string&) { d.drop(); }));
    }
    REQUIRE(p.got({true, R"(420["get"])"}));
    p.send(R"(430[1])");
    REQUIRE(wait_for([&] { return d.gone.load(); }));
  }
  std::this_thread::sleep_for(20ms);
  ctx->context.stop();
  t.join();
}

TEST_CASE("socketio_client_attachment_limits", "[socketio]")
{
  SECTION("too many attachments")
  {
    peer p;
    client_side c;
    c.client.connect(uri(p));
    REQUIRE(wait_for([&] { return c.open_count == 1; }));
    p.send(R"(45100000-["message",{"_placeholder":true,"num":0}])");
    REQUIRE(wait_for([&] { return c.close_count == 1; }));
  }
  SECTION("attachments too large together")
  {
    peer p;
    client_side c;
    c.client.connect(uri(p));
    REQUIRE(wait_for([&] { return c.open_count == 1; }));
    p.send(R"(453-["message",{"_placeholder":true,"num":0}])");
    const std::string big(12'000'000, 'x');
    for(int i = 0; i < 3; i++)
      p.send_binary(big);
    REQUIRE(wait_for([&] { return c.close_count == 1; }, 20000ms));
    std::lock_guard l{c.mutex};
    CHECK(c.received.empty());
  }
}
