#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/network/sockets/websocket_server_beast.hpp>
#include <ossia/network/sockets/websocket_write_queue.hpp>

#include <boost/asio/read_until.hpp>

#include "BeastServerTestUtils.hpp"
#include "include_catch.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using namespace beast_test;
using namespace ossia::net;

namespace
{
//! A WebSocket client made of a raw socket: it frames nothing and reads only
//! when asked
struct raw_ws_client
{
  boost::asio::io_context io;
  tcp::socket s{io};

  explicit raw_ws_client(uint16_t port, int receive_buffer = 0)
  {
    s.open(tcp::v4());
    if(receive_buffer > 0)
      s.set_option(boost::asio::socket_base::receive_buffer_size(receive_buffer));
    s.connect({boost::asio::ip::make_address("127.0.0.1"), port});
    const std::string h
        = "GET / HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
          "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
    boost::asio::write(s, boost::asio::buffer(h));
    boost::asio::read_until(s, boost::asio::dynamic_buffer(handshake), "\r\n\r\n");
  }

  //! Appends what comes until the server ends the connection; false if it
  //! does not in time
  bool read_until_closed(std::string& out, ms timeout)
  {
    return read_until_closed(io, s, out, timeout);
  }

  static bool read_until_closed(
      boost::asio::io_context& io, tcp::socket& s, std::string& out, ms timeout)
  {
    std::array<char, 65536> buf;
    bool ended = false;
    std::function<void()> next = [&] {
      s.async_read_some(
          boost::asio::buffer(buf), [&](boost::system::error_code ec, std::size_t n) {
        out.append(buf.data(), n);
        if(ec)
          ended = true;
        else
          next();
      });
    };
    next();
    io.restart();
    io.run_for(timeout);
    if(!ended)
    {
      boost::system::error_code ec;
      s.cancel(ec);
      io.restart();
      io.run_for(1s);
    }
    return ended;
  }

  std::string handshake;
};

struct handles
{
  std::mutex mutex;
  std::vector<ws_connection_handle> opened;
  std::atomic_int closed{};

  ws_connection_handle last()
  {
    std::lock_guard l{mutex};
    return opened.back();
  }
  int alive()
  {
    std::lock_guard l{mutex};
    int n = 0;
    for(auto& h : opened)
      n += !h.expired();
    return n;
  }
};

void track(websocket_server_beast& server, const std::shared_ptr<handles>& hs)
{
  server.set_open_handler([hs](ws_connection_handle h) {
    std::lock_guard l{hs->mutex};
    hs->opened.push_back(h);
  });
  server.set_close_handler([hs](ws_connection_handle) { hs->closed++; });
}
}

TEST_CASE("ws_server_half_closed_client_with_a_write_pending_is_freed", "[ws_server][close]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto hs = std::make_shared<handles>();
  auto server = std::make_unique<websocket_server_beast>(ctx);
  track(*server, hs);
  server->listen(0);

  // Clients that stop reading with a write in flight, then half-close
  std::vector<std::unique_ptr<raw_ws_client>> clients;
  for(int i = 0; i < 3; i++)
  {
    clients.push_back(std::make_unique<raw_ws_client>(server->local_port(), 4096));
    REQUIRE(wait_until([&] {
      std::lock_guard l{hs->mutex};
      return int(hs->opened.size()) == i + 1;
    }));
    server->send_binary_message(hs->last(), std::string(16 * 1024 * 1024, 'x'));
    std::this_thread::sleep_for(50ms);
    clients.back()->s.shutdown(tcp::socket::shutdown_send);
  }
  REQUIRE(wait_until([&] { return hs->closed == 3; }));

  CHECK(wait_until([&] { return hs->alive() == 0; }, 5s));
  server->stop();
  CHECK(wait_until([&] { return hs->alive() == 0; }, 5s));
  CHECK(runner.responsive());
}

TEST_CASE("legacy_oscquery_server_stops_with_a_half_closed_client", "[ws_server][close]")
{
  auto proto = std::make_unique<ossia::oscquery::oscquery_server_protocol>(0, 0);
  auto* p = proto.get();
  p->disable_zeroconf();
  auto dev = std::make_shared<generic_device>(std::move(proto), "S");
  auto param = ossia::net::create_node(dev->get_root_node(), "/p")
                   .create_parameter(ossia::val_type::STRING);
  param->set_critical(true);

  auto clients = [p] {
    int n = 0;
    p->for_each_client([&](const auto&) { n++; });
    return n;
  };
  auto client = std::make_shared<raw_ws_client>(p->get_ws_port(), 4096);
  REQUIRE(wait_until([&] { return clients() == 1; }));
  for(int i = 0; i < 100; i++)
    param->push_value(std::string(100000, 'x'));
  std::this_thread::sleep_for(200ms);
  client->s.shutdown(tcp::socket::shutdown_send);
  REQUIRE(wait_until([&] { return clients() == 0; }));

  CHECK(returns_within([dev = std::move(dev)]() mutable { dev.reset(); }, 10s));
}

