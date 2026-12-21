#if !defined(__EMSCRIPTEN__)
#include <ossia/detail/hash_map.hpp>
#include <ossia/detail/json.hpp>
#include <ossia/detail/mutex.hpp>
#include <ossia/network/exceptions.hpp>
#include <ossia/network/sockets/websocket_server_beast.hpp>

#include <boost/asio/dispatch.hpp>
#include <boost/asio/ip/v6_only.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include <atomic>
#include <deque>
#include <mutex>
#include <optional>
#include <vector>

namespace ossia::net
{
namespace detail
{
namespace beast = boost::beast;
namespace http = boost::beast::http;
namespace websocket = boost::beast::websocket;
using tcp = boost::asio::ip::tcp;

class beast_ws_connection;

struct beast_server_state
{
  websocket_server_limits limits;
  bool serve_http{true};

  std::recursive_mutex handlers_mutex;
  bool alive TS_GUARDED_BY(handlers_mutex){true};
  int depth TS_GUARDED_BY(handlers_mutex){};
  ws_open_handler on_open TS_GUARDED_BY(handlers_mutex);
  ws_close_handler on_close TS_GUARDED_BY(handlers_mutex);
  ws_server_message_handler on_message TS_GUARDED_BY(handlers_mutex);

  ossia::mutex_t connections_mutex;
  bool stopping TS_GUARDED_BY(connections_mutex){};
  ossia::hash_map<beast_ws_connection*, std::weak_ptr<beast_ws_connection>>
      connections TS_GUARDED_BY(connections_mutex);

  //! Runs f with the handlers unless the server is stopped; false if it was
  template <typename F>
  bool invoke(F&& f)
  {
    std::unique_lock lock{handlers_mutex};
    if(!alive)
      return false;

    struct depth_guard
    {
      beast_server_state& self;
      std::unique_lock<std::recursive_mutex>& lock;
      explicit depth_guard(beast_server_state& s, std::unique_lock<std::recursive_mutex>& l)
          : self{s}
          , lock{l}
      {
        ++self.depth;
      }
      ~depth_guard()
      {
        if(--self.depth == 0 && !self.alive)
          self.release_handlers(lock);
      }
    } guard{*this, lock};

    f();
    return true;
  }

  //! Drops the handlers and what they captured, outside of the lock
  void release_handlers(std::unique_lock<std::recursive_mutex>& lock)
  {
    auto o = std::move(on_open);
    auto c = std::move(on_close);
    auto m = std::move(on_message);
    on_open = {};
    on_close = {};
    on_message = {};
    lock.unlock();
  }

  bool track(const std::shared_ptr<beast_ws_connection>& c)
  {
    ossia::lock_t lock{connections_mutex};
    if(stopping)
      return false;
    connections.emplace(c.get(), c);
    return true;
  }

  void untrack(beast_ws_connection* c)
  {
    ossia::lock_t lock{connections_mutex};
    connections.erase(c);
  }

