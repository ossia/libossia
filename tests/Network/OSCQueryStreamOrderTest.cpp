// A client that starts its UDP stream while values sent to it still wait on
// its WebSocket: a value sent after them must not reach it before them.
#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/write.hpp>

#include "include_catch.hpp"

#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace
{
using clock_type = std::chrono::steady_clock;

// A WebSocket client on a plain socket, that reads only when asked to: what
// the server sends meanwhile waits on the server's side.
struct paused_ws_client
{
  explicit paused_ws_client(uint16_t port)
  {
    socket.connect({boost::asio::ip::make_address("127.0.0.1"), port});
    const std::string handshake
        = "GET / HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port)
          + "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
            "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n";
    boost::asio::write(socket, boost::asio::buffer(handshake));
    std::string reply;
    char c;
    while(reply.find("\r\n\r\n") == std::string::npos
          && read_exact(&c, 1, clock_type::now() + 2s))
      reply += c;
    connected = reply.rfind("HTTP/1.1 101", 0) == 0;
  }

  // A masked frame, as a client sends them
  void send_frame(uint8_t opcode, const std::string& payload)
  {
    std::string f;
    f += char(0x80 | opcode);
    if(payload.size() < 126)
      f += char(0x80 | payload.size());
    else
    {
      f += char(0x80 | 126);
      f += char((payload.size() >> 8) & 0xff);
      f += char(payload.size() & 0xff);
    }
    const char mask[4] = {0x11, 0x22, 0x33, 0x44};
    f.append(mask, 4);
    for(std::size_t i = 0; i < payload.size(); i++)
      f += char(payload[i] ^ mask[i % 4]);
    boost::asio::write(socket, boost::asio::buffer(f));
  }

  void send_text(const std::string& text) { send_frame(0x1, text); }

  // Reads n bytes, or fails at the deadline
  bool read_exact(char* data, std::size_t n, clock_type::time_point deadline)
  {
    std::size_t got = 0;
    while(got < n)
    {
      boost::system::error_code ec;
      if(socket.available(ec) > 0)
        got += socket.read_some(boost::asio::buffer(data + got, n - got), ec);
      else if(clock_type::now() > deadline)
        return false;
      else
        std::this_thread::sleep_for(1ms);
      if(ec)
        return false;
    }
    return true;
  }

  struct frame
  {
    uint8_t opcode{};
    std::string payload;
  };

  // The next frame from the server, which sends them unmasked
  bool read_frame(frame& f, clock_type::time_point deadline)
  {
    unsigned char h[2];
    if(!read_exact((char*)h, 2, deadline))
      return false;
    f.opcode = h[0] & 0x0f;
    uint64_t size = h[1] & 0x7f;
    if(size >= 126)
    {
      unsigned char ext[8];
      const int n = size == 126 ? 2 : 8;
      if(!read_exact((char*)ext, n, deadline))
        return false;
      size = 0;
      for(int i = 0; i < n; i++)
        size = (size << 8) | ext[i];
    }
    f.payload.resize(size);
    return size == 0 || read_exact(f.payload.data(), size, deadline);
  }

  boost::asio::io_context ctx;
  boost::asio::ip::tcp::socket socket{ctx};
  bool connected{};
};

// Counts the datagrams that reach a UDP port of the loopback
struct udp_sink
{
  explicit udp_sink(uint16_t port)
      : socket{ctx, {boost::asio::ip::make_address("127.0.0.1"), port}}
  {
    thread = std::thread{[this] {
      char buf[65536];
      boost::asio::ip::udp::endpoint from;
      for(;;)
      {
        boost::system::error_code ec;
        socket.receive_from(boost::asio::buffer(buf), from, 0, ec);
        if(ec || stopping)
          return;
        received++;
      }
    }};
  }

  ~udp_sink()
  {
    stopping = true;
    boost::asio::ip::udp::socket wake{ctx, boost::asio::ip::udp::v4()};
    wake.send_to(boost::asio::buffer("", 1), socket.local_endpoint());
    thread.join();
  }

  bool wait(std::chrono::milliseconds t)
  {
    const auto until = clock_type::now() + t;
    while(received == 0 && clock_type::now() < until)
      std::this_thread::sleep_for(1ms);
    return received > 0;
  }

  boost::asio::io_context ctx;
  boost::asio::ip::udp::socket socket;
  std::thread thread;
  std::atomic_bool stopping{false};
  std::atomic_int received{0};
};

// Either OSCQuery server, exposing a float /f and a string /text
struct exposed_device
{
  exposed_device(bool asio, uint16_t osc, uint16_t ws)
  {
    if(asio)
    {
      ctx = std::make_shared<ossia::net::network_context>();
      device = std::make_unique<ossia::net::generic_device>(
          std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(ctx, osc, ws),
          "stream_order");
      net = std::thread{[c = ctx] { c->run(); }};
    }
    else
    {
      device = std::make_unique<ossia::net::generic_device>(
          std::make_unique<ossia::oscquery::oscquery_server_protocol>(osc, ws),
          "stream_order");
    }
    auto& root = device->get_root_node();
    f = ossia::net::create_node(root, "/f").create_parameter(ossia::val_type::FLOAT);
    text = ossia::net::create_node(root, "/text").create_parameter(ossia::val_type::STRING);
  }

  ~exposed_device()
  {
    // The thread of the context ends before the server goes: nothing of the
    // server runs on it once it is destroyed
    if(ctx)
    {
      ctx->context.stop();
      net.join();
    }
    device.reset();
  }

  std::shared_ptr<ossia::net::network_context> ctx;
  std::unique_ptr<ossia::net::generic_device> device;
  std::thread net;
  ossia::net::parameter_base* f{};
  ossia::net::parameter_base* text{};
};
}

