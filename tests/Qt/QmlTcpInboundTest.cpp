#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia-qt/protocols/qml_tcp_inbound_socket.hpp>

#include <boost/asio/executor_work_guard.hpp>

#include <QCoreApplication>

#include <atomic>
#include <chrono>
#include <thread>

namespace
{
using tcp = boost::asio::ip::tcp;

struct network_thread
{
  boost::asio::io_context context;
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{
      context.get_executor()};
  std::thread thread{[this] { context.run(); }};

  ~network_thread()
  {
    work.reset();
    context.stop();
    thread.join();
  }
};

const tcp::endpoint any_local_port{boost::asio::ip::address_v4::loopback(), 0};

void pause(int i)
{
  const auto end
      = std::chrono::steady_clock::now() + std::chrono::nanoseconds((i * 997) % 60000);
  while(std::chrono::steady_clock::now() < end)
    ;
}
}

TEST_CASE("a TCP connection is destroyed while its peer leaves", "[qml][tcp]")
{
  int argc = 0;
  QCoreApplication app{argc, nullptr};
  network_thread net;

  boost::asio::io_context peers;
  tcp::acceptor acceptor{peers, any_local_port};

  for(int i = 0; i < 20000; i++)
  {
    tcp::socket peer{peers};
    peer.connect(acceptor.local_endpoint());
    tcp::socket socket{net.context};
    acceptor.accept(socket);

    auto connection = std::make_unique<ossia::qt::qml_tcp_connection>(
        ossia::net::tcp_listener{std::move(socket)}, net.context);
    connection->receive(QJSValue{});

    peer.close();
    pause(i);
    connection.reset();
  }
  QCoreApplication::processEvents();
}

TEST_CASE("a TCP server is destroyed while clients connect", "[qml][tcp]")
{
  int argc = 0;
  QCoreApplication app{argc, nullptr};
  network_thread net;

  std::atomic<uint16_t> port{};
  std::atomic_bool running{true};
  std::atomic_int visits{};
  std::thread visitor{[&] {
    boost::asio::io_context ctx;
    while(running)
    {
      tcp::socket s{ctx};
      boost::system::error_code ec;
      if(const uint16_t p = port)
        if(!s.connect({boost::asio::ip::address_v4::loopback(), p}, ec))
          visits++;
    }
  }};

  uint16_t free_port{};
  {
    boost::asio::io_context ctx;
    free_port = tcp::acceptor{ctx, any_local_port}.local_endpoint().port();
  }

  for(int i = 0; i < 3000; i++)
  {
    ossia::qt::qml_tcp_inbound_socket server;
    server.open({"127.0.0.1", free_port}, net.context);
    port = free_port;
    std::this_thread::sleep_for(std::chrono::microseconds(100 + (i * 37) % 300));
    port = 0;
    if(i % 16 == 0)
      QCoreApplication::processEvents();
  }

  running = false;
  visitor.join();
  CHECK(visits > 0);
}