  void stop();
};

static boost::asio::ip::address unmapped(const boost::asio::ip::address& a)
{
  if(a.is_v6() && a.to_v6().is_v4_mapped())
    return boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, a.to_v6());
  return a;
}

struct prefixed_tcp_stream
    : beast::buffered_read_stream<beast::tcp_stream, beast::flat_buffer>
{
  using buffered_read_stream::buffered_read_stream;
};

inline void
teardown(beast::role_type role, prefixed_tcp_stream& s, beast::error_code& ec)
{
  using websocket::teardown;
  teardown(role, s.next_layer(), ec);
}

template <typename Handler>
void async_teardown(beast::role_type role, prefixed_tcp_stream& s, Handler&& h)
{
  using websocket::async_teardown;
  async_teardown(role, s.next_layer(), std::forward<Handler>(h));
}

class beast_ws_connection final
    : public std::enable_shared_from_this<beast_ws_connection>
{
public:
  beast_ws_connection(tcp::socket&& socket, std::shared_ptr<beast_server_state> st)
      : m_executor{socket.get_executor()}
      , m_ws{std::move(socket)}
      , m_close_timer{m_executor}
      , m_state{std::move(st)}
  {
    boost::system::error_code ec;
    auto& sock = beast::get_lowest_layer(m_ws).socket();
    sock.set_option(tcp::no_delay{true}, ec);
    if(ec)
      ossia::logger().trace("Could not set TCP nodelay option");

    if(auto remote = sock.remote_endpoint(ec); !ec)
    {
      const auto addr = unmapped(remote.address());
      remote_ip = addr.to_string();
      remote_endpoint = (addr.is_v6() ? "[" + remote_ip + "]" : remote_ip) + ":"
                        + std::to_string(remote.port());
    }
    if(auto local = sock.local_endpoint(ec); !ec)
      local_ip = unmapped(local.address()).to_string();
  }

  void run()
  {
    boost::asio::dispatch(m_executor, [self = shared_from_this()] {
      self->do_read_http();
    });
  }

  //! Any thread
  void send(bool text, std::string_view data)
  {
    if(m_stopped.load(std::memory_order_relaxed))
      return;

    if(!reserve(data.size()))
      return;

    boost::asio::dispatch(
        m_executor, [self = shared_from_this(), text, msg = std::string(data)]() mutable {
      self->push_write(text, std::move(msg));
    });
  }

  //! Any thread
  void close()
  {
    boost::asio::dispatch(m_executor, [self = shared_from_this()] {
      self->do_close(websocket::close_code::going_away, "Server shutdown");
    });
  }

  std::string remote_ip;
  std::string remote_endpoint;
  std::string local_ip;
  const std::shared_ptr<beast_server_state>& state() const noexcept { return m_state; }

private:
  enum class phase
  {
    http,
    upgrading,
    open,
    closing,
    done
  };

  //! Any thread; false if the client was found too slow
  bool reserve(std::size_t n)
  {
    const auto before = m_queued.fetch_add(n, std::memory_order_relaxed);
    if(before != 0 && before + n > m_state->limits.write_queue_max)
    {
      m_queued.fetch_sub(n, std::memory_order_relaxed);
      overflow();
      return false;
    }
    return true;
  }

  void do_read_http()
  {
    auto& limits = m_state->limits;
    m_parser.emplace();
    m_parser->header_limit(16000);
    m_parser->body_limit(limits.read_message_max);

    auto& tcp = beast::get_lowest_layer(m_ws);
    tcp.expires_after(limits.http_request_timeout);
    http::async_read(
        tcp, m_buffer, *m_parser,
        [self = shared_from_this()](beast::error_code ec, std::size_t) {
      self->on_read_http(ec);
    });
  }

  void on_read_http(beast::error_code ec)
  {
    if(ec || m_phase != phase::http)
    {
      finish();
      return;
    }

    auto& req = m_parser->get();
    if(websocket::is_upgrade(req))
    {
      auto& limits = m_state->limits;
      m_phase = phase::upgrading;
      beast::get_lowest_layer(m_ws).expires_never();

      websocket::stream_base::timeout opt;
      opt.handshake_timeout = limits.ws_handshake_timeout;
      opt.idle_timeout = limits.ws_idle_timeout;
      opt.keep_alive_pings = true;
      m_ws.set_option(opt);
      m_ws.read_message_max(limits.read_message_max);

      auto& early = m_ws.next_layer().buffer();
      early.commit(boost::asio::buffer_copy(early.prepare(m_buffer.size()), m_buffer.data()));
      m_buffer.consume(m_buffer.size());

      m_ws.async_accept(req, [self = shared_from_this()](beast::error_code ec) {
        self->on_accept_ws(ec);
      });
      return;
    }

    respond_http(req);
  }

  server_reply handle_http(const std::string& target, http::status& status)
  {
    server_reply reply;
    try
    {
      auto self = shared_from_this();
      m_state->invoke([&] {
        if(m_state->on_message)
        {
          reply = m_state->on_message(self, ws_opcode::text, target);
          status = http::status::ok;
        }
      });
    }
    catch(const ossia::node_not_found_error&)
    {
      status = http::status::not_found;
    }
    catch(const ossia::bad_request_error& e)
    {
      ossia::logger().error("Error in request: {} ==> {}", target, e.what());
      status = http::status::bad_request;
    }
    catch(const std::exception& e)
    {
      ossia::logger().error("Error in request: {} ==> {}", target, e.what());
      status = http::status::internal_server_error;
    }
    catch(...)
    {
      ossia::logger().error("Error in request: {}", target);
      status = http::status::internal_server_error;
    }

    return reply;
  }

  void respond_http(const http::request<http::string_body>& req)
  {
    const auto target = std::string(req.target());
    auto status = http::status::upgrade_required;
    server_reply reply;
    if(m_state->serve_http)
    {
      status = http::status::not_found;
      reply = handle_http(target, status);
    }

    auto& res = m_response;
    res.version(req.version());
    res.result(status);
    res.set(http::field::server, "ossia");
    res.set(http::field::access_control_allow_origin, "*");
    res.set(http::field::connection, "close");
    if(status == http::status::upgrade_required)
      res.set(http::field::upgrade, "websocket");
    if(status == http::status::ok)
    {
      switch(reply.type)
      {
        case server_reply::data_type::json:
          res.set(http::field::content_type, "application/json; charset=utf-8");
          break;
        case server_reply::data_type::html:
          res.set(http::field::content_type, "text/html; charset=utf-8");
          break;
        default:
          break;
      }
      res.body() = std::move(reply.data);
    }
    res.prepare_payload();
    if(req.method() == http::verb::head)
      res.body().clear();

    auto& tcp = beast::get_lowest_layer(m_ws);
    tcp.expires_after(m_state->limits.http_response_timeout);
    http::async_write(
        tcp, m_response, [self = shared_from_this()](beast::error_code, std::size_t) {
      beast::error_code ec;
      beast::get_lowest_layer(self->m_ws).socket().shutdown(tcp::socket::shutdown_send, ec);
      self->finish();
    });
  }

  void on_accept_ws(beast::error_code ec)
  {
    if(ec || m_phase != phase::upgrading)
    {
      finish();
      return;
    }

    m_phase = phase::open;
    auto self = shared_from_this();
    m_notified_open = notify("open", [&] {
      if(m_state->on_open)
        m_state->on_open(self);
    });
    if(!m_notified_open)
      do_close(websocket::close_code::going_away, "Server shutdown");

    do_read_ws();
  }

  void do_read_ws()
  {
    m_buffer.clear();
    m_ws.async_read(
        m_buffer, [self = shared_from_this()](beast::error_code ec, std::size_t) {
      self->on_read_ws(ec);
    });
  }

  void on_read_ws(beast::error_code ec)
  {
    if(ec)
    {
      finish();
      return;
    }

    if(m_phase == phase::open)
    {
      const auto opcode = m_ws.got_text() ? ws_opcode::text : ws_opcode::binary;
      const auto data = beast::buffers_to_string(m_buffer.data());
      server_reply reply;
      try
      {
        auto self = shared_from_this();
        m_state->invoke([&] {
          if(m_state->on_message)
            reply = m_state->on_message(self, opcode, data);
        });
      }
      catch(const ossia::node_not_found_error& e)
      {
        ossia::logger().error("Node not found: {} ==> {}", data, e.what());
      }
      catch(const ossia::bad_request_error& e)
      {
        ossia::logger().error("Error in request: {} ==> {}", data, e.what());
      }
      catch(const std::exception& e)
      {
        ossia::logger().error("Error in request: {}", e.what());
      }
      catch(...)
      {
        ossia::logger().error("Error in request");
      }

      if(!reply.data.empty() && reserve(reply.data.size()))
      {
        const bool text = reply.type != server_reply::data_type::binary;
        push_write(text, std::move(reply.data));
      }
    }

    do_read_ws();
  }

  void push_write(bool text, std::string&& msg)
  {
    if(m_phase != phase::open)
    {
      m_queued.fetch_sub(msg.size(), std::memory_order_relaxed);
      return;
    }
    m_queue.emplace_back(text, std::move(msg));
    if(!m_writing)
      do_write();
  }

  void do_write()
  {
    m_writing = true;
    auto& front = m_queue.front();
    m_ws.text(front.first);
    m_ws.async_write(
        boost::asio::buffer(front.second),
        [self = shared_from_this()](beast::error_code ec, std::size_t) {
      self->on_write(ec);
    });
  }

  void on_write(beast::error_code ec)
  {
    m_writing = false;
    m_queued.fetch_sub(m_queue.front().second.size(), std::memory_order_relaxed);
    m_queue.pop_front();

    if(ec)
    {
      abort();
      return;
    }

    if(m_phase == phase::open && !m_queue.empty())
      do_write();
  }

  void overflow()
  {
    if(m_overflowed.exchange(true))
      return;
    boost::asio::dispatch(m_executor, [self = shared_from_this()] {
      ossia::logger().warn(
          "WebSocket client {} does not read: disconnected", self->remote_endpoint);
      self->do_close(websocket::close_code::policy_error, "Too slow");
    });
  }

  void do_close(websocket::close_code code, const char* reason)
  {
    switch(m_phase)
    {
      case phase::http:
      case phase::upgrading:
        abort();
        break;

      case phase::open: {
        m_phase = phase::closing;
        m_stopped.store(true, std::memory_order_relaxed);
        drop_pending();

        m_close_timer.expires_after(m_state->limits.close_timeout);
        m_close_timer.async_wait([self = shared_from_this()](beast::error_code ec) {
          if(!ec)
            self->abort();
        });

        if(m_ws.is_open())
        {
          m_ws.async_close(
              websocket::close_reason{code, reason},
              [self = shared_from_this()](beast::error_code ec) {
            if(ec)
              self->abort();
          });
        }
        else
        {
          abort();
        }
        break;
      }

      case phase::closing:
      case phase::done:
        break;
    }
  }

  void drop_pending()
  {
    const std::size_t keep = m_writing ? 1 : 0;
    while(m_queue.size() > keep)
    {
      m_queued.fetch_sub(m_queue.back().second.size(), std::memory_order_relaxed);
      m_queue.pop_back();
    }
  }

  void abort()
  {
    beast::get_lowest_layer(m_ws).close();
  }

  void finish()
  {
    if(m_phase == phase::done)
      return;
    m_phase = phase::done;
    m_stopped.store(true, std::memory_order_relaxed);
    m_close_timer.cancel();
    drop_pending();
    m_state->untrack(this);

    if(m_notified_open)
    {
      auto self = shared_from_this();
      notify("close", [&] {
        if(m_state->on_close)
          m_state->on_close(self);
      });
    }
  }

  template <typename F>
  bool notify(const char* what, F&& f) noexcept
  {
    try
    {
      return m_state->invoke(std::forward<F>(f));
    }
    catch(const std::exception& e)
    {
      ossia::logger().error("WebSocket server: {} handler: {}", what, e.what());
    }
    catch(...)
    {
      ossia::logger().error("WebSocket server: {} handler failed", what);
    }
    return true;
  }

  const boost::asio::any_io_executor m_executor;
  websocket::stream<prefixed_tcp_stream> m_ws;
  beast::flat_buffer m_buffer;
  std::optional<http::request_parser<http::string_body>> m_parser;
  http::response<http::string_body> m_response;
  boost::asio::steady_timer m_close_timer;
  std::shared_ptr<beast_server_state> m_state;

  std::deque<std::pair<bool, std::string>> m_queue;
  std::atomic_size_t m_queued{};
  std::atomic_bool m_stopped{};
  std::atomic_bool m_overflowed{};
  phase m_phase{phase::http};
  bool m_writing{};
  bool m_notified_open{};
};

void beast_server_state::stop()
{
  {
    std::unique_lock lock{handlers_mutex};
    alive = false;
    if(depth == 0)
      release_handlers(lock);
  }

  std::vector<std::weak_ptr<beast_ws_connection>> to_close;
  {
    ossia::lock_t lock{connections_mutex};
    stopping = true;
    to_close.reserve(connections.size());
    for(auto& [ptr, conn] : connections)
      to_close.push_back(std::move(conn));
    connections.clear();
  }

  for(auto& c : to_close)
    if(auto conn = c.lock())
      conn->close();
}

struct beast_listener : std::enable_shared_from_this<beast_listener>
{
  beast_listener(
      boost::asio::io_context& ctx, std::shared_ptr<beast_server_state> st)
      : context{ctx}
      , state{std::move(st)}
      , acceptor{boost::asio::make_strand(ctx)}
      , retry{acceptor.get_executor()}
  {
  }

