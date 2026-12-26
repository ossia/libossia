// What an OSCQuery server leaves behind when it stops
#include "OSCQueryHttpTestUtils.hpp"
#include "TestUtils.hpp"
#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/context.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/network/zeroconf/zeroconf.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/websocket/stream.hpp>

#include <spdlog/sinks/ostream_sink.h>

#include <atomic>
#include <functional>
#include <sstream>
#include <thread>
#include <vector>

using namespace ossia;
using namespace ossia::net;

namespace
{
// Whether a device of that name is announced over mDNS (browses 5 s)
bool announced(const std::string& name)
{
  std::vector<ossia::net::oscquery_connection_data> devices;
  try
  {
    devices = ossia::net::list_oscquery_devices();
  }
  catch(const std::exception& e)
  {
    SKIP("mDNS browsing is not available: " << e.what());
  }
  return ossia::any_of(devices, [&](const auto& d) { return d.name == name; });
}

//! Runs a context on a thread, and stops and joins it however the test leaves
struct context_thread
{
  std::shared_ptr<ossia::net::network_context> ctx;
  std::thread thread{[c = ctx] { c->run(); }};
  ~context_thread()
  {
    ctx->context.stop();
    thread.join();
  }
};

std::string unique_name(const char* what)
{
  return std::string{"ossia_test_"} + what + "_"
         + std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count() % 1000000);
}
}

TEST_CASE(
    "test_oscquery_stop_withdraws_announcement",
    "test_oscquery_stop_withdraws_announcement")
{
  if(!ossia::net::zeroconf_supported())
    return;

  // A server stopped, not destroyed, is no longer announced
  const auto name = unique_name("stop");
  auto proto = new ossia::oscquery::oscquery_server_protocol{1720, 5720};
  generic_device dev{std::unique_ptr<protocol_base>(proto), name};
  if(!announced(name))
    SKIP("this machine does not see its own mDNS announcements");
  proto->stop();
  REQUIRE(!announced(name));
}

TEST_CASE(
    "test_oscquery_asio_stop_withdraws_announcement",
    "test_oscquery_asio_stop_withdraws_announcement")
{
  if(!ossia::net::zeroconf_supported())
    return;

  const auto name = unique_name("asio_stop");
  auto ctx = std::make_shared<ossia::net::network_context>();
  auto proto = new ossia::oscquery_asio::oscquery_server_protocol{ctx, 1721, 5721};
  generic_device dev{std::unique_ptr<protocol_base>(proto), name};
  std::thread t{[ctx] { ctx->run(); }};
  // The context thread ends however the test does
  struct joiner
  {
    std::shared_ptr<ossia::net::network_context>& ctx;
    std::thread& t;
    ~joiner()
    {
      ctx->context.stop();
      if(t.joinable())
        t.join();
    }
  } join{ctx, t};
  if(!announced(name))
    SKIP("this machine does not see its own mDNS announcements");
  proto->stop();
  REQUIRE(!announced(name));

  // Given its device again, a stopped server is still not announced
  proto->set_device(dev);
  CHECK(!announced(name));
}