TEST_CASE("ws_server_http_reply_survives_pipelined_requests", "[ws_server][http]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  websocket_server_beast server{ctx};
  const std::string body(250'000, 'a');
  server.set_message_handler(
      [&](const ws_connection_handle&, ws_opcode, const std::string&) -> server_reply {
    return server_reply{std::string{body}};
  });
  server.listen(0);

  const auto full = http_exchange(server.local_port(), get_request("/")).data.size();
  REQUIRE(full > body.size());

  // The client sends more requests after the first and reads the reply late:
  // the server has closed by then, with requests it did not read
  auto exchange = [&](int extra) {
    boost::asio::io_context io;
    tcp::socket s{io};
    s.connect({boost::asio::ip::make_address("127.0.0.1"), server.local_port()});
    boost::asio::write(s, boost::asio::buffer(get_request("/")));
    std::this_thread::sleep_for(20ms);
    std::string more;
    for(int i = 0; i < extra; i++)
      more += get_request("/");
    boost::system::error_code ec;
    boost::asio::write(s, boost::asio::buffer(more), ec);
    std::this_thread::sleep_for(200ms);
    std::string reply;
    raw_ws_client::read_until_closed(io, s, reply, 5s);
    return reply.size();
  };
  for(int extra : {1, 20, 2000})
  {
    int truncated = 0;
    for(int i = 0; i < 5; i++)
      truncated += exchange(extra) != full;
    INFO(extra << " requests after the first");
    CHECK(truncated == 0);
  }
}

TEST_CASE("ws_server_http_lingering_close_is_bounded", "[ws_server][http]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  websocket_server_beast server{ctx};
  websocket_server_limits limits;
  limits.close_timeout = 300ms;
  server.set_limits(limits);
  server.set_message_handler(
      [&](const ws_connection_handle&, ws_opcode, const std::string&) -> server_reply {
    return server_reply{std::string{"ok"}};
  });
  server.listen(0);

  // After the reply, the client keeps sending: the server stops reading it
  boost::asio::io_context io;
  tcp::socket s{io};
  s.connect({boost::asio::ip::make_address("127.0.0.1"), server.local_port()});
  boost::asio::write(s, boost::asio::buffer(get_request("/")));
  const auto t0 = std::chrono::steady_clock::now();
  boost::system::error_code ec;
  while(!ec && std::chrono::steady_clock::now() - t0 < 5s)
  {
    boost::asio::write(s, boost::asio::buffer(get_request("/")), ec);
    std::this_thread::sleep_for(10ms);
  }
  CHECK(ec);
  CHECK(std::chrono::steady_clock::now() - t0 < 3s);
}

TEST_CASE("ws_server_sends_no_data_frame_after_its_close_frame", "[ws_server][close]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto hs = std::make_shared<handles>();
  websocket_server_beast server{ctx};
  track(server, hs);
  server.listen(0);

  int bad = 0, closes = 0, pongs = 0;
  const int runs = 100;
  for(int r = 0; r < runs; r++)
  {
    raw_ws_client client{server.local_port()};
    REQUIRE(wait_until([&] {
      std::lock_guard l{hs->mutex};
      return int(hs->opened.size()) == r + 1;
    }));
    const auto h = hs->last();

    std::atomic_bool go{true};
    // Well under the write bound: a client that reads slower than the flood
    // must not be dropped as too slow before it closes
    std::thread flood{[&] {
      constexpr std::size_t cost = 20 + ossia::net::detail::ws_send_queue::frame_overhead;
      for(std::size_t sent = 0; go && sent < 8 * 1024 * 1024; sent += cost)
        server.send_binary_message(h, std::string(20, 'z'));
    }};
    std::string all;
    {
      std::array<char, 65536> b;
      boost::system::error_code ec;
      for(int i = 0; i < 3; i++)
        all.append(b.data(), client.s.read_some(boost::asio::buffer(b), ec));
    }
    // A ping, then a close 1000, both masked with a zero key
    const unsigned char frames[]
        = {0x89, 0x81, 0, 0, 0, 0, 'p', 0x88, 0x82, 0, 0, 0, 0, 0x03, 0xe8};
    boost::asio::write(client.s, boost::asio::buffer(frames));
    const bool ended = client.read_until_closed(all, 5s);
    go = false;
    flood.join();
    REQUIRE(ended);

    bool closed = false;
    for(std::size_t i = 0; i + 2 <= all.size();)
    {
      const unsigned op = all[i] & 0xff, len = all[i + 1] & 0x7f;
      if(closed || (op != 0x88 && op != 0x8a && (op != 0x82 || len != 20)))
      {
        bad++;
        break;
      }
      closed = op == 0x88;
      closes += closed;
      pongs += op == 0x8a;
      i += 2 + len;
    }
  }
  CHECK(bad == 0);
  CHECK(closes == runs);
  CHECK(pongs == runs);
}

TEST_CASE("ws_server_drops_a_client_that_does_not_answer_its_close_frame", "[ws_server][close]")
{
  auto ctx = std::make_shared<network_context>();
  context_runner runner{ctx};
  auto hs = std::make_shared<handles>();
  websocket_server_beast server{ctx};
  websocket_server_limits limits;
  limits.close_timeout = 300ms;
  limits.ws_handshake_timeout = 10s;
  server.set_limits(limits);
  track(server, hs);
  server.listen(0);

  raw_ws_client client{server.local_port()};
  REQUIRE(wait_until([&] {
    std::lock_guard l{hs->mutex};
    return hs->opened.size() == 1;
  }));

  const auto t0 = std::chrono::steady_clock::now();
  server.close(hs->last());
  std::string all;
  CHECK(client.read_until_closed(all, 3s));
  CHECK(std::chrono::steady_clock::now() - t0 < 3s);
  CHECK(all.size() >= 2);
  CHECK((all[0] & 0xff) == 0x88);
  CHECK(wait_until([&] { return hs->closed == 1 && hs->alive() == 0; }));
}