  void listen(uint16_t port)
  {
    ossia::lock_t lock{mutex};
    if(acceptor.is_open())
      throw ossia::connection_error{"WebSocket server: already listening"};

    boost::system::error_code ec;
    if(!bind(tcp::v6(), port, ec))
    {
      ec = {};
      if(!bind(tcp::v4(), port, ec))
        throw ossia::connection_error{
            "WebSocket server: cannot listen on port " + std::to_string(port) + ": "
            + ec.message()};
    }

    bound_port = acceptor.local_endpoint(ec).port();
    listening = true;
    accept_next();
  }

  bool bind(const tcp& proto, uint16_t port, boost::system::error_code& ec)
      TS_REQUIRES(mutex)
  {
    acceptor.open(proto, ec);
    if(ec)
      return false;
    [&] {
#if !defined(_WIN32)
      acceptor.set_option(boost::asio::socket_base::reuse_address(true), ec);
      if(ec)
        return;
#endif
      if(proto == tcp::v6())
      {
        acceptor.set_option(boost::asio::ip::v6_only(false), ec);
        if(ec)
          return;
      }
      acceptor.bind(tcp::endpoint{proto, port}, ec);
      if(ec)
        return;
      acceptor.listen(boost::asio::socket_base::max_listen_connections, ec);
    }();
    if(ec)
    {
      boost::system::error_code ignore;
      acceptor.close(ignore);
      return false;
    }
    return true;
  }

