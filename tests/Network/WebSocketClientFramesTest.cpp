#include "WebSocketTestPeer.hpp"
#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/network/sockets/websocket_client_beast.hpp>

#include <boost/asio/read_until.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/websocket/detail/hybi13.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
using namespace ossia::net;
using ossia::test::pump_until;

namespace
{
namespace asio = boost::asio;
using tcp = asio::ip::tcp;

enum class length_encoding
{
  shortest,
  extended16,
  extended64
};

std::string frame(
    uint8_t first, std::string_view payload,
    length_encoding enc = length_encoding::shortest, bool masked = false)
{
  std::string f;
  f.push_back(char(first));
  const uint64_t n = payload.size();
  if(enc == length_encoding::shortest)
    enc = n < 126     ? enc
          : n < 65536 ? length_encoding::extended16
                      : length_encoding::extended64;
  const uint8_t m = masked ? 0x80 : 0;
  switch(enc)
  {
    case length_encoding::shortest:
      f.push_back(char(m | n));
      break;
    case length_encoding::extended16:
      f.push_back(char(m | 126));
      f.push_back(char(n >> 8));
      f.push_back(char(n & 0xff));
      break;
    case length_encoding::extended64:
      f.push_back(char(m | 127));
      for(int i = 7; i >= 0; i--)
        f.push_back(char((n >> (8 * i)) & 0xff));
      break;
  }
  if(masked)
  {
    const char key[4] = {0x11, 0x22, 0x33, 0x44};
    f.append(key, 4);
    for(std::size_t i = 0; i < n; i++)
      f.push_back(char(payload[i] ^ key[i % 4]));
  }
  else
  {
    f.append(payload);
  }
  return f;
}

std::string binary(std::string_view p)
{
  return frame(0x82, p);
}
std::string text(std::string_view p)
{
  return frame(0x81, p);
}
std::string ping(std::string_view p)
{
  return frame(0x89, p);
}
std::string close_frame(uint16_t code)
{
  const char p[2] = {char(code >> 8), char(code & 0xff)};
  return frame(0x88, std::string_view{p, 2});
}

struct client_frame
{
  int opcode{};
  std::string payload;
  bool masked{};
  uint32_t key{};
  bool fin{};
};

std::vector<client_frame>
parse_client_frames(std::string_view s, std::size_t* consumed = nullptr)
{
  std::vector<client_frame> res;
  std::size_t i = 0;
  while(s.size() - i >= 2)
  {
    const auto b0 = uint8_t(s[i]), b1 = uint8_t(s[i + 1]);
    std::size_t pos = i + 2;
    uint64_t len = b1 & 0x7f;
    if(len == 126)
    {
      if(s.size() < pos + 2)
        break;
      len = (uint64_t(uint8_t(s[pos])) << 8) | uint8_t(s[pos + 1]);
      pos += 2;
    }
    else if(len == 127)
    {
      if(s.size() < pos + 8)
        break;
      len = 0;
      for(int k = 0; k < 8; k++)
        len = (len << 8) | uint8_t(s[pos + k]);
      pos += 8;
    }
    char key[4]{};
    if(b1 & 0x80)
    {
      if(s.size() < pos + 4)
        break;
      std::copy_n(s.data() + pos, 4, key);
      pos += 4;
    }
    if(s.size() < pos + len)
      break;
    client_frame f{
        b0 & 0x0f, std::string(s.substr(pos, len)), bool(b1 & 0x80), 0, bool(b0 & 0x80)};
    std::memcpy(&f.key, key, 4);
    for(std::size_t k = 0; k < f.payload.size(); k++)
      f.payload[k] ^= key[k % 4];
    res.push_back(std::move(f));
    i = pos + len;
  }
  if(consumed)
    *consumed = i;
  return res;
}

uint16_t close_code_of(const std::vector<client_frame>& frames)
{
  for(auto& f : frames)
    if(f.opcode == 8 && f.payload.size() >= 2)
      return uint16_t((uint8_t(f.payload[0]) << 8) | uint8_t(f.payload[1]));
  return 0;
}

//! Answers one opening handshake, then writes the 101 response and `frames` in
//! writes of `chunks` bytes (cycled; one write if empty, paced if `pace`), then
//! records what the client sends until it closes. After the client's close
//! frame it shuts its side down, as a server ends the closing handshake.
//! With `close_after`, it sends a close frame once it received that many frames.
struct scripted_server
{
  explicit scripted_server(
      std::string frames, std::vector<std::size_t> chunks = {}, bool pace = false,
      std::size_t close_after = 0, bool read_while_writing = false)
      : m_frames{std::move(frames)}
      , m_chunks{std::move(chunks)}
      , m_pace{pace}
      , m_close_after{close_after}
      , m_read_while_writing{read_while_writing}
  {
    asio::co_spawn(ioc, serve(), asio::detached);
    thread = std::thread{[this] { ioc.run(); }};
  }

