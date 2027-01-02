#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia-qt/protocols/qml_unix_inbound_socket.hpp>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/local/connect_pair.hpp>

#include <QCoreApplication>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <thread>
#include <unistd.h>

namespace
{
using unix_stream = boost::asio::local::stream_protocol;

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

void pause(int i)
{
  const auto end
      = std::chrono::steady_clock::now() + std::chrono::nanoseconds((i * 997) % 60000);
  while(std::chrono::steady_clock::now() < end)
    ;
}
}

TEST_CASE("a Unix stream connection is destroyed while its peer leaves", "[qml][unix]")
{
  int argc = 0;
  QCoreApplication app{argc, nullptr};
  network_thread net;
  boost::asio::io_context peers;

  for(int i = 0; i < 20000; i++)
  {
    unix_stream::socket peer{peers}, socket{net.context};
    boost::asio::local::connect_pair(peer, socket);
    auto connection = std::make_unique<ossia::qt::qml_unix_stream_connection>(
        ossia::net::unix_stream_listener{std::move(socket)}, net.context);
    connection->startReceive();

    peer.close();
    pause(i);
    connection.reset();
  }
  QCoreApplication::processEvents();
}

TEST_CASE("a Unix stream server is destroyed while clients connect", "[qml][unix]")
{
  int argc = 0;
  QCoreApplication app{argc, nullptr};
  network_thread net;
  const std::string path = (std::filesystem::temp_directory_path()
                            / ("ossia-qml-unix-" + std::to_string(::getpid())))
                               .string();

  std::atomic_bool running{true}, listening{};
  std::atomic_int visits{};
  std::thread visitor{[&] {
    boost::asio::io_context ctx;
    while(running)
    {
      unix_stream::socket s{ctx};
      boost::system::error_code ec;
      if(listening && !s.connect({path}, ec))
        visits++;
    }
  }};

  for(int i = 0; i < 3000; i++)
  {
    ossia::qt::qml_unix_stream_inbound_socket server;
    server.open({path}, net.context);
    listening = true;
    std::this_thread::sleep_for(std::chrono::microseconds(100 + (i * 37) % 300));
    listening = false;
    if(i % 16 == 0)
      QCoreApplication::processEvents();
  }

  running = false;
  visitor.join();
  ::unlink(path.c_str());
  CHECK(visits > 0);
}