  void accept_next() TS_REQUIRES(mutex)
  {
    acceptor.async_accept(
        boost::asio::make_strand(context),
        [self = shared_from_this()](
            boost::system::error_code ec, tcp::socket socket) {
      self->on_accept(ec, std::move(socket));
    });
  }

  void on_accept(boost::system::error_code ec, tcp::socket socket)
  {
    if(ec == boost::asio::error::operation_aborted)
      return;

    ossia::lock_t lock{mutex};
    if(!listening)
      return;

    if(ec)
    {
      // e.g. out of file descriptors: retry later instead of spinning
      ossia::logger().error("WebSocket server: accept error: {}", ec.message());
      retry.expires_after(std::chrono::milliseconds(100));
      retry.async_wait([self = shared_from_this()](boost::system::error_code ec) {
        if(ec)
          return;
        ossia::lock_t lock{self->mutex};
        if(self->listening)
          self->accept_next();
      });
      return;
    }

    auto conn = std::make_shared<beast_ws_connection>(std::move(socket), state);
    if(state->track(conn))
      conn->run();

    accept_next();
  }

  void close()
  {
    ossia::lock_t lock{mutex};
    listening = false;
    boost::system::error_code ec;
    retry.cancel();
    acceptor.close(ec);
  }

  boost::asio::io_context& context;
  std::shared_ptr<beast_server_state> state;
  ossia::mutex_t mutex;
  tcp::acceptor acceptor TS_GUARDED_BY(mutex);
  boost::asio::steady_timer retry TS_GUARDED_BY(mutex);
  std::atomic<uint16_t> bound_port{};
  bool listening TS_GUARDED_BY(mutex){};
};

static std::shared_ptr<beast_ws_connection>
connection_of(const ws_connection_handle& hdl, const beast_server_state& st)
{
  auto conn = std::static_pointer_cast<beast_ws_connection>(hdl.lock());
  if(conn && conn->state().get() == &st)
    return conn;
  return {};
}
}

