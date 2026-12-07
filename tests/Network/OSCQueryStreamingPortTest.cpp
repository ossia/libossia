// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// START_OSC_STREAMING with a LOCAL_SERVER_PORT above 65535 is no UDP port:
// the server must not open a stream to that port cut to 16 bits, and the
// values stay on the WebSocket.
#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "include_catch.hpp"
#include "OSCQueryHttpTestUtils.hpp"

#include <boost/asio/ip/udp.hpp>

#include <chrono>
#include <functional>
#include <string>
#include <thread>

using namespace ossia;
using namespace ossia::net;
using namespace std::chrono_literals;

namespace
{
bool wait_for(const std::function<bool()>& f, std::chrono::milliseconds d = 2000ms)
{
  for(auto end = std::chrono::steady_clock::now() + d;
      std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(10ms))
    if(f())
      return true;
  return f();
}

// A UDP port that counts the datagrams it receives
struct udp_sink
{
  explicit udp_sink(unsigned short port)
      : socket{ctx, {boost::asio::ip::udp::v4(), port}}
  {
    socket.non_blocking(true);
  }

  int received()
  {
    char buf[1024];
    boost::asio::ip::udp::endpoint from;
    boost::system::error_code ec;
    while(socket.receive_from(boost::asio::buffer(buf), from, 0, ec) > 0 && !ec)
      count++;
    return count;
  }

  boost::asio::io_context ctx;
  boost::asio::ip::udp::socket socket;
  int count{};
};

struct asio_server
{
  asio_server(uint16_t osc_port, uint16_t ws_port)
      : proto{new ossia::oscquery_asio::oscquery_server_protocol{ctx, osc_port, ws_port}}
      , dev{std::make_unique<generic_device>(
            std::unique_ptr<protocol_base>(proto), "streaming_port_asio")}
      , thread{[c = ctx] { c->run(); }}
  {
  }
  ~asio_server()
  {
    ctx->context.stop();
    thread.join();
    dev.reset();
  }

  std::shared_ptr<network_context> ctx = std::make_shared<network_context>();
  ossia::oscquery_asio::oscquery_server_protocol* proto{};
  std::unique_ptr<generic_device> dev;
  std::thread thread;
};

std::string start_streaming(int port)
{
  return R"({"COMMAND":"START_OSC_STREAMING","DATA":{"LOCAL_SERVER_PORT":)"
         + std::to_string(port) + R"(,"LOCAL_SENDER_PORT":)" + std::to_string(port)
         + "}}";
}

// The client asks for a stream to sink port + 65536, then to the sink port
void streaming_port(generic_device& dev, int ws_port)
{
  constexpr unsigned short sink_port = 1816;
  udp_sink sink{sink_port};
  auto f = dev.create_child("f")->create_parameter(val_type::FLOAT);

  ossia_test::raw_ws_client c{ws_port};
  REQUIRE(c.connected());
  c.send(start_streaming(sink_port + 65536));
  c.send(R"({"COMMAND":"LISTEN","DATA":"/f"})");
  std::this_thread::sleep_for(300ms);
  const int ws_before = c.count("/f");

  f->push_value(0.5f);
  const bool over_ws = wait_for([&] { return c.count("/f") > ws_before; }, 1000ms);
  std::this_thread::sleep_for(200ms);
  const int over_udp = sink.received();
  INFO(
      "port " << sink_port + 65536 << ": " << over_udp << " datagram(s) at " << sink_port
              << ", over the WebSocket " << over_ws);
  CHECK(over_udp == 0);
  CHECK(over_ws);

  // The same request with the port itself does open the stream
  c.send(start_streaming(sink_port));
  std::this_thread::sleep_for(300ms);
  f->push_value(0.75f);
  CHECK(wait_for([&] { return sink.received() > over_udp; }, 1000ms));
}
}

TEST_CASE("test_oscquery_streaming_port_above_65535", "[oscquery][streaming-port]")
{
  SECTION("websocketpp server")
  {
    auto proto = new ossia::oscquery::oscquery_server_protocol{1814, 5814};
    generic_device dev{std::unique_ptr<protocol_base>(proto), "streaming_port"};
    streaming_port(dev, 5814);
  }
  SECTION("asio server")
  {
    asio_server s{1815, 5815};
    streaming_port(*s.dev, 5815);
  }
}