TEST_CASE("test_oscquery_stream_starts_behind_websocket", "[oscquery]")
{
  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  exposed_device d{asio, uint16_t(asio ? 1827 : 1826), uint16_t(asio ? 5827 : 5826)};
  udp_sink sink{uint16_t(asio ? 10822 : 10821)};
  paused_ws_client c{uint16_t(asio ? 5827 : 5826)};
  REQUIRE(c.connected);
  std::this_thread::sleep_for(200ms);

  // The client does not read: 16 MiB wait for it on its WebSocket, more than
  // the system keeps in its buffers
  const std::string chunk(1 << 16, 'x');
  const int chunks = 256;
  for(int i = 0; i < chunks; i++)
    d.text->push_value(chunk);
  c.send_text(
      R"({"COMMAND":"START_OSC_STREAMING","DATA":{"LOCAL_SERVER_PORT":)"
      + std::to_string(asio ? 10822 : 10821) + R"(,"LOCAL_SENDER_PORT":0}})");
  std::this_thread::sleep_for(300ms);

  // Sent after all of them: it must not come before them
  d.f->push_value(1.f);
  const bool overtook = sink.wait(500ms);
  CHECK(!overtook);

  // The client reads again, and answers pings as a client does
  int texts = 0;
  bool behind = false;
  const auto deadline = clock_type::now() + 5s;
  paused_ws_client::frame f;
  while(!behind && c.read_frame(f, deadline))
  {
    if(f.opcode == 0x9)
      c.send_frame(0xA, f.payload);
    else if(f.payload.size() > 60000)
      texts++;
    else if(f.payload.compare(0, 3, std::string("/f\0", 3)) == 0)
      behind = true;
  }
  CHECK(texts == chunks);
  // On the WebSocket, behind all that waited
  CHECK(behind);

  // The client keeps reading and answering pings: once nothing was sent over
  // its WebSocket since the last ping it answered, the values go over UDP
  const auto settle = clock_type::now() + 300ms;
  while(c.read_frame(f, settle))
    if(f.opcode == 0x9)
      c.send_frame(0xA, f.payload);
  sink.received = 0;
  d.f->push_value(2.f);
  CHECK(sink.wait(1000ms));
}