websocket_server_beast::websocket_server_beast(ossia::net::network_context_ptr ctx)
    : m_context{std::move(ctx)}
    , m_state{std::make_shared<detail::beast_server_state>()}
    , m_listener{std::make_shared<detail::beast_listener>(m_context->context, m_state)}
{
}

websocket_server_beast::~websocket_server_beast()
{
  stop();
}

void websocket_server_beast::set_limits(const websocket_server_limits& l)
{
  m_state->limits = l;
}

void websocket_server_beast::set_serve_http(bool b)
{
  m_state->serve_http = b;
}

void websocket_server_beast::listen(uint16_t port)
{
  m_listener->listen(port);
}

uint16_t websocket_server_beast::local_port() const noexcept
{
  return m_listener->bound_port;
}

void websocket_server_beast::run()
{
  m_context->context.run();
}

void websocket_server_beast::stop()
{
  m_listener->close();
  m_state->stop();
}

void websocket_server_beast::close(ws_connection_handle hdl)
{
  if(auto conn = detail::connection_of(hdl, *m_state))
    conn->close();
}

void websocket_server_beast::set_open_handler(ws_open_handler h)
{
  std::lock_guard lock{m_state->handlers_mutex};
  if(m_state->alive)
    m_state->on_open = std::move(h);
}

