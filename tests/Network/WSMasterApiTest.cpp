#include <ossia/network/context.hpp>
#include <ossia/network/sockets/websocket_client.hpp>
#include <ossia/network/sockets/websocket_server.hpp>

#include <boost/asio/ip/tcp.hpp>

#include "include_catch.hpp"

#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <thread>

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
bool wait_for(F cond)
{
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while(!cond())
  {
    if(std::chrono::steady_clock::now() > deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}
}

TEST_CASE("master's websocket_client and websocket_server names", "[websocket]")
{
  using namespace ossia::net;
  auto ctx = std::make_shared<network_context>();

  websocket_server server{ctx};
  std::promise<std::string> received;
  auto fut = received.get_future();
  std::atomic_bool got{};
  server.set_message_handler(
      [&](const websocket_server::connection_handler&, ws_opcode op,
          const std::string& msg) {
    if(op == ws_opcode::text && !got.exchange(true))
      received.set_value(msg);
    return server_reply{};
  });
  const uint16_t port = free_tcp_port();
  server.listen(port);

  websocket_client client{
      ctx->context,
      [](const websocket_client::connection_handler&, ws_opcode, std::string&) { }};
  client.connect("ws://127.0.0.1:" + std::to_string(port));

  std::thread io{[ctx] { ctx->context.run_for(std::chrono::seconds(15)); }};

  const bool opened = wait_for([&] { return client.connected(); });
  if(opened)
    client.send_message(std::string("hello"));
  const bool delivered
      = opened && fut.wait_for(std::chrono::seconds(10)) == std::future_status::ready;

  client.stop();
  server.stop();
  ctx->context.stop();
  io.join();

  REQUIRE(opened);
  REQUIRE(delivered);
  REQUIRE(fut.get() == "hello");
}