  ~scripted_server()
  {
    ioc.stop();
    thread.join();
  }

  uint16_t port() const { return acceptor.local_endpoint().port(); }

  std::vector<client_frame> received() const
  {
    std::lock_guard l{mutex};
    return m_parsed;
  }

  std::size_t received_count() const
  {
    std::lock_guard l{mutex};
    return m_parsed.size() - (m_fragmented ? 1 : 0);
  }

  std::atomic_bool client_gone{false};

private:
  asio::awaitable<void> serve()
  {
    auto [ec, accepted] = co_await acceptor.async_accept(asio::as_tuple(asio::use_awaitable));
    if(ec)
      co_return;
    auto sp = std::make_shared<tcp::socket>(std::move(accepted));
    auto& s = *sp;
    s.set_option(tcp::no_delay{true});

    std::string req;
    auto [ec2, n] = co_await asio::async_read_until(
        s, asio::dynamic_buffer(req), "\r\n\r\n", asio::as_tuple(asio::use_awaitable));
    if(ec2)
      co_return;
    const std::string_view field = "Sec-WebSocket-Key: ";
    const auto k = req.find(field);
    if(k == std::string::npos)
      co_return;
    const auto key_begin = k + field.size();
    const auto key = req.substr(key_begin, req.find("\r\n", key_begin) - key_begin);
    boost::beast::websocket::detail::sec_ws_accept_type accept;
    boost::beast::websocket::detail::make_sec_ws_accept(accept, key);

    std::string out
        = "HTTP/1.1 101 Switching Protocols\r\n"
          "Upgrade: websocket\r\n"
          "Connection: upgrade\r\n"
          "Sec-WebSocket-Accept: ";
    out.append(accept.data(), accept.size());
    out += "\r\n\r\n";
    out += m_frames;

    if(m_read_while_writing)
      asio::co_spawn(ioc, write_frames(sp, std::move(out)), asio::detached);
    else if(!co_await write_frames(sp, std::move(out)))
      co_return;

    char buf[4096];
    bool close_written = false;
    for(;;)
    {
      auto [er, nr] = co_await s.async_read_some(
          asio::buffer(buf), asio::as_tuple(asio::use_awaitable));
      bool client_closed = false;
      {
        std::lock_guard l{mutex};
        m_received.append(buf, nr);
        std::size_t used = 0;
        for(auto& f : parse_client_frames(m_received, &used))
        {
          client_closed |= f.opcode == 8;
          if(f.opcode == 0 && m_fragmented)
          {
            auto& m = m_parsed[*m_fragmented];
            m.payload += f.payload;
            m.masked &= f.masked;
            if(f.fin)
              m_fragmented.reset();
            continue;
          }
          if((f.opcode == 1 || f.opcode == 2) && !f.fin)
            m_fragmented = m_parsed.size();
          m_parsed.push_back(std::move(f));
        }
        m_received.erase(0, used);
      }
      if(er)
        break;
      if(client_closed)
      {
        boost::system::error_code ignored;
        s.shutdown(tcp::socket::shutdown_send, ignored);
      }
      else if(m_close_after > 0 && !close_written && received_count() >= m_close_after)
      {
        close_written = true;
        const auto f = close_frame(1000);
        auto [ew, nw] = co_await asio::async_write(
            s, asio::buffer(f), asio::as_tuple(asio::use_awaitable));
        if(ew)
          break;
      }
    }
    client_gone = true;
  }