void websocket_server_beast::set_close_handler(ws_close_handler h)
{
  std::lock_guard lock{m_state->handlers_mutex};
  if(m_state->alive)
    m_state->on_close = std::move(h);
}

void websocket_server_beast::set_message_handler(ws_server_message_handler h)
{
  std::lock_guard lock{m_state->handlers_mutex};
  if(m_state->alive)
    m_state->on_message = std::move(h);
}

std::string websocket_server_beast::get_remote_ip(const ws_connection_handle& hdl)
{
  if(auto conn = detail::connection_of(hdl, *m_state))
    return conn->remote_ip;
  return {};
}

std::string websocket_server_beast::get_remote_endpoint(const ws_connection_handle& hdl)
{
  if(auto conn = detail::connection_of(hdl, *m_state))
    return conn->remote_endpoint;
  return {};
}

std::string websocket_server_beast::get_local_ip(const ws_connection_handle& hdl)
{
  if(auto conn = detail::connection_of(hdl, *m_state))
    return conn->local_ip;
  return {};
}

void websocket_server_beast::send(
    const ws_connection_handle& hdl, bool text, std::string_view message)
{
  if(auto conn = detail::connection_of(hdl, *m_state))
    conn->send(text, message);
}

void websocket_server_beast::send_message(
    ws_connection_handle hdl, const std::string& message)
{
  send(hdl, true, message);
}

void websocket_server_beast::send_message(
    ws_connection_handle hdl, const server_reply& message)
{
  send(hdl, message.type != server_reply::data_type::binary, message.data);
}

void websocket_server_beast::send_message(
    ws_connection_handle hdl, const rapidjson::StringBuffer& message)
{
  send(hdl, true, std::string_view{message.GetString(), message.GetSize()});
}

void websocket_server_beast::send_binary_message(
    ws_connection_handle hdl, std::string_view message)
{
  send(hdl, false, message);
}

}
#endif
