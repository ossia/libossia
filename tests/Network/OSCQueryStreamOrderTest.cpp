// A client that starts its UDP stream while values sent to it still wait on
// its WebSocket: a value sent after them must not reach it before them.
#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/base/node_attributes.hpp>
#include <ossia/network/oscquery/detail/stream_queue.hpp>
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
#include <cstdlib>
#include <cstring>
#include <new>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <sys/socket.h>
#endif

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

struct client_counter
{
  std::atomic_int n{0};
  void on_connected(const std::string&) { n++; }
};

// Either OSCQuery server, exposing a float /f and a string /text
struct exposed_device
{
  exposed_device(bool asio, uint16_t osc, uint16_t ws)
  {
    if(asio)
    {
      ctx = std::make_shared<ossia::net::network_context>();
      auto proto
          = std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(ctx, osc, ws);
      asio_server = proto.get();
      proto->onClientConnected.connect<&client_counter::on_connected>(clients);
      device = std::make_unique<ossia::net::generic_device>(
          std::move(proto), "stream_order");
      net = std::thread{[c = ctx] { c->run(); }};
    }
    else
    {
      auto proto = std::make_unique<ossia::oscquery::oscquery_server_protocol>(osc, ws);
      server = proto.get();
      proto->onClientConnected.connect<&client_counter::on_connected>(clients);
      device = std::make_unique<ossia::net::generic_device>(
          std::move(proto), "stream_order");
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

  //! Once the server has taken a client, values pushed reach it
  bool wait_for_client(std::chrono::milliseconds t = 3000ms)
  {
    const auto until = clock_type::now() + t;
    while(clients.n == 0 && clock_type::now() < until)
      std::this_thread::sleep_for(1ms);
    return clients.n > 0;
  }

  client_counter clients;
  std::shared_ptr<ossia::net::network_context> ctx;
  ossia::oscquery_asio::oscquery_server_protocol* asio_server{};
  ossia::oscquery::oscquery_server_protocol* server{};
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

  // The client reads again, and answers pings as a client does. /f=1 waits
  // for the stream and comes over UDP once the pong of the ping behind all
  // that waited is in, or, if that pong comes too late, on the WebSocket
  // behind them
  int texts = 0;
  bool behind = false;
  const auto deadline = clock_type::now() + 5s;
  paused_ws_client::frame f;
  while(!(texts == chunks && (behind || sink.received > 0)) && c.read_frame(f, deadline))
  {
    if(f.opcode == 0x9)
      c.send_frame(0xA, f.payload);
    else if(f.payload.size() > 60000)
      texts++;
    else if(f.payload.compare(0, 3, std::string("/f\0", 3)) == 0)
      behind = texts == chunks;
  }
  CHECK(texts == chunks);
  CHECK((behind || sink.wait(1000ms)));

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
    const auto deadline = clock_type::now() + 3s;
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

// Allocations made on a thread while it counts them. The sanitizers bring
// their own operator new: there, nothing is counted.
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define OSSIA_TEST_SANITIZED 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define OSSIA_TEST_SANITIZED 1
#endif

namespace
{
thread_local bool counting_allocations = false;
thread_local int allocations = 0;
}

#if !defined(OSSIA_TEST_SANITIZED)
void* operator new(std::size_t n)
{
  if(counting_allocations)
    allocations++;
  if(void* p = std::malloc(n ? n : 1))
    return p;
  throw std::bad_alloc{};
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
#endif

namespace
{
// Keeps the floats of the /f datagrams that reach a UDP port of the loopback
struct recording_sink
{
  explicit recording_sink(uint16_t port)
      : socket{ctx, {boost::asio::ip::make_address("127.0.0.1"), port}}
  {
    thread = std::thread{[this] {
      char buf[65536];
      boost::asio::ip::udp::endpoint from;
      for(;;)
      {
        boost::system::error_code ec;
        const auto n = socket.receive_from(boost::asio::buffer(buf), from, 0, ec);
        if(ec || stopping)
          return;
        if(n == 12 && std::memcmp(buf, "/f\0\0,f\0\0", 8) == 0)
        {
          std::lock_guard l{mutex};
          values.push_back(decode(buf + 8));
        }
      }
    }};
  }

  ~recording_sink()
  {
    stopping = true;
    boost::asio::ip::udp::socket wake{ctx, boost::asio::ip::udp::v4()};
    wake.send_to(boost::asio::buffer("", 1), socket.local_endpoint());
    thread.join();
  }

  static float decode(const char* be)
  {
    uint32_t bits = 0;
    for(int i = 0; i < 4; i++)
      bits = (bits << 8) | (unsigned char)be[i];
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
  }

  std::vector<float> received()
  {
    std::lock_guard l{mutex};
    return values;
  }

  bool wait_for(std::size_t n, std::chrono::milliseconds t)
  {
    const auto until = clock_type::now() + t;
    while(received().size() < n && clock_type::now() < until)
      std::this_thread::sleep_for(1ms);
    return received().size() >= n;
  }

  boost::asio::io_context ctx;
  boost::asio::ip::udp::socket socket;
  std::thread thread;
  std::atomic_bool stopping{false};
  std::mutex mutex;
  std::vector<float> values;
};

bool is_f(const paused_ws_client::frame& f)
{
  return f.opcode != 0x9 && f.payload.size() == 12
         && f.payload.compare(0, 8, std::string("/f\0\0,f\0\0", 8)) == 0;
}
}

TEST_CASE("test_oscquery_stream_starts_under_steady_traffic", "[oscquery]")
{
  // A value every 2 ms, and a round trip of 10 ms: there is always a value
  // between a ping and its pong. The client answers its pings, and the values
  // reach it over UDP
  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  const uint16_t osc = asio ? 1835 : 1834, ws = asio ? 5835 : 5834;
  const uint16_t udp = asio ? 10832 : 10831;
  exposed_device d{asio, osc, ws};
  recording_sink sink{udp};
  paused_ws_client c{ws};
  REQUIRE(c.connected);

  std::atomic_bool done{false};
  std::thread pusher{[&] {
    float v = 0.f;
    while(!done)
    {
      d.f->push_value(v += 1.f);
      std::this_thread::sleep_for(2ms);
    }
  }};
  struct stop_pusher
  {
    std::atomic_bool& done;
    std::thread& t;
    ~stop_pusher()
    {
      done = true;
      t.join();
    }
  } stopper{done, pusher};

  c.send_text(start_streaming(udp));
  paused_ws_client::frame f;
  const auto deadline = clock_type::now() + 5s;
  while(sink.received().empty() && c.read_frame(f, deadline))
  {
    if(f.opcode == 0x9)
    {
      // The round trip of a client on another machine
      std::this_thread::sleep_for(10ms);
      c.send_frame(0xA, f.payload);
    }
  }
  CHECK(!sink.received().empty());
}

TEST_CASE("test_oscquery_stream_full_queue", "[oscquery]")
{
  // The client answers no ping: past what the queue holds, the values go over
  // the WebSocket, those that waited first, all in their order
  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  const uint16_t osc = asio ? 1837 : 1836, ws = asio ? 5837 : 5836;
  const uint16_t udp = asio ? 10834 : 10833;
  exposed_device d{asio, osc, ws};
  recording_sink sink{udp};
  paused_ws_client c{ws};
  REQUIRE(c.connected);

  c.send_text(start_streaming(udp));
  std::string ping;
  REQUIRE(next_ping(c, ping));

  const int values = int(ossia::oscquery::stream_queue::slot_count) + 50;
  for(int i = 0; i < values; i++)
    d.f->push_value(float(i));

  std::vector<float> on_ws;
  paused_ws_client::frame f;
  const auto deadline = clock_type::now() + 5s;
  while(int(on_ws.size()) < values && c.read_frame(f, deadline))
    if(is_f(f))
      on_ws.push_back(recording_sink::decode(f.payload.data() + 8));
  REQUIRE(int(on_ws.size()) == values);
  for(int i = 0; i < values; i++)
    CHECK(on_ws[i] == float(i));
  CHECK(sink.received().empty());
}

TEST_CASE("test_oscquery_stream_order_around_its_ping", "[oscquery]")
{
  // Before START over the WebSocket, between the ping and its pong waiting,
  // then over UDP at the pong: in their order, and none twice
  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  const uint16_t osc = asio ? 1839 : 1838, ws = asio ? 5839 : 5838;
  const uint16_t udp = asio ? 10836 : 10835;
  exposed_device d{asio, osc, ws};
  recording_sink sink{udp};
  paused_ws_client c{ws};
  REQUIRE(c.connected);
  REQUIRE(d.wait_for_client());

  for(int i = 0; i < 10; i++)
    d.f->push_value(float(i));
  c.send_text(start_streaming(udp));

  std::vector<float> on_ws;
  std::string ping;
  paused_ws_client::frame f;
  const auto deadline = clock_type::now() + 5s;
  while(ping.empty() && c.read_frame(f, deadline))
  {
    if(f.opcode == 0x9)
      ping = f.payload;
    else if(is_f(f))
      on_ws.push_back(recording_sink::decode(f.payload.data() + 8));
  }
  REQUIRE(!ping.empty());
  REQUIRE(on_ws.size() == 10);

  for(int i = 10; i < 20; i++)
    d.f->push_value(float(i));
  c.send_frame(0xA, ping);
  REQUIRE(sink.wait_for(10, 3000ms));
  for(int i = 20; i < 25; i++)
    d.f->push_value(float(i));
  REQUIRE(sink.wait_for(15, 3000ms));

  const auto udp_values = sink.received();
  REQUIRE(udp_values.size() == 15);
  for(int i = 0; i < 15; i++)
    CHECK(udp_values[i] == float(10 + i));
  for(int i = 0; i < 10; i++)
    CHECK(on_ws[i] == float(i));
}

TEST_CASE("test_oscquery_stream_pushes_allocate_nothing", "[oscquery]")
{
  // While its values wait for the stream, and once they go over UDP, a push
  // allocates nothing on the thread that pushes
#if defined(OSSIA_TEST_SANITIZED)
  SKIP("operator new belongs to the sanitizer");
#endif
  // In a debug build of Microsoft's library, every std::string allocates a
  // proxy when it is made: the legacy server makes one for each push
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
  constexpr bool count_allocations = false;
#else
  constexpr bool count_allocations = true;
#endif
  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  const uint16_t osc = asio ? 1841 : 1840, ws = asio ? 5841 : 5840;
  const uint16_t udp = asio ? 10838 : 10837;
  exposed_device d{asio, osc, ws};
  recording_sink sink{udp};
  paused_ws_client c{ws};
  REQUIRE(c.connected);
  d.f->push_value(0.f);

  c.send_text(start_streaming(udp));
  std::string ping;
  REQUIRE(next_ping(c, ping));

  allocations = 0;
  counting_allocations = true;
  for(int i = 1; i <= 100; i++)
    d.f->push_value(float(i));
  counting_allocations = false;
  if(asio || count_allocations)
    CHECK(allocations == 0);

  c.send_frame(0xA, ping);
  REQUIRE(sink.wait_for(100, 3000ms));

  allocations = 0;
  counting_allocations = true;
  for(int i = 101; i <= 200; i++)
    d.f->push_value(float(i));
  counting_allocations = false;
  if(asio || count_allocations)
    CHECK(allocations == 0);
  CHECK(sink.wait_for(200, 3000ms));
}

namespace
{
// "/f 2.0" as another controller sends it to the server's OSC port
void send_f_from_elsewhere(uint16_t osc_port, float v)
{
  char msg[12] = {'/', 'f', 0, 0, ',', 'f', 0, 0};
  uint32_t bits;
  std::memcpy(&bits, &v, 4);
  for(int i = 0; i < 4; i++)
    msg[8 + i] = char(bits >> (24 - 8 * i));
  boost::asio::io_context io;
  boost::asio::ip::udp::socket s{io, boost::asio::ip::udp::v4()};
  s.send_to(
      boost::asio::buffer(msg), {boost::asio::ip::make_address("127.0.0.1"), osc_port});
}
}

TEST_CASE("test_oscquery_stream_echo_while_it_starts", "[oscquery]")
{
  // A local value waits for the stream, then another controller sends a newer
  // one, which the server echoes: the client gets them in that order
  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  const uint16_t osc = asio ? 1843 : 1842, ws = asio ? 5843 : 5842;
  const uint16_t udp = asio ? 10840 : 10839;
  exposed_device d{asio, osc, ws};
  d.device->set_echo(true);
  recording_sink sink{udp};
  paused_ws_client c{ws};
  REQUIRE(c.connected);

  c.send_text(start_streaming(udp));
  std::string ping;
  REQUIRE(next_ping(c, ping));

  d.f->push_value(1.f);
  send_f_from_elsewhere(osc, 2.f);
  const auto until = clock_type::now() + 3s;
  while(d.f->value() != ossia::value{2.f} && clock_type::now() < until)
    std::this_thread::sleep_for(1ms);
  REQUIRE(d.f->value() == ossia::value{2.f});

  c.send_frame(0xA, ping);
  // What went over the WebSocket comes before what goes over UDP
  std::vector<float> on_ws;
  paused_ws_client::frame f;
  const auto deadline = clock_type::now() + 3s;
  while(on_ws.size() + sink.received().size() < 2 && clock_type::now() < deadline)
  {
    if(c.read_frame(f, clock_type::now() + 10ms))
    {
      if(f.opcode == 0x9)
        c.send_frame(0xA, f.payload);
      else if(is_f(f))
        on_ws.push_back(recording_sink::decode(f.payload.data() + 8));
    }
  }
  auto all = on_ws;
  for(float v : sink.received())
    all.push_back(v);
  CHECK(all == std::vector<float>{1.f, 2.f});
}

TEST_CASE("test_oscquery_stream_critical_value_while_it_starts", "[oscquery]")
{
  // A value waits for the stream, then the same parameter goes over the
  // WebSocket: its critical flag set, or, with the asio server, all values
  // forced over it as a cue's recall does. What waited comes first, and
  // nothing older comes after
  const bool asio = GENERATE(false, true);
  const bool forced = GENERATE(false, true);
  if(forced && !asio)
    return;
  INFO((asio ? "asio server" : "server") << (forced ? ", forced" : ", critical"));
  const uint16_t osc = asio ? (forced ? 1847 : 1845) : 1844;
  const uint16_t ws = asio ? (forced ? 5847 : 5845) : 5844;
  const uint16_t udp = asio ? (forced ? 10843 : 10842) : 10841;
  exposed_device d{asio, osc, ws};
  recording_sink sink{udp};
  paused_ws_client c{ws};
  REQUIRE(c.connected);

  c.send_text(start_streaming(udp));
  std::string ping;
  REQUIRE(next_ping(c, ping));

  d.f->push_value(1.f);
  if(forced)
  {
    d.asio_server->set_force_ws(true);
    d.f->push_value(2.f);
    d.asio_server->set_force_ws(false);
  }
  else
  {
    ossia::net::set_critical(d.f->get_node(), true);
    d.f->push_value(2.f);
    ossia::net::set_critical(d.f->get_node(), false);
  }

  // The client reads and answers its pings until the stream is open
  std::vector<float> order;
  paused_ws_client::frame f;
  const auto deadline = clock_type::now() + 3s;
  while(order.size() < 2 && c.read_frame(f, deadline))
  {
    if(f.opcode == 0x9)
      c.send_frame(0xA, f.payload);
    else if(is_f(f))
      order.push_back(recording_sink::decode(f.payload.data() + 8));
  }
  REQUIRE(order == std::vector<float>{1.f, 2.f});
  const auto settle = clock_type::now() + 300ms;
  while(c.read_frame(f, settle))
    if(f.opcode == 0x9)
      c.send_frame(0xA, f.payload);
  CHECK(sink.received().empty());
}

namespace
{
// A client whose UDP socket, with the default receive buffer of Linux,
// reads nothing until it is asked to
struct busy_udp_client
{
  explicit busy_udp_client(uint16_t port)
      : socket{io, {boost::asio::ip::make_address("127.0.0.1"), port}}
  {
#if defined(__linux__)
    // Linux doubles what it is given, and asio halves what it reads
    int size = 212992 / 2;
    ::setsockopt(socket.native_handle(), SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
    socklen_t len = sizeof(size);
    ::getsockopt(socket.native_handle(), SOL_SOCKET, SO_RCVBUF, &size, &len);
    buffer = size;
#endif
  }

  // The number at the start of each datagram's argument, in their order
  std::vector<int> read_all()
  {
    std::vector<int> numbers;
    socket.non_blocking(true);
    char buf[2048];
    for(;;)
    {
      boost::system::error_code ec;
      const auto n = socket.receive(boost::asio::buffer(buf), 0, ec);
      if(ec)
        return numbers;
      numbers.push_back(number_of({buf, n}));
    }
  }

  // /f carries a float, /text a string that starts with a number
  static int number_of(std::string_view osc)
  {
    if(osc.starts_with(std::string_view{"/f\0\0,f\0\0", 8}) && osc.size() == 12)
      return int(recording_sink::decode(osc.data() + 8));
    if(osc.starts_with(std::string_view{"/text\0\0\0,s\0\0", 12}))
      return std::atoi(osc.data() + 12);
    return -1;
  }

  boost::asio::io_context io;
  boost::asio::ip::udp::socket socket;
  int buffer{};
};

// A ping of the client and its pong: what the server did on reading the
// frames before it is done
bool round_trip(paused_ws_client& c, std::vector<int>& on_ws)
{
  c.send_frame(0x9, "rt");
  paused_ws_client::frame f;
  while(c.read_frame(f, clock_type::now() + 3s))
  {
    if(f.opcode == 0xA && f.payload == "rt")
      return true;
    if(f.opcode != 0x9 && f.opcode != 0xA)
      on_ws.push_back(busy_udp_client::number_of(f.payload));
  }
  return false;
}
}

TEST_CASE("test_oscquery_stream_server_crossing_answer_while_it_starts", "[oscquery]")
{
  // A local value waits for the stream, and the client writes another one,
  // which crossed it: the answer of set_crossing_window comes after the value
  // that waits, and the client ends on the value of the server
  const uint16_t osc = 1853, ws = 5853, udp = 10847;
  exposed_device d{false, osc, ws};
  d.server->set_crossing_window(10s);
  recording_sink sink{udp};
  paused_ws_client c{ws};
  REQUIRE(c.connected);

  c.send_text(start_streaming(udp));
  std::string ping;
  REQUIRE(next_ping(c, ping));

  d.f->push_value(1.f);
  // "/f 2.0", over the WebSocket, which identifies the client
  c.send_frame(0x2, std::string("/f\0\0,f\0\0\x40\0\0\0", 12));
  const auto until = clock_type::now() + 3s;
  while(d.f->value() != ossia::value{2.f} && clock_type::now() < until)
    std::this_thread::sleep_for(1ms);
  REQUIRE(d.f->value() == ossia::value{2.f});

  c.send_frame(0xA, ping);
  // What went over the WebSocket comes before what goes over UDP
  std::vector<float> on_ws;
  paused_ws_client::frame f;
  const auto deadline = clock_type::now() + 3s;
  while(on_ws.size() + sink.received().size() < 2 && clock_type::now() < deadline)
  {
    if(c.read_frame(f, clock_type::now() + 10ms))
    {
      if(f.opcode == 0x9)
        c.send_frame(0xA, f.payload);
      else if(is_f(f))
        on_ws.push_back(recording_sink::decode(f.payload.data() + 8));
    }
  }
  auto all = on_ws;
  for(float v : sink.received())
    all.push_back(v);
  CHECK(all == std::vector<float>{1.f, 2.f});
}

TEST_CASE("test_oscquery_stream_burst_fits_a_receive_buffer", "[oscquery]")
{
  // At the pong, what waited reaches UDP at once. A client that reads nothing
  // meanwhile, with the default receive buffer of Linux, gets all of it: what
  // would not fit goes over the WebSocket instead
#if !defined(__linux__)
  SKIP("the charge of a datagram is measured on Linux");
#endif
  const bool asio = GENERATE(false, true);
  const bool texts = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  INFO((texts ? "texts of 900 bytes" : "floats"));
  const uint16_t osc = asio ? 1849 : 1848, ws = asio ? 5849 : 5848;
  const uint16_t udp = asio ? 10845 : 10844;
  exposed_device d{asio, osc, ws};
  busy_udp_client busy{udp};
  REQUIRE(busy.buffer == 212992);
  paused_ws_client c{ws};
  REQUIRE(c.connected);
  REQUIRE(d.wait_for_client());

  c.send_text(start_streaming(udp));
  std::string ping;
  REQUIRE(next_ping(c, ping));
  const int values = int(ossia::oscquery::stream_queue::slot_count);
  for(int i = 0; i < values; i++)
  {
    if(texts)
    {
      std::string t = std::to_string(i);
      t.resize(900, ' ');
      d.text->push_value(t);
    }
    else
      d.f->push_value(float(i));
  }
  c.send_frame(0xA, ping);
  std::vector<int> on_ws;
  REQUIRE(round_trip(c, on_ws));

  const auto on_udp = busy.read_all();
  // Past the charge, the values that waited again, for a ping that has no
  // pong, come over the WebSocket within its time
  paused_ws_client::frame f;
  const auto deadline = clock_type::now() + 3s;
  while(on_ws.size() + on_udp.size() < std::size_t(values) && c.read_frame(f, deadline))
    if(f.opcode != 0x9 && f.opcode != 0xA)
      on_ws.push_back(busy_udp_client::number_of(f.payload));
  INFO("over UDP: " << on_udp.size() << ", over the WebSocket: " << on_ws.size());
  if(!texts)
    CHECK(on_ws.empty());
  std::vector<int> all = on_ws;
  all.insert(all.end(), on_udp.begin(), on_udp.end());
  std::vector<int> expected(values);
  for(int i = 0; i < values; i++)
    expected[i] = i;
  CHECK(all == expected);
}