  asio::awaitable<bool> write_frames(std::shared_ptr<tcp::socket> sp, std::string out)
  {
    auto& s = *sp;
    asio::steady_timer timer{ioc};
    std::size_t off = 0, i = 0;
    while(off < out.size())
    {
      const auto c = m_chunks.empty()
                         ? out.size() - off
                         : std::min(m_chunks[i++ % m_chunks.size()], out.size() - off);
      auto [ew, nw] = co_await asio::async_write(
          s, asio::buffer(out.data() + off, c), asio::as_tuple(asio::use_awaitable));
      if(ew)
        co_return false;
      off += c;
      if(m_pace)
      {
        timer.expires_after(200us);
        co_await timer.async_wait(asio::as_tuple(asio::use_awaitable));
      }
    }
    co_return true;
  }

  asio::io_context ioc;
  tcp::acceptor acceptor{ioc, tcp::endpoint{asio::ip::address_v4::loopback(), 0}};
  std::thread thread;
  std::string m_frames;
  std::vector<std::size_t> m_chunks;
  bool m_pace{};
  std::size_t m_close_after{};
  bool m_read_while_writing{};
  mutable std::mutex mutex;
  std::string m_received;
  std::vector<client_frame> m_parsed;
  std::optional<std::size_t> m_fragmented;
};

struct message
{
  ws_opcode opcode{};
  std::string data;
  bool operator==(const message&) const = default;
};

struct recording_client
{
  explicit recording_client(asio::io_context& ctx)
      : client{
            ctx, ws_client_message_handler{
                     [this](const ws_connection_handle&, ws_opcode op, std::string& m) {
                       messages.push_back({op, m});
                       if(on_message)
                         on_message();
                     }}}
  {
    client.on_open.connect<&recording_client::opened>(*this);
    client.on_close.connect<&recording_client::closed>(*this);
    client.on_fail.connect<&recording_client::failed>(*this);
  }

  void opened() { open++; }
  void closed()
  {
    close++;
    messages_at_close = messages.size();
  }
  void failed() { fail++; }

  void connect(uint16_t port)
  {
    client.connect("ws://127.0.0.1:" + std::to_string(port));
  }

  std::vector<message> messages;
  std::function<void()> on_message;
  int open{}, close{}, fail{};
  std::size_t messages_at_close{};
  websocket_client_beast client;
};

std::string payload(std::size_t n, std::size_t seed)
{
  std::string s(n, '\0');
  for(std::size_t i = 0; i < n; i++)
    s[i] = char('a' + (i * 7 + seed) % 26);
  return s;
}
}