namespace
{
std::string start_streaming(uint16_t port)
{
  return R"({"COMMAND":"START_OSC_STREAMING","DATA":{"LOCAL_SERVER_PORT":)"
         + std::to_string(port) + R"(,"LOCAL_SENDER_PORT":0}})";
}

// Reads until a ping, which it returns without answering it
bool next_ping(paused_ws_client& c, std::string& payload)
{
  paused_ws_client::frame f;
  while(c.read_frame(f, clock_type::now() + 2s))
  {
    if(f.opcode == 0x9)
    {
      payload = f.payload;
      return true;
    }
  }
  return false;
}
}

TEST_CASE("test_oscquery_stream_pong_with_values_behind_its_ping", "[oscquery]")
{
  // Values sent over the WebSocket after the ping are not acknowledged by its
  // pong: a newer value must not overtake them over UDP
  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  const uint16_t osc = asio ? 1829 : 1828, ws = asio ? 5829 : 5828;
  const uint16_t udp = asio ? 10824 : 10823;
  exposed_device d{asio, osc, ws};
  udp_sink sink{udp};
  paused_ws_client c{ws};
  REQUIRE(c.connected);
  std::this_thread::sleep_for(200ms);

  c.send_text(start_streaming(udp));
  std::string ping;
  REQUIRE(next_ping(c, ping));

  const std::string chunk(1 << 16, 'x');
  for(int i = 0; i < 256; i++)
    d.text->push_value(chunk);
  d.f->push_value(1.f);
  std::this_thread::sleep_for(100ms);
  c.send_frame(0xA, ping);
  std::this_thread::sleep_for(300ms);

  d.f->push_value(2.f);
  CHECK(!sink.wait(500ms));
}

TEST_CASE("test_oscquery_stream_stale_pong", "[oscquery]")
{
  // The pong of an earlier START does not open the stream of a later one
  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  const uint16_t osc = asio ? 1831 : 1830, ws = asio ? 5831 : 5830;
  const uint16_t udp_a = asio ? 10827 : 10825, udp_b = asio ? 10828 : 10826;
  exposed_device d{asio, osc, ws};
  udp_sink sink_b{udp_b};
  paused_ws_client c{ws};
  REQUIRE(c.connected);
  std::this_thread::sleep_for(200ms);

  c.send_text(start_streaming(udp_a));
  std::string ping_a;
  REQUIRE(next_ping(c, ping_a));
  c.send_text(start_streaming(udp_b));
  std::string ping_b;
  REQUIRE(next_ping(c, ping_b));
  CHECK(ping_a != ping_b);

  c.send_frame(0xA, ping_a);
  std::this_thread::sleep_for(300ms);
  d.f->push_value(2.f);
  CHECK(!sink_b.wait(500ms));

  // /f=2 went over the WebSocket after ping B: the server pings again, and
  // the client reads and answers as a client does
  c.send_frame(0xA, ping_b);
  paused_ws_client::frame f;
  const auto settle = clock_type::now() + 300ms;
  while(c.read_frame(f, settle))
    if(f.opcode == 0x9)
      c.send_frame(0xA, f.payload);
  d.f->push_value(3.f);
  CHECK(sink_b.wait(1000ms));
}

TEST_CASE("test_oscquery_stream_client_without_pongs", "[oscquery]")
{
  // A client that never answers pings keeps its values on its WebSocket, and
  // loses none of them
  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  const uint16_t osc = asio ? 1833 : 1832, ws = asio ? 5833 : 5832;
  const uint16_t udp = asio ? 10830 : 10829;
  exposed_device d{asio, osc, ws};
  udp_sink sink{udp};
  paused_ws_client c{ws};
  REQUIRE(c.connected);
  std::this_thread::sleep_for(200ms);

  c.send_text(start_streaming(udp));
  std::string ping;
  REQUIRE(next_ping(c, ping));

  const int values = 30;
  int on_ws = 0;
  for(int i = 0; i < values; i++)
  {
    d.f->push_value(float(i));
    paused_ws_client::frame f;
    const auto deadline = clock_type::now() + 1s;
    while(c.read_frame(f, deadline))
    {
      if(f.opcode != 0x9 && f.payload.compare(0, 3, std::string("/f\0", 3)) == 0)
      {
        on_ws++;
        break;
      }
    }
    std::this_thread::sleep_for(100ms);
  }
  CHECK(on_ws == values);
  CHECK(sink.received == 0);
}