TEST_CASE(
    "test_oscquery_asio_destroyed_with_a_client",
    "test_oscquery_asio_destroyed_with_a_client")
{
  // A server destroyed while a client is connected: the closing of that
  // connection, run by a later poll of the context, reaches nothing
  auto ctx = std::make_shared<ossia::net::network_context>();
  auto dev = std::make_unique<generic_device>(
      std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(ctx, 1722, 5722),
      "A");
  find_or_create_node(*dev, "/foo").create_parameter(val_type::FLOAT);

  struct poller_thread
  {
    std::shared_ptr<ossia::net::network_context> ctx;
    std::atomic_bool polling{true};
    std::thread thread{[this] {
      while(polling)
      {
        ctx->context.poll();
        ctx->context.restart();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }};
    void join()
    {
      polling = false;
      if(thread.joinable())
        thread.join();
    }
    ~poller_thread() { join(); }
  };
  auto c = std::unique_ptr<ossia_test::raw_ws_client>{};
  {
    poller_thread poller{ctx};
    c = std::make_unique<ossia_test::raw_ws_client>(5722);
    REQUIRE(c->connected());
  }

  dev.reset();
  c.reset();
  for(int i = 0; i < 50; i++)
  {
    REQUIRE_NOTHROW(ctx->context.poll());
    ctx->context.restart();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

TEST_CASE(
    "test_oscquery_asio_stopped_with_a_client",
    "test_oscquery_asio_stopped_with_a_client")
{
  // Stopped and kept alive: the handlers do not read the WebSocket server
  // that stop() reset
  auto ctx = std::make_shared<ossia::net::network_context>();
  auto proto = new ossia::oscquery_asio::oscquery_server_protocol{ctx, 1723, 5723};
  generic_device dev{std::unique_ptr<protocol_base>(proto), "A"};
  context_thread t{ctx};
  {
    ossia_test::raw_ws_client c{5723};
    REQUIRE(c.connected());
    proto->stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
}

namespace
{
// A WebSocket client that opens its connection and resets it at once: with
// read_answer, once the server has answered the handshake
void open_and_reset(int port, bool read_answer)
{
  boost::asio::io_context ctx;
  boost::asio::ip::tcp::socket sock{ctx};
  sock.connect({boost::asio::ip::make_address("127.0.0.1"), (unsigned short)port});
  const std::string handshake
      = "GET / HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port)
        + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
          "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
  boost::asio::write(sock, boost::asio::buffer(handshake));
  if(read_answer)
  {
    std::string answer;
    char buf[512];
    boost::system::error_code ec;
    while(answer.find("\r\n\r\n") == std::string::npos)
    {
      auto n = sock.read_some(boost::asio::buffer(buf), ec);
      if(ec || n == 0)
        break;
      answer.append(buf, n);
    }
    REQUIRE(answer.find(" 101 ") != std::string::npos);
  }
  sock.set_option(boost::asio::socket_base::linger{true, 0});
  sock.close();
}

// Clients that leave as soon as they are connected (a mirror stopped as it
// connects, a port scan) are no error; a client that stays still connects
template <typename F>
std::string log_of(F&& f)
{
  std::ostringstream log;
  auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(log);
  auto& sinks = ossia::logger().sinks();
  sinks.push_back(sink);
  struct remove_sink
  {
    std::vector<spdlog::sink_ptr>& sinks;
    spdlog::sink_ptr sink;
    ~remove_sink() { std::erase(sinks, sink); }
  } remove{sinks, sink};
  f();
  return log.str();
}

void clients_that_leave(int ws_port)
{
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  for(int i = 0; i < 200; i++)
    open_and_reset(ws_port, i % 2 == 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  ossia_test::raw_ws_client c{ws_port};
  REQUIRE(c.connected());
}
}

TEST_CASE("test_oscquery_client_leaves_at_once", "test_oscquery_client_leaves_at_once")
{
  auto log = log_of([] {
    generic_device dev{
        std::make_unique<ossia::oscquery::oscquery_server_protocol>(1724, 5724), "A"};
    clients_that_leave(5724);
  });
  INFO(log);
  REQUIRE(log.find("on_connectionOpen") == std::string::npos);
}

TEST_CASE(
    "test_oscquery_asio_client_leaves_at_once",
    "test_oscquery_asio_client_leaves_at_once")
{
  auto log = log_of([] {
    auto ctx = std::make_shared<ossia::net::network_context>();
    generic_device dev{
        std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(
            ctx, 1725, 5725),
        "A"};
    context_thread t{ctx};
    clients_that_leave(5725);
  });
  INFO(log);
  REQUIRE(log.find("on_connectionOpen") == std::string::npos);
}

namespace
{
// A WebSocket server of the test: it accepts one client, then sends it a
// close frame and keeps the connection, as a server slow to end it
struct closing_server
{
  boost::asio::io_context ctx;
  boost::asio::ip::tcp::acceptor acceptor{
      ctx, {boost::asio::ip::make_address("127.0.0.1"), 0}};
  std::atomic_bool done{false};
  std::thread thread;

  closing_server()
  {
    thread = std::thread([this] {
      boost::system::error_code ec;
      boost::asio::ip::tcp::socket client{ctx};
      acceptor.accept(client, ec);
      if(ec)
        return;
      boost::beast::websocket::stream<boost::asio::ip::tcp::socket&> ws{client};
      ws.accept(ec);
      if(ec)
        return;
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      // Close, 1001: going away
      const unsigned char close_frame[] = {0x88, 0x02, 0x03, 0xE9};
      boost::asio::write(client, boost::asio::buffer(close_frame), ec);
      while(!done)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    });
  }
  ~closing_server()
  {
    done = true;
    // A blocking accept() does not return when its acceptor is closed from
    // another thread: a connection wakes it
    boost::asio::io_context io;
    boost::asio::ip::tcp::socket wake{io};
    boost::system::error_code ec;
    wake.connect(acceptor.local_endpoint(), ec);
    thread.join();
  }
  int port() const { return acceptor.local_endpoint().port(); }
};
}

TEST_CASE(
    "test_websocket_client_stopped_as_server_closes",
    "test_websocket_client_stopped_as_server_closes")
{
  // The server is closing the connection when the client is stopped: the
  // client stops all the same, without raising "invalid state"
  closing_server s;
  ossia_test::raw_ws_client c{s.port()};
  REQUIRE(c.connected());
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  REQUIRE_NOTHROW(c.client.stop());
  if(c.thread.joinable())
    c.thread.join();
}

TEST_CASE(
    "test_oscquery_asio_handshake_after_stop",
    "test_oscquery_asio_handshake_after_stop")
{
  // A client connected before stop() but upgrading after it is not answered
  auto ctx = std::make_shared<ossia::net::network_context>();
  auto proto = new ossia::oscquery_asio::oscquery_server_protocol{ctx, 1726, 5726};
  generic_device dev{std::unique_ptr<protocol_base>(proto), "A"};
  std::thread t{[ctx] { ctx->run(); }};
  struct joiner
  {
    std::shared_ptr<ossia::net::network_context>& ctx;
    std::thread& t;
    ~joiner()
    {
      ctx->context.stop();
      if(t.joinable())
        t.join();
    }
  } join{ctx, t};

  boost::asio::io_context io;
  boost::asio::ip::tcp::socket sock{io};
  sock.connect({boost::asio::ip::make_address("127.0.0.1"), 5726});
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  proto->stop();

  const std::string handshake
      = "GET / HTTP/1.1\r\nHost: 127.0.0.1:5726\r\nUpgrade: websocket\r\n"
        "Connection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n";
  boost::system::error_code ec;
  boost::asio::write(sock, boost::asio::buffer(handshake), ec);
  std::string answer;
  char buf[512];
  bool ended = false;
  std::function<void()> next = [&] {
    sock.async_read_some(
        boost::asio::buffer(buf), [&](boost::system::error_code e, std::size_t n) {
      answer.append(buf, n);
      if(e)
        ended = true;
      else
        next();
    });
  };
  next();
  io.run_for(std::chrono::seconds(5));
  CHECK(ended);
  CHECK(answer.find(" 101 ") == std::string::npos);
}

TEST_CASE(
    "test_oscquery_asio_stopped_from_two_threads",
    "test_oscquery_asio_stopped_from_two_threads")
{
  // The host and a value callback can both stop it: the announcements are
  // withdrawn once, under a lock
  for(int i = 0; i < 20; i++)
  {
    auto ctx = std::make_shared<ossia::net::network_context>();
    auto proto = new ossia::oscquery_asio::oscquery_server_protocol{ctx, 0, 0};
    generic_device dev{std::unique_ptr<protocol_base>(proto), "A"};
    context_thread t{ctx};
    std::thread a{[&] { proto->stop(); }};
    std::thread b{[&] { proto->stop(); }};
    a.join();
    b.join();
  }
}