TEST_CASE(
    "ws client: messages of every length arrive in order and intact, however the "
    "bytes are split",
    "[ws][client][frames]")
{
  std::vector<message> expected;
  std::string frames;
  auto add = [&](bool is_text, std::string p) {
    frames += is_text ? text(p) : binary(p);
    expected.push_back({is_text ? ws_opcode::text : ws_opcode::binary, std::move(p)});
  };
  std::size_t seed = 0;
  for(std::size_t n : {0, 1, 2, 125, 126, 127, 1000, 65535, 65536, 65537, 70000, 200000})
  {
    add(false, payload(n, seed++));
    add(true, payload(n, seed++));
  }
  for(int i = 0; i < 3000; i++)
    add(i % 7 == 0, payload((i * 37) % 300, seed++));

  std::vector<std::size_t> chunks;
  bool pace = false;
  SECTION("in one write, with the 101 response") { }
  SECTION("in writes of odd sizes")
  {
    chunks = {1, 2, 3, 5, 7, 11, 13, 4096, 65537};
  }
  SECTION("in paced writes that split frame headers")
  {
    frames.clear();
    expected.clear();
    for(std::size_t n : {0, 5, 125, 126, 300, 65535, 65536, 70000})
    {
      add(false, payload(n, seed++));
      add(true, payload(n, seed++));
    }
    chunks = {1, 1, 1, 2, 3, 1, 9, 1, 1, 4, 1, 1, 1, 1, 1, 1, 1, 1, 1, 8192};
    pace = true;
  }

  scripted_server server{frames, chunks, pace};
  asio::io_context ctx;
  recording_client c{ctx};
  c.connect(server.port());
  REQUIRE(pump_until(ctx, [&] {
    return c.messages.size() >= expected.size() || c.close > 0;
  }, 20000ms));
  CHECK(c.close == 0);
  REQUIRE(c.messages.size() == expected.size());
  for(std::size_t i = 0; i < expected.size(); i++)
  {
    INFO("message " << i);
    REQUIRE(c.messages[i] == expected[i]);
  }

  c.client.stop();
  REQUIRE(pump_until(ctx, [&] { return server.client_gone.load(); }));
  CHECK(close_code_of(server.received()) == 1000);
}

TEST_CASE(
    "ws client: pings between buffered frames are answered and the order is kept",
    "[ws][client][frames]")
{
  const std::string frames = binary("a") + ping("p1") + binary("b") + text("c")
                             + ping("p2") + binary("d") + frame(0x02, "x") + ping("p3")
                             + frame(0x80, "y") + binary("e");
  scripted_server server{frames};
  asio::io_context ctx;
  recording_client c{ctx};
  c.connect(server.port());

  const std::vector<message> expected{
      {ws_opcode::binary, "a"}, {ws_opcode::binary, "b"},  {ws_opcode::text, "c"},
      {ws_opcode::binary, "d"}, {ws_opcode::binary, "xy"}, {ws_opcode::binary, "e"}};
  auto pongs = [&] {
    std::vector<std::string> res;
    for(auto& f : server.received())
      if(f.opcode == 0xA)
        res.push_back(f.payload);
    return res;
  };
  REQUIRE(pump_until(
      ctx, [&] { return c.messages.size() >= expected.size() && pongs().size() >= 3; }));
  CHECK(c.messages == expected);
  CHECK(pongs() == std::vector<std::string>{"p1", "p2", "p3"});
  CHECK(c.close == 0);
}

TEST_CASE(
    "ws client: a frame over the size limit after buffered frames closes the "
    "connection",
    "[ws][client][frames][limits]")
{
  std::string frames;
  for(int i = 0; i < 20; i++)
    frames += binary(payload(100, i));
  std::size_t big = 0;
  SECTION("16-bit length")
  {
    big = 1001;
  }
  SECTION("64-bit length")
  {
    big = 70000;
  }
  frames += binary(payload(big, 99)) + binary("late");

  scripted_server server{frames};
  asio::io_context ctx;
  recording_client c{ctx};
  c.client.set_read_message_max(1000);
  c.connect(server.port());
  REQUIRE(pump_until(ctx, [&] { return c.close > 0; }));
  CHECK(c.messages.size() == 20);
  CHECK(c.messages_at_close == 20);
  REQUIRE(pump_until(ctx, [&] { return close_code_of(server.received()) != 0; }));
  CHECK(close_code_of(server.received()) == 1009);
}

