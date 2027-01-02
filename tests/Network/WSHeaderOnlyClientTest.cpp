#include <ossia/network/sockets/websocket.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include "include_catch.hpp"

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <thread>

namespace
{
namespace asio = boost::asio;
namespace beast = boost::beast;
using tcp = asio::ip::tcp;

struct one_message_server
{
  asio::io_context ctx;
  tcp::acceptor acceptor{ctx, {asio::ip::make_address("127.0.0.1"), 0}};
  std::unique_ptr<beast::websocket::stream<tcp::socket>> ws;
  beast::flat_buffer buffer;
  std::promise<std::string> received;
  std::thread thread;

  int port() const { return acceptor.local_endpoint().port(); }

  void start()
  {
    acceptor.async_accept([this](beast::error_code ec, tcp::socket sock) {
      if(ec)
        return;
      ws = std::make_unique<beast::websocket::stream<tcp::socket>>(std::move(sock));
      ws->async_accept([this](beast::error_code ec) {
        if(ec)
          return;
        ws->async_read(buffer, [this](beast::error_code ec, std::size_t) {
          if(ec)
            return;
          received.set_value(beast::buffers_to_string(buffer.data()));
          ws->async_close(
              beast::websocket::close_code::normal, [](beast::error_code) { });
        });
      });
    });
    thread = std::thread{[this] { ctx.run_for(std::chrono::seconds(10)); }};
  }

  ~one_message_server()
  {
    ctx.stop();
    if(thread.joinable())
      thread.join();
  }
};

struct puppet_like_client
{
  asio::io_context ctx;
  ossia::net::websocket_simple_client socket;
  bool opened{}, failed{}, closed{};
  std::string payload;

  puppet_like_client(int port, std::string p)
      : socket{{.url = "ws://127.0.0.1:" + std::to_string(port)}, ctx}
      , payload{std::move(p)}
  {
    socket.on_open.connect<&puppet_like_client::on_open>(*this);
    socket.on_fail.connect<&puppet_like_client::on_fail>(*this);
    socket.on_close.connect<&puppet_like_client::on_close>(*this);
    socket.websocket_client::connect("ws://127.0.0.1:" + std::to_string(port));
  }

  void on_open()
  {
    opened = true;
    socket.send_message(payload);
  }
  void on_fail()
  {
    failed = true;
    ctx.stop();
  }
  void on_close()
  {
    closed = true;
    ctx.stop();
  }
};
}

TEST_CASE("websocket_simple_client keeps the API of score's puppets", "[websocket]")
{
  one_message_server server;
  server.start();
  auto fut = server.received.get_future();

  std::string payload(1 << 20, 'x');
  payload.front() = '{';
  payload.back() = '}';

  puppet_like_client client{server.port(), payload};
  client.ctx.run_for(std::chrono::seconds(10));

  REQUIRE(client.opened);
  REQUIRE_FALSE(client.failed);
  REQUIRE(fut.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
  REQUIRE(fut.get() == payload);
  REQUIRE(client.closed);
  REQUIRE_FALSE(client.socket.connected());
}

TEST_CASE("websocket_simple_client reports a refused connection", "[websocket]")
{
  int port{};
  {
    asio::io_context ctx;
    tcp::acceptor a{ctx, {asio::ip::make_address("127.0.0.1"), 0}};
    port = a.local_endpoint().port();
  }

  puppet_like_client client{port, "{}"};
  client.ctx.run_for(std::chrono::seconds(10));

  REQUIRE(client.failed);
  REQUIRE_FALSE(client.opened);
}
