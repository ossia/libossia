#pragma once
// Raw peers and a running context for the WebSocket / HTTP server tests: every
// blocking step has a deadline, so a broken server fails a test instead of
// hanging ctest.
#include <ossia/network/context.hpp>

#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include <array>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace beast_test
{
using namespace std::chrono_literals;
using tcp = boost::asio::ip::tcp;
using ms = std::chrono::milliseconds;

inline uint16_t free_port()
{
  boost::asio::io_context io;
  tcp::acceptor a{io, {tcp::v4(), 0}};
  return a.local_endpoint().port();
}

inline bool wait_until(const std::function<bool()>& f, ms timeout = 5s)
{
  const auto end = std::chrono::steady_clock::now() + timeout;
  while(!f())
  {
    if(std::chrono::steady_clock::now() > end)
      return false;
    std::this_thread::sleep_for(2ms);
  }
  return true;
}

//! Runs f on its own thread; false if it did not return in time. The thread is
//! then abandoned: f must own everything it touches.
inline bool returns_within(std::function<void()> f, ms timeout)
{
  auto done = std::make_shared<std::promise<void>>();
  auto fut = done->get_future();
  std::thread t{[f = std::move(f), done] {
    try
    {
      f();
      done->set_value();
    }
    catch(...)
    {
      done->set_exception(std::current_exception());
    }
  }};
  if(fut.wait_for(timeout) == std::future_status::ready)
  {
    t.join();
    fut.get();
    return true;
  }
  t.detach();
  return false;
}

//! A network context run by its own thread, as score's network thread does.
//! Exceptions that escape run() are counted and the thread goes on running.
struct context_runner
{
  ossia::net::network_context_ptr ctx;
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> guard;
  std::atomic_int escaped{};
  std::thread thread;

  explicit context_runner(ossia::net::network_context_ptr c)
      : ctx{std::move(c)}
      , guard{ctx->context.get_executor()}
      , thread{[this] {
        for(;;)
        {
          try
          {
            ctx->context.run();
            return;
          }
          catch(const std::exception& e)
          {
            std::fprintf(stderr, "escaped run(): %s\n", e.what());
            escaped++;
          }
          catch(...)
          {
            escaped++;
          }
        }
      }}
  {
  }

  ~context_runner()
  {
    guard.reset();
    ctx->context.stop();
    thread.join();
  }

  //! Whether the context runs a task posted now within the timeout
  bool responsive(ms timeout = 1s)
  {
    auto ran = std::make_shared<std::atomic_bool>(false);
    boost::asio::post(ctx->context, [ran] { *ran = true; });
    return wait_until([&] { return ran->load(); }, timeout);
  }
};

struct http_result
{
  std::string data;
  bool closed{}; // the server closed the connection
  int status() const
  {
    int code = 0;
    if(data.size() > 12 && data.starts_with("HTTP/1."))
      code = std::atoi(data.c_str() + 9);
    return code;
  }
  std::string headers() const { return data.substr(0, data.find("\r\n\r\n")); }
  std::string body() const
  {
    auto p = data.find("\r\n\r\n");
    return p == std::string::npos ? std::string{} : data.substr(p + 4);
  }
};

//! Sends a raw request and reads until the server closes or the deadline
inline http_result http_exchange(
    uint16_t port, const std::string& request, ms timeout = 5s,
    const char* host = "127.0.0.1")
{
  http_result r;
  boost::asio::io_context io;
  tcp::socket s{io};
  boost::system::error_code ec;
  s.connect({boost::asio::ip::make_address(host), port}, ec);
  if(ec)
    return r;
  boost::asio::write(s, boost::asio::buffer(request), ec);
  std::array<char, 16384> buf;
  bool abandoned = false;
  std::function<void()> next = [&] {
    s.async_read_some(
        boost::asio::buffer(buf), [&](boost::system::error_code ec, std::size_t n) {
      r.data.append(buf.data(), n);
      if(ec)
        r.closed = !abandoned;
      else if(!abandoned)
        next();
    });
  };
  next();
  io.run_for(timeout);
  if(!r.closed)
  {
    abandoned = true;
    s.close(ec);
    io.restart();
    io.run_for(1s);
  }
  return r;
}

inline std::string get_request(const std::string& target, const char* verb = "GET")
{
  return std::string(verb) + " " + target + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
}

//! A WebSocket peer with its own context; each operation has a deadline
struct ws_peer
{
  boost::asio::io_context io;
  boost::beast::websocket::stream<tcp::socket> ws{io};
  boost::system::error_code error;

  template <typename Init>
  bool run_op(Init&& init, ms timeout)
  {
    bool done = false;
    error = {};
    io.restart();
    init([&](boost::system::error_code ec) {
      error = ec;
      done = true;
    });
    const auto end = std::chrono::steady_clock::now() + timeout;
    while(!done && io.run_one_until(end) > 0)
      ;
    if(!done)
    {
      boost::system::error_code ec;
      boost::beast::get_lowest_layer(ws).close(ec);
      io.restart();
      while(!done && io.run_one_for(1s) > 0)
        ;
      return false;
    }
    return true;
  }

  bool connect(uint16_t port, const char* host = "127.0.0.1", ms timeout = 5s)
  {
    boost::system::error_code ec;
    ws.next_layer().connect({boost::asio::ip::make_address(host), port}, ec);
    if(ec)
      return false;
    ws.read_message_max(0);
    const std::string h = std::string(host) + ":" + std::to_string(port);
    return run_op(
               [&](auto done) {
      ws.async_handshake(h, "/", [done](boost::system::error_code ec) { done(ec); });
    }, timeout)
           && !error;
  }

  //! nullopt if nothing came in time or the connection ended (see error)
  std::optional<std::string> read(ms timeout = 5s)
  {
    boost::beast::flat_buffer b;
    if(!run_op(
           [&](auto done) {
      ws.async_read(
          b, [done](boost::system::error_code ec, std::size_t) { done(ec); });
    }, timeout))
      return std::nullopt;
    if(error)
      return std::nullopt;
    return boost::beast::buffers_to_string(b.data());
  }

  //! Reads until the server ends the connection; false if it does not in time
  bool read_until_closed(ms timeout = 5s)
  {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while(std::chrono::steady_clock::now() < end)
    {
      auto left = std::chrono::duration_cast<ms>(end - std::chrono::steady_clock::now());
      if(read(left))
        continue;
      return bool(error);
    }
    return false;
  }

  bool write(const std::string& msg, bool text = true, ms timeout = 10s)
  {
    ws.text(text);
    return run_op(
               [&](auto done) {
      ws.async_write(
          boost::asio::buffer(msg),
          [done](boost::system::error_code ec, std::size_t) { done(ec); });
    }, timeout)
           && !error;
  }

  uint16_t local_port() const
  {
    return ws.next_layer().local_endpoint().port();
  }
};
}