TEST_CASE(
    "ws client: an invalid frame after buffered frames closes the connection",
    "[ws][client][frames]")
{
  std::string frames;
  for(int i = 0; i < 5; i++)
    frames += binary(payload(10, i));
  SECTION("masked by the server")
  {
    frames += frame(0x82, "bad", length_encoding::shortest, true);
  }
  SECTION("16-bit length that fits in 7 bits")
  {
    frames += frame(0x82, "bad", length_encoding::extended16);
  }
  SECTION("64-bit length that fits in 16 bits")
  {
    frames += frame(0x82, payload(300, 0), length_encoding::extended64);
  }
  SECTION("reserved bit")
  {
    frames += frame(0xC2, "bad");
  }
  SECTION("reserved opcode")
  {
    frames += frame(0x83, "bad");
  }
  SECTION("continuation without a message")
  {
    frames += frame(0x80, "bad");
  }
  frames += binary("late");

  scripted_server server{frames};
  asio::io_context ctx;
  recording_client c{ctx};
  c.connect(server.port());
  REQUIRE(pump_until(ctx, [&] { return c.close > 0; }));
  CHECK(c.messages.size() == 5);
  REQUIRE(pump_until(ctx, [&] { return close_code_of(server.received()) != 0; }));
  CHECK(close_code_of(server.received()) == 1002);
}

TEST_CASE(
    "ws client: every message before a close frame is received before on_close",
    "[ws][client][frames]")
{
  std::string frames;
  for(int i = 0; i < 500; i++)
    frames += binary(payload(i % 50, i));
  frames += close_frame(1000) + binary("late");

  scripted_server server{frames};
  asio::io_context ctx;
  recording_client c{ctx};
  c.connect(server.port());
  REQUIRE(pump_until(ctx, [&] { return c.close > 0; }));
  CHECK(c.messages.size() == 500);
  CHECK(c.messages_at_close == 500);
}

TEST_CASE(
    "ws client: stop() from the message handler ends a buffered burst",
    "[ws][client][frames][lifetime]")
{
  std::string frames;
  for(int i = 0; i < 200; i++)
    frames += binary(payload(8, i));

  scripted_server server{frames};
  asio::io_context ctx;
  recording_client c{ctx};
  c.on_message = [&] {
    if(c.messages.size() == 5)
      c.client.stop();
  };
  c.connect(server.port());
  REQUIRE(pump_until(ctx, [&] { return server.client_gone.load(); }));
  CHECK(c.messages.size() == 5);
  CHECK(close_code_of(server.received()) == 1000);
}

TEST_CASE(
    "ws client: a message sent from another thread goes out during a long buffered "
    "burst",
    "[ws][client][frames]")
{
  constexpr int count = 20000;
  constexpr int bound = 2000;
  bool is_text = false;
  SECTION("binary frames") { }
  SECTION("text frames")
  {
    is_text = true;
  }
  std::string frames;
  for(int i = 0; i < count; i++)
  {
    const auto p = payload(40, i);
    frames += is_text ? text(p) : binary(p);
  }

  scripted_server server{frames, {}, false, 0, true};
  asio::io_context ctx;
  recording_client c{ctx};
  std::atomic_int delivered{0};
  std::atomic_int delivered_at_send{-1};
  int delivered_at_arrival = -1;
  c.on_message = [&] {
    delivered = int(c.messages.size());
    if(delivered_at_arrival < 0 && delivered_at_send >= 0 && !server.received().empty())
      delivered_at_arrival = delivered;
    const auto until = std::chrono::steady_clock::now() + 20us;
    while(std::chrono::steady_clock::now() < until)
      ;
  };

  std::thread sender{[&] {
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    while(delivered < 1 && std::chrono::steady_clock::now() < deadline)
      std::this_thread::yield();
    delivered_at_send = delivered.load();
    c.client.send_message("from another thread");
  }};

  c.connect(server.port());
  const bool all = pump_until(ctx, [&] { return delivered >= count; }, 30000ms);
  sender.join();
  REQUIRE(all);
  REQUIRE(pump_until(ctx, [&] { return !server.received().empty(); }));
  CHECK(server.received().front().payload == "from another thread");

  INFO("delivered when sent: " << delivered_at_send << ", when it reached the server: "
                               << delivered_at_arrival);
  REQUIRE(delivered_at_send >= 1);
  REQUIRE(delivered_at_send < count / 2);
  REQUIRE(delivered_at_arrival > 0);
  CHECK(delivered_at_arrival - delivered_at_send < bound);
}

