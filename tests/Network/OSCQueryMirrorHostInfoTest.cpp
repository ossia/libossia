// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// The mirror facing a server that writes HOST_INFO as the OSCQuery proposal
// does: HOST_INFO is asked without a value (/?HOST_INFO), and every member of
// the answer is optional, NAME included. OSC_TRANSPORT, when absent, is UDP.
// The reader of HOST_INFO keeps no NAME: the cases see the answer taken by its
// EXTENSIONS and its OSC_PORT.
#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/network/sockets/websocket_server.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "include_catch.hpp"

#include <boost/asio/ip/udp.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace
{
// An OSCQuery server written by hand, as another implementation may be. Its
// tree: /f, a float. It keeps every text it receives: the HTTP requests and
// the commands of its WebSocket clients.
struct other_server
{
  std::shared_ptr<ossia::net::network_context> ctx
      = std::make_shared<ossia::net::network_context>();
  ossia::net::websocket_server ws{ctx};
  std::string host_info;
  std::mutex mutex;
  std::vector<std::string> received;
  std::thread thread;

  other_server(uint16_t port, std::string info)
      : host_info{std::move(info)}
  {
    ws.set_open_handler([](ossia::net::websocket_server::connection_handler) {});
    ws.set_close_handler([](ossia::net::websocket_server::connection_handler) {});
    ws.set_message_handler(
        [this](ossia::net::websocket_server::connection_handler, auto,
               const std::string& text) { return answer(text); });
    ws.listen(port);
    thread = std::thread{[this] { ctx->run(); }};
  }

  ~other_server()
  {
    ws.stop();
    ctx->context.stop();
    thread.join();
  }

  ossia::net::server_reply answer(const std::string& text)
  {
    ossia::net::server_reply reply;
    reply.type = ossia::net::server_reply::data_type::json;
    std::lock_guard lock{mutex};
    received.push_back(text);
    if(text.empty() || text[0] != '/')
      return reply; // A command
    if(text.find("HOST_INFO") != std::string::npos)
      reply.data = host_info;
    else if(text == "/")
      reply.data = R"({"FULL_PATH":"/","ACCESS":0,"CONTENTS":{"f":)"
                   R"({"FULL_PATH":"/f","TYPE":"f","ACCESS":3,"VALUE":0.5}}})";
    else if(text == "/f")
      reply.data = R"({"FULL_PATH":"/f","TYPE":"f","ACCESS":3,"VALUE":0.5})";
    return reply;
  }

  // How many of the texts received hold that one
  int count(const std::string& what)
  {
    std::lock_guard lock{mutex};
    int n = 0;
    for(auto& t : received)
      n += t.find(what) != std::string::npos;
    return n;
  }
};

// Every OSC message that comes to a UDP port
struct udp_sink
{
  boost::asio::io_context ctx;
  boost::asio::ip::udp::socket socket{ctx};
  std::atomic_int datagrams{0};
  std::atomic_bool running{true};
  std::thread thread;

  explicit udp_sink(uint16_t port)
  {
    socket.open(boost::asio::ip::udp::v4());
    socket.bind({boost::asio::ip::make_address("127.0.0.1"), port});
    socket.non_blocking(true);
    thread = std::thread{[this] {
      char buf[4096];
      while(running)
      {
        boost::system::error_code ec;
        boost::asio::ip::udp::endpoint from;
        socket.receive_from(boost::asio::buffer(buf), from, 0, ec);
        if(ec)
          std::this_thread::sleep_for(1ms);
        else
          datagrams++;
      }
    }};
  }

  ~udp_sink()
  {
    running = false;
    thread.join();
  }
};

bool wait_for(const std::function<bool()>& done, int ms = 3000)
{
  for(int t = 0; t < ms; t += 5)
  {
    if(done())
      return true;
    std::this_thread::sleep_for(5ms);
  }
  return done();
}

constexpr uint16_t ws_port = 5801;
constexpr uint16_t osc_port = 1801;
const std::string url = "ws://127.0.0.1:" + std::to_string(ws_port);
}

