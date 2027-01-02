#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia-qt/protocols/qml_ws_inbound_socket.hpp>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include <QCoreApplication>

#include <atomic>
#include <chrono>
#include <memory>
#include <new>
#include <thread>
#include <unordered_set>
#include <vector>

namespace
{
using tcp = boost::asio::ip::tcp;
using namespace std::chrono;

struct network_thread
{
  ossia::net::network_context_ptr ctx = std::make_shared<ossia::net::network_context>();
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{
      ctx->context.get_executor()};
  std::thread thread{[this] { ctx->context.run(); }};

  ~network_thread()
  {
    work.reset();
    ctx->context.stop();
    thread.join();
  }
};

uint16_t free_port()
{
  boost::asio::io_context c;
  return tcp::acceptor{c, {boost::asio::ip::address_v4::loopback(), 0}}
      .local_endpoint()
      .port();
}

struct watchful_application : QCoreApplication
{
  using QCoreApplication::QCoreApplication;
  std::unordered_set<QObject*> destroyed;
  std::atomic_int stale_events{};

  bool notify(QObject* receiver, QEvent* event) override
  {
    if(destroyed.contains(receiver))
    {
      stale_events++;
      return true;
    }
    return QCoreApplication::notify(receiver, event);
  }
};

//! Destroyed servers keep their storage, so that an event sent to one of them
//! is recognized by its address instead of reaching another object.
struct server_storage
{
  std::vector<std::unique_ptr<std::byte[]>> slots;

  ossia::qt::qml_websocket_inbound_socket* make()
  {
    using T = ossia::qt::qml_websocket_inbound_socket;
    slots.push_back(std::make_unique<std::byte[]>(sizeof(T) + alignof(T)));
    void* p = slots.back().get();
    std::size_t sz = sizeof(T) + alignof(T);
    return new(std::align(alignof(T), sizeof(T), p, sz)) T;
  }
};

struct talkative_clients
{
  std::atomic<uint16_t> port{};
  std::atomic_bool running{true};
  std::atomic_int messages{};
  std::vector<std::thread> threads;

  talkative_clients()
  {
    for(int k = 0; k < 4; k++)
      threads.emplace_back([this] {
        while(running)
        {
          const uint16_t p = port;
          if(!p)
          {
            std::this_thread::yield();
            continue;
          }
          boost::asio::io_context c;
          boost::beast::websocket::stream<tcp::socket> ws{c};
          boost::system::error_code ec;
          ws.next_layer().connect({boost::asio::ip::address_v4::loopback(), p}, ec);
          if(ec)
            continue;
          ws.handshake("localhost", "/", ec);
          while(!ec && running && port == p)
          {
            ws.write(boost::asio::buffer("hello", 5), ec);
            if(!ec)
              messages++;
          }
        }
      });
  }

  ~talkative_clients()
  {
    running = false;
    port = 0;
    for(auto& t : threads)
      t.join();
  }
};
}

TEST_CASE(
    "a QML WebSocket server is destroyed while its clients connect and send",
    "[qml][websocket]")
{
  server_storage storage;
  int argc = 0;
  watchful_application app{argc, nullptr};
  network_thread net;
  int rounds = 0;
  int messages = 0;
  {
    talkative_clients clients;
    const auto end = steady_clock::now() + seconds(15);
    for(int n = 0; steady_clock::now() < end; n++)
    {
      auto* server = storage.make();
      const auto port = free_port();
      try
      {
        server->open({"127.0.0.1", port}, net.ctx);
      }
      catch(...)
      {
        server->~qml_websocket_inbound_socket();
        app.destroyed.insert(server);
        continue;
      }
      clients.port = port;
      const auto deadline = steady_clock::now() + microseconds(1500 + (n * 37) % 1500);
      while(steady_clock::now() < deadline)
        if(n % 2)
          QCoreApplication::processEvents();
      server->~qml_websocket_inbound_socket();
      app.destroyed.insert(server);
      clients.port = 0;
      if(n % 16 == 0)
        QCoreApplication::processEvents();
      rounds++;
    }
    messages = clients.messages;
  }
  QCoreApplication::processEvents();
  CHECK(app.stale_events == 0);
  CHECK(rounds > 0);
  CHECK(messages > 0);
}