namespace
{
std::string tagged(int sender, int index, std::size_t n)
{
  auto s = std::to_string(sender) + ":" + std::to_string(index) + ":";
  if(n > s.size())
    s += payload(n - s.size(), std::size_t(sender * 100003 + index));
  return s;
}

std::size_t sent_length(int index)
{
  static constexpr std::size_t lengths[]{0,   1,     2,     125,   126,   127,    1000,
                                         4096, 65535, 65536, 65537, 70000, 200000};
  if(index % 50 < int(std::size(lengths)))
    return lengths[index % 50];
  return std::size_t(index * 37) % 300;
}

void check_from_senders(
    const std::vector<client_frame>& frames, int senders, int per_sender)
{
  std::vector<int> next(senders, 0);
  std::size_t data_frames = 0;
  for(auto& f : frames)
  {
    if(f.opcode != 1 && f.opcode != 2)
      continue;
    ++data_frames;
    REQUIRE(f.masked);
    REQUIRE(f.key != 0);
    const auto c1 = f.payload.find(':');
    REQUIRE(c1 != std::string::npos);
    const int sender = std::stoi(f.payload.substr(0, c1));
    REQUIRE(sender >= 0);
    REQUIRE(sender < senders);
    const int index = next[sender]++;
    INFO("sender " << sender << " message " << index);
    REQUIRE(f.payload == tagged(sender, index, sent_length(index)));
    CHECK(f.opcode == (index % 2 ? 2 : 1));
  }
  CHECK(data_frames == std::size_t(senders * per_sender));
  for(int s = 0; s < senders; s++)
    CHECK(next[s] == per_sender);
}

//! Waits until `count()` reaches `target`; false once it stalls for `stall`
template <typename F>
bool wait_for_progress(F count, std::size_t target, std::chrono::milliseconds stall = 5000ms)
{
  auto last = count();
  auto changed = std::chrono::steady_clock::now();
  while(last < target)
  {
    std::this_thread::sleep_for(1ms);
    const auto now = count();
    if(now != last)
    {
      last = now;
      changed = std::chrono::steady_clock::now();
    }
    else if(std::chrono::steady_clock::now() - changed > stall)
    {
      return false;
    }
  }
  return true;
}

//! Runs `ctx` until `done()`; false once `count()` stalls for `stall`
template <typename Done, typename F>
bool pump_while_progress(
    asio::io_context& ctx, Done done, F count, std::chrono::milliseconds stall = 5000ms)
{
  auto last = count();
  auto changed = std::chrono::steady_clock::now();
  auto guard = asio::make_work_guard(ctx);
  while(!done())
  {
    if(ctx.stopped())
      ctx.restart();
    ctx.run_for(5ms);
    const auto now = count();
    if(now != last)
    {
      last = now;
      changed = std::chrono::steady_clock::now();
    }
    else if(std::chrono::steady_clock::now() - changed > stall)
    {
      return false;
    }
  }
  return true;
}

void send_from(websocket_client_beast& c, int sender, int index)
{
  const auto m = tagged(sender, index, sent_length(index));
  if(index % 2)
    c.send_binary_message(m);
  else
    c.send_message(m);
}
}