TEST_CASE("test_oscquery_mirror_host_info_asked_without_value", "[oscquery][mirror][host_info]")
{
  other_server s{
      ws_port, R"({"NAME":"other","OSC_PORT":)" + std::to_string(osc_port)
                   + R"(,"OSC_TRANSPORT":"UDP","EXTENSIONS":{"VALUE":true}})"};
  auto p = std::make_unique<ossia::oscquery::oscquery_mirror_protocol>(url, 10801);
  auto* mirror = p.get();
  ossia::net::generic_device dev{std::move(p), "mirror"};

  REQUIRE(wait_for([&] { return s.count("HOST_INFO") > 0; }));
  CHECK(wait_for([&] { return !mirror->get_host_info().extensions.empty(); }));
  std::this_thread::sleep_for(50ms);
  CHECK(s.count("HOST_INFO") == 1);
  CHECK(s.count("HOST_INFO=") == 0);
  CHECK(s.count("/?HOST_INFO") == 1);
}

TEST_CASE("test_oscquery_mirror_host_info_without_name", "[oscquery][mirror][host_info]")
{
  other_server s{
      ws_port, R"({"OSC_PORT":)" + std::to_string(osc_port)
                   + R"(,"OSC_TRANSPORT":"UDP","EXTENSIONS":{"VALUE":true,"OSC_STREAMING":true}})"};
  auto p = std::make_unique<ossia::oscquery::oscquery_mirror_protocol>(url, 10801);
  auto* mirror = p.get();
  ossia::net::generic_device dev{std::move(p), "mirror"};

  // Read: the port of the server, and the extension that has the mirror
  // stream its values over UDP
  CHECK(wait_for([&] { return mirror->get_host_info().osc_port.value_or(-1) == osc_port; }));
  CHECK(wait_for([&] { return s.count("START_OSC_STREAMING") > 0; }));
}

TEST_CASE("test_oscquery_mirror_host_info_without_osc_transport", "[oscquery][mirror][host_info]")
{
  udp_sink sink{osc_port};
  other_server s{
      ws_port, R"({"NAME":"other","OSC_PORT":)" + std::to_string(osc_port)
                   + R"(,"EXTENSIONS":{"VALUE":true,"OSC_STREAMING":true}})"};
  auto p = std::make_unique<ossia::oscquery::oscquery_mirror_protocol>(url, 10801);
  auto* mirror = p.get();
  ossia::net::generic_device dev{std::move(p), "mirror"};
  REQUIRE(mirror->update(dev.get_root_node()));
  auto* f = ossia::net::find_node(dev.get_root_node(), "/f");
  REQUIRE(f);
  REQUIRE(f->get_parameter());
  REQUIRE(wait_for([&] { return !mirror->get_host_info().extensions.empty(); }));

  // OSC over UDP, the default of the proposal
  CHECK(wait_for([&] { return s.count("START_OSC_STREAMING") > 0; }));
  f->get_parameter()->push_value(0.75f);
  CHECK(wait_for([&] { return sink.datagrams > 0; }, 1000));
}

// A server of this library still gives its HOST_INFO to the mirror
TEST_CASE("test_oscquery_mirror_host_info_of_this_library", "[oscquery][mirror][host_info]")
{
  auto ctx = std::make_shared<ossia::net::network_context>();
  ossia::net::generic_device server{
      std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(ctx, 1802, 5802),
      "this_library"};
  std::thread net{[ctx] { ctx->run(); }};
  {
    auto p = std::make_unique<ossia::oscquery::oscquery_mirror_protocol>(
        "ws://127.0.0.1:5802", 10802);
    auto* mirror = p.get();
    ossia::net::generic_device dev{std::move(p), "mirror"};
    CHECK(wait_for([&] { return mirror->get_host_info().osc_port.value_or(-1) == 1802; }));
    CHECK(mirror->get_host_info().extensions.count("LISTEN") == 1);
  }
  ctx->context.stop();
  net.join();
}
