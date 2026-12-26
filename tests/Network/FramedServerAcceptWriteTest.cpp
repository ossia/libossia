#include "include_catch.hpp"

#include <ossia/network/context.hpp>
#include <ossia/network/sockets/framing.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/local/stream_protocol.hpp>

#include <atomic>
#include <csignal>
#include <string>
#include <thread>

#include <unistd.h>

namespace
{
using tcp = boost::asio::ip::tcp;
[[maybe_unused]] const auto sigpipe_ignored = std::signal(SIGPIPE, SIG_IGN);
}

TEST_CASE("a framed TCP server written to while it accepts connections", "[osc][tcp]")
{
  auto ctx = std::make_shared<ossia::net::network_context>();
  ossia::net::framed_server<ossia::net::tcp_server, ossia::net::size_prefix_framing>
      server{ossia::net::inbound_socket_configuration{"127.0.0.1", 0}, ctx};
  const auto port = server.m_acceptor.local_endpoint().port();
  server.listen([](auto&&...) {});

  auto work = boost::asio::make_work_guard(ctx->context);
  std::thread network{[&] { ctx->context.run(); }};

  std::atomic_bool done{};
  std::atomic_int writes{};
  std::thread writer{[&] {
    const char msg[16]{};
    while(!done)
    {
      server.write(msg, sizeof(msg));
      writes++;
    }
  }};

  boost::asio::io_context client_ctx;
  int connected = 0;
  for(int i = 0; i < 400; i++)
  {
    tcp::socket s{client_ctx};
    boost::system::error_code ec;
    s.connect({boost::asio::ip::address_v4::loopback(), port}, ec);
    if(ec)
      continue;
    connected++;
    s.set_option(boost::asio::socket_base::linger{true, 0}, ec);
  }

  done = true;
  writer.join();
  server.stop_receiving();
  work.reset();
  ctx->context.stop();
  network.join();

  CHECK(connected > 0);
  CHECK(writes > 0);
}

TEST_CASE("a framed TCP server accepts while a write blocks on a client", "[osc][tcp]")
{
  auto ctx = std::make_shared<ossia::net::network_context>();
  ossia::net::framed_server<ossia::net::tcp_server, ossia::net::size_prefix_framing>
      server{ossia::net::inbound_socket_configuration{"127.0.0.1", 0}, ctx};
  const auto port = server.m_acceptor.local_endpoint().port();
  server.listen([](auto&&...) {});
  auto connections = [&]() -> std::size_t {
    std::unique_lock l{server.m_sockets_mutex, std::try_to_lock};
    return l.owns_lock() ? server.m_sockets.size() : 0;
  };
  auto wait_for = [&](std::size_t n) {
    for(int i = 0; i < 400 && connections() < n; i++)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return connections() >= n;
  };

  auto work = boost::asio::make_work_guard(ctx->context);
  std::thread network{[&] { ctx->context.run(); }};

  boost::asio::io_context client_ctx;
  tcp::socket silent{client_ctx};
  silent.connect({boost::asio::ip::address_v4::loopback(), port});
  REQUIRE(wait_for(1));

  std::atomic_bool done{};
  std::atomic_int writes{};
  std::thread writer{[&] {
    const std::string msg(64 * 1024, 'x');
    while(!done)
    {
      server.write(msg.data(), msg.size());
      writes++;
    }
  }};

  // The silent client's buffers fill up: the writer blocks
  int last = -1;
  for(int i = 0; i < 200 && writes != last; i++)
  {
    last = writes;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }

  tcp::socket second{client_ctx};
  second.connect({boost::asio::ip::address_v4::loopback(), port});
  CHECK(wait_for(2));

  done = true;
  boost::system::error_code ec;
  for(auto* s : {&silent, &second})
  {
    s->set_option(boost::asio::socket_base::linger{true, 0}, ec);
    s->close(ec);
  }
  writer.join();
  server.stop_receiving();
  work.reset();
  ctx->context.stop();
  network.join();
}

TEST_CASE("a framed Unix stream server writes on after a client left", "[osc][unix]")
{
  const std::string path = "/tmp/ossia-framed-unix-" + std::to_string(::getpid());
  auto ctx = std::make_shared<ossia::net::network_context>();
  ossia::net::framed_server<ossia::net::unix_stream_server, ossia::net::size_prefix_framing>
      server{ossia::net::fd_configuration{path}, ctx};
  server.listen([](auto&&...) {});
  auto connections = [&]() -> std::size_t {
    std::unique_lock l{server.m_sockets_mutex, std::try_to_lock};
    return l.owns_lock() ? server.m_sockets.size() : 0;
  };

  auto work = boost::asio::make_work_guard(ctx->context);
  std::thread network{[&] { ctx->context.run(); }};

  using unix_socket = boost::asio::local::stream_protocol::socket;
  boost::asio::io_context client_ctx;
  unix_socket gone{client_ctx}, staying{client_ctx};
  gone.connect(path);
  for(int i = 0; i < 400 && connections() < 1; i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  staying.connect(path);
  for(int i = 0; i < 400 && connections() < 2; i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  REQUIRE(connections() == 2);
  gone.close();
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  const char msg[4]{'a', 'b', 'c', 'd'};
  int thrown = 0;
  for(int i = 0; i < 3; i++)
  {
    try
    {
      server.write(msg, sizeof(msg));
    }
    catch(...)
    {
      thrown++;
    }
  }
  CHECK(thrown == 0);

  staying.non_blocking(true);
  std::size_t received = 0;
  char buf[256];
  for(int i = 0; i < 100 && received < 3 * (4 + sizeof(msg)); i++)
  {
    boost::system::error_code ec;
    received += staying.read_some(boost::asio::buffer(buf), ec);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  CHECK(received == 3 * (4 + sizeof(msg)));

  server.stop_receiving();
  work.reset();
  ctx->context.stop();
  network.join();
  ::unlink(path.c_str());
}