TEST_CASE(
    "ws client: messages sent from several threads arrive masked, intact and in "
    "order",
    "[ws][client][frames][send]")
{
  constexpr int senders = 4;
  constexpr int per_sender = 600;
  scripted_server server{""};
  asio::io_context ctx;
  recording_client c{ctx};
  c.connect(server.port());
  REQUIRE(pump_until(ctx, [&] { return c.open > 0; }));

  auto received = [&] { return server.received_count(); };
  std::thread runner{[&] {
    pump_while_progress(ctx, [&] { return server.client_gone.load(); }, received);
  }};
  std::vector<std::thread> threads;
  for(int s = 0; s < senders; s++)
    threads.emplace_back([&, s] {
      for(int i = 0; i < per_sender; i++)
        send_from(c.client, s, i);
    });
  for(auto& t : threads)
    t.join();

  wait_for_progress(received, std::size_t(senders * per_sender));
  c.client.stop();
  runner.join();

  const auto frames = server.received();
  check_from_senders(frames, senders, per_sender);
  std::set<uint32_t> keys;
  for(auto& f : frames)
    keys.insert(f.key);
  CHECK(keys.size() > frames.size() / 32);
  CHECK(close_code_of(frames) == 1000);
}

TEST_CASE(
    "ws client: a burst of small messages queued while its strand is busy is sent",
    "[ws][client][frames][send]")
{
  constexpr int count = 100000;
  scripted_server server{""};
  asio::io_context ctx;
  recording_client c{ctx};
  c.connect(server.port());
  REQUIRE(pump_until(ctx, [&] { return c.open > 0; }));

  for(int i = 0; i < count; i++)
    c.client.send_message("message number " + std::to_string(i));

  auto received = [&] { return server.received_count(); };
  std::thread runner{[&] {
    pump_while_progress(ctx, [&] { return server.client_gone.load(); }, received);
  }};
  wait_for_progress(received, std::size_t(count));
  c.client.stop();
  runner.join();

  const auto frames = server.received();
  CHECK(c.fail == 0);
  REQUIRE(frames.size() >= std::size_t(count));
  for(int i = 0; i < count; i++)
    REQUIRE(frames[i].payload == "message number " + std::to_string(i));
}

TEST_CASE(
    "ws client: pongs go out between whole frames while messages are sent",
    "[ws][client][frames][send]")
{
  constexpr int pings = 1000;
  constexpr int per_sender = 3000;
  std::string frames;
  std::vector<std::size_t> chunks;
  for(int i = 0; i < pings; i++)
  {
    const auto p = ping("p" + std::to_string(i));
    frames += p;
    chunks.push_back(p.size());
  }
  scripted_server server{frames, chunks, true};
  asio::io_context ctx;
  recording_client c{ctx};
  c.connect(server.port());
  REQUIRE(pump_until(ctx, [&] { return c.open > 0; }));
  std::thread sender{[&] {
    for(int i = 0; i < per_sender; i++)
      send_from(c.client, 0, i);
  }};

  auto pongs = [&] {
    std::vector<std::string> res;
    for(auto& f : server.received())
      if(f.opcode == 0xA)
        res.push_back(f.payload);
    return res;
  };
  const bool done = pump_until(ctx, [&] {
    return server.received_count() >= std::size_t(per_sender + pings) || c.close > 0;
  }, 30000ms);
  sender.join();
  REQUIRE(done);
  CHECK(c.close == 0);

  const auto received = server.received();
  check_from_senders(received, 1, per_sender);
  std::vector<std::string> expected;
  for(int i = 0; i < pings; i++)
    expected.push_back("p" + std::to_string(i));
  CHECK(pongs() == expected);
}

TEST_CASE(
    "ws client: stop() after a burst sends the burst, then the close frame, then "
    "nothing",
    "[ws][client][frames][send][lifetime]")
{
  constexpr int count = 2000;
  scripted_server server{""};
  asio::io_context ctx;
  recording_client c{ctx};
  c.connect(server.port());
  REQUIRE(pump_until(ctx, [&] { return c.open > 0; }));

  constexpr int in_flight_at_stop = 50;
  auto received = [&] { return server.received_count(); };
  std::thread sender{[&] {
    for(int i = 0; i < count; i++)
      send_from(c.client, 0, i);
    wait_for_progress(received, count - in_flight_at_stop);
    c.client.stop();
    c.client.send_message("after stop");
  }};
  const bool gone
      = pump_while_progress(ctx, [&] { return server.client_gone.load(); }, received);
  sender.join();
  REQUIRE(gone);

  const auto frames = server.received();
  REQUIRE(!frames.empty());
  CHECK(frames.back().opcode == 8);
  CHECK(close_code_of(frames) == 1000);
  for(std::size_t i = 0; i + 1 < frames.size(); i++)
    REQUIRE(frames[i].opcode != 8);
  check_from_senders(frames, 1, count);
}

