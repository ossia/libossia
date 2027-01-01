#pragma once
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/executor_work_guard.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace ossia::test
{
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = boost::beast::websocket;
using tcp = boost::asio::ip::tcp;

//! A scripted peer, independent of libossia's server, on its own thread.
//! mode::websocket answers the handshake and records what it receives;
//! mode::silent accepts TCP and never answers;
//! mode::deaf answers the handshake and never reads.
struct ws_test_peer
{
  enum class mode
  {
    websocket,
    silent,
    deaf,
  };

  explicit ws_test_peer(mode m = mode::websocket, bool v6 = false)
      : m_mode{m}
      , acceptor{
            ioc,
            tcp::endpoint{
                v6 ? asio::ip::address{asio::ip::address_v6::loopback()}
                   : asio::ip::address{asio::ip::address_v4::loopback()},
                0}}
  {
    asio::co_spawn(ioc, accept_loop(), asio::detached);
    thread = std::thread{[this] { ioc.run(); }};
  }

  ~ws_test_peer()
  {
    work.reset();
    ioc.stop();
    thread.join();
  }

  uint16_t port() const { return acceptor.local_endpoint().port(); }

  //! To every open session, once the handshakes in progress are over
  void send(bool text, std::string data)
  {
    wait_for_handshakes();
    asio::post(ioc, [this, text, data = std::move(data)]() mutable {
      for(auto& s : sessions)
        if(s->ws.is_open())
          asio::co_spawn(ioc, write_one(s, text, data), asio::detached);
    });
  }

  void close_all()
  {
    wait_for_handshakes();
    asio::post(ioc, [this] {
      for(auto& s : sessions)
        if(s->ws.is_open())
          asio::co_spawn(ioc, close_one(s), asio::detached);
    });
  }

  void drop_all()
  {
    asio::post(ioc, [this] {
      for(auto& s : sessions)
      {
        boost::system::error_code ec;
        beast::get_lowest_layer(s->ws).socket().close(ec);
      }
      for(auto& s : raw)
      {
        boost::system::error_code ec;
        s->close(ec);
      }
    });
  }

  std::string host_header() const
  {
    std::lock_guard l{mutex};
    return m_host_header;
  }
  std::string last_read_error() const
  {
    std::lock_guard l{mutex};
    return m_read_error;
  }
  std::vector<std::string> messages() const
  {
    std::lock_guard l{mutex};
    return m_messages;
  }

  std::atomic_int accepted{0};
  std::atomic_int handshakes{0};
  std::atomic_int closed_by_client_frame{0};
  std::atomic_int closed_without_frame{0};

private:
  void wait_for_handshakes() const
  {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while(handshaking > 0 && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  struct handshake_done
  {
    std::atomic_int& n;
    ~handshake_done() { n--; }
  };

  std::atomic_int handshaking{0};

  struct session
  {
    explicit session(tcp::socket s)
        : ws{std::move(s)}
    {
    }
    websocket::stream<beast::tcp_stream> ws;
    std::vector<std::pair<bool, std::string>> queue;
    bool writing{};
  };

  asio::awaitable<void> accept_loop()
  {
    for(;;)
    {
      auto [ec, sock] = co_await acceptor.async_accept(
          asio::as_tuple(asio::use_awaitable));
      if(ec)
        co_return;
      accepted++;
      if(m_mode == mode::silent)
      {
        raw.push_back(std::make_shared<tcp::socket>(std::move(sock)));
        continue;
      }
      auto s = std::make_shared<session>(std::move(sock));
      sessions.push_back(s);
      handshaking++;
      asio::co_spawn(ioc, run_session(s), asio::detached);
    }
  }

  asio::awaitable<void> run_session(std::shared_ptr<session> s)
  {
    std::optional<handshake_done> done{std::in_place, handshaking};
    beast::flat_buffer buf;
    beast::http::request<beast::http::string_body> req;
    auto [ec1, n1] = co_await beast::http::async_read(
        beast::get_lowest_layer(s->ws), buf, req, asio::as_tuple(asio::use_awaitable));
    if(ec1)
      co_return;
    {
      std::lock_guard l{mutex};
      m_host_header = std::string(req[beast::http::field::host]);
    }
    s->ws.read_message_max(64 * 1024 * 1024);
    auto [ec2] = co_await s->ws.async_accept(req, asio::as_tuple(asio::use_awaitable));
    if(ec2)
      co_return;
    handshakes++;
    done.reset();
    if(m_mode == mode::deaf)
      co_return;
    for(;;)
    {
      beast::flat_buffer msg;
      auto [ec, n] = co_await s->ws.async_read(msg, asio::as_tuple(asio::use_awaitable));
      if(ec)
      {
        if(ec == websocket::error::closed)
          closed_by_client_frame++;
        else
          closed_without_frame++;
        std::lock_guard l{mutex};
        m_read_error = ec.message();
        co_return;
      }
      std::lock_guard l{mutex};
      m_messages.push_back(beast::buffers_to_string(msg.data()));
    }
  }

  asio::awaitable<void>
  write_one(std::shared_ptr<session> s, bool text, std::string data)
  {
    s->queue.emplace_back(text, std::move(data));
    if(s->writing)
      co_return;
    s->writing = true;
    while(!s->queue.empty())
    {
      auto [t, d] = std::move(s->queue.front());
      s->queue.erase(s->queue.begin());
      s->ws.text(t);
      auto [ec, n] = co_await s->ws.async_write(
          asio::buffer(d), asio::as_tuple(asio::use_awaitable));
      if(ec)
        break;
    }
    s->writing = false;
  }

  asio::awaitable<void> close_one(std::shared_ptr<session> s)
  {
    co_await s->ws.async_close(
        websocket::close_code::normal, asio::as_tuple(asio::use_awaitable));
  }

  mode m_mode;
  asio::io_context ioc;
  asio::executor_work_guard<asio::io_context::executor_type> work{ioc.get_executor()};
  tcp::acceptor acceptor;
  std::thread thread;
  std::vector<std::shared_ptr<session>> sessions;
  std::vector<std::shared_ptr<tcp::socket>> raw;

  mutable std::mutex mutex;
  std::string m_host_header;
  std::string m_read_error;
  std::vector<std::string> m_messages;
};

//! Runs `ctx` on the calling thread until `pred` holds or `timeout` expires.
template <typename Pred>
bool pump_until(
    boost::asio::io_context& ctx, Pred pred,
    std::chrono::milliseconds timeout = std::chrono::milliseconds(5000))
{
  auto guard = boost::asio::make_work_guard(ctx);
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while(!pred())
  {
    if(std::chrono::steady_clock::now() >= deadline)
      return false;
    if(ctx.stopped())
      ctx.restart();
    ctx.run_for(std::chrono::milliseconds(5));
  }
  return true;
}

//! Runs `ctx` on the calling thread for `d`, whatever happens.
inline void pump_for(boost::asio::io_context& ctx, std::chrono::milliseconds d)
{
  auto guard = boost::asio::make_work_guard(ctx);
  if(ctx.stopped())
    ctx.restart();
  ctx.run_for(d);
}

//! Waits for `pred` on the calling thread while others do the work.
template <typename Pred>
bool wait_until(
    Pred pred, std::chrono::milliseconds timeout = std::chrono::milliseconds(5000))
{
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while(!pred())
  {
    if(std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}
}