TEST_CASE(
    "ws client: after answering the server's close frame, it sends nothing",
    "[ws][client][frames][send][lifetime]")
{
  for(int run = 0; run < 10; run++)
  {
    INFO("run " << run);
    scripted_server server{"", {}, false, 200};
    asio::io_context ctx;
    recording_client c{ctx};
    c.connect(server.port());
    REQUIRE(pump_until(ctx, [&] { return c.open > 0; }));

    std::atomic_bool go{true};
    std::thread sender{[&] {
      while(go)
        c.client.send_binary_message(std::string(20, 'z'));
    }};
    const bool gone = pump_until(ctx, [&] { return server.client_gone.load(); }, 20000ms);
    go = false;
    sender.join();
    REQUIRE(gone);

    const auto frames = server.received();
    std::size_t close_at = frames.size();
    for(std::size_t i = 0; i < frames.size(); i++)
      if(frames[i].opcode == 8)
      {
        close_at = i;
        break;
      }
    REQUIRE(close_at < frames.size());
    CHECK(close_at >= 200);
    CHECK(close_code_of(frames) == 1000);
    CHECK(frames.size() - close_at - 1 == 0);
  }
}

TEST_CASE(
    "ws client: a context destroyed while a write holds a pong releases the connection",
    "[ws][client][frames][lifetime]")
{
  asio::io_context peer_io;
  tcp::acceptor acceptor{peer_io, tcp::endpoint{asio::ip::address_v4::loopback(), 0}};

  auto ctx = std::make_unique<asio::io_context>();
  auto work = asio::make_work_guard(*ctx);
  auto c = std::make_unique<recording_client>(*ctx);
  c->on_message = [&] {
    if(c->messages.size() == 1)
      c->client.send_binary_message(std::string(32 * 1024 * 1024, 'x'));
  };
  c->connect(acceptor.local_endpoint().port());
  std::thread runner{[&] { ctx->run(); }};

  tcp::socket s{peer_io};
  acceptor.accept(s);
  std::string req;
  asio::read_until(s, asio::dynamic_buffer(req), "\r\n\r\n");
  const std::string_view field = "Sec-WebSocket-Key: ";
  const auto k = req.find(field) + field.size();
  boost::beast::websocket::detail::sec_ws_accept_type accept;
  boost::beast::websocket::detail::make_sec_ws_accept(
      accept, req.substr(k, req.find("\r\n", k) - k));
  std::string out = "HTTP/1.1 101 Switching Protocols\r\n"
                    "Upgrade: websocket\r\n"
                    "Connection: upgrade\r\n"
                    "Sec-WebSocket-Accept: ";
  out.append(accept.data(), accept.size());
  out += "\r\n\r\n" + binary("go") + ping("p");
  asio::write(s, asio::buffer(out));

  const auto deadline = std::chrono::steady_clock::now() + 10s;
  while(s.available() < 64 * 1024 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(2ms);
  const bool writing = s.available() >= 64 * 1024;

  ctx->stop();
  runner.join();
  c.reset();
  work.reset();
  ctx.reset();
  REQUIRE(writing);

  boost::system::error_code ec;
  std::vector<char> buf(1024 * 1024);
  bool ended = false;
  std::function<void()> next = [&] {
    s.async_read_some(asio::buffer(buf), [&](boost::system::error_code e, std::size_t) {
      if(e)
        ended = true;
      else
        next();
    });
  };
  next();
  peer_io.run_for(5s);
  CHECK(ended);
}
