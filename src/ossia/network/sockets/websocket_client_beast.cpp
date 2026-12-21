#if !defined(__EMSCRIPTEN__)
#include <ossia/network/sockets/websocket_client_beast.hpp>

#include <ossia/detail/json.hpp>

#include <boost/asio/dispatch.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>

#include <atomic>
#include <deque>
#include <exception>
#include <mutex>

namespace ossia::net
{
namespace beast = boost::beast;
namespace websocket = boost::beast::websocket;
using tcp = boost::asio::ip::tcp;

struct websocket_client_beast::session : std::enable_shared_from_this<session>
{
  using strand_type = boost::asio::strand<boost::asio::io_context::executor_type>;
  using stream_type = websocket::stream<beast::tcp_stream>;
  using signal_type = Nano::Signal<void()> websocket_client_interface::*;

  enum class phase : uint8_t
  {
    idle,
    connecting,
    open,
    closing,
    closed
  };

  session(
      boost::asio::io_context& ctx, websocket_client_beast& owner,
      ws_client_message_handler handler)
      : strand{boost::asio::make_strand(ctx)}
      , m_owner{&owner}
      , m_on_message{std::move(handler)}
  {
  }

  struct attempt
  {
    explicit attempt(const strand_type& strand)
        : resolver{strand}
        , timer{strand}
        , ws{strand}
    {
    }

    tcp::resolver resolver;
    boost::asio::steady_timer timer;
    stream_type ws;
    beast::flat_buffer buffer;
    std::deque<std::pair<bool, std::string>> write_queue;
    bool writing{};
  };
  using attempt_ptr = std::shared_ptr<attempt>;

  // Strand only
  strand_type strand;
  attempt_ptr current;
  std::string host_header;
  std::string path;
  std::string target;
  phase state{phase::idle};

  // Any thread
  std::atomic_bool open{false};
  std::atomic_bool stopped{false};
  std::atomic<std::chrono::milliseconds::rep> connect_timeout_ms{
      default_connect_timeout.count()};
  std::atomic<std::size_t> read_message_max{default_read_message_max};

  void request_connect(ws_parsed_uri uri, std::string full_uri)
  {
    boost::asio::post(
        strand, [self = shared_from_this(), uri = std::move(uri),
                 full_uri = std::move(full_uri)]() mutable {
      self->start(std::move(uri), std::move(full_uri));
    });
  }

  void request_failure(std::string full_uri)
  {
    boost::asio::post(
        strand, [self = shared_from_this(), full_uri = std::move(full_uri)] {
      self->retire_current();
      self->target = full_uri;
      self->state = phase::closed;
      if(!self->stopped)
        self->emit(&websocket_client_interface::on_fail);
    });
  }

  void request_stop()
  {
    stopped = true;
    open = false;
    boost::asio::post(strand, [self = shared_from_this()] { self->begin_close(); });
    detach();
  }

  void enqueue_write(bool text, std::string data)
  {
    if(!open)
      return;
    boost::asio::dispatch(
        strand, [self = shared_from_this(), text, data = std::move(data)]() mutable {
      if(self->state != phase::open || !self->current)
        return;
      auto& a = *self->current;
      a.write_queue.emplace_back(text, std::move(data));
      if(!a.writing)
        self->do_write(self->current);
    });
  }

  void detach() noexcept
  {
    ws_client_message_handler released;
    std::lock_guard lock{m_owner_mutex};
    m_owner = nullptr;
    if(m_callback_depth == 0)
      released = std::move(m_on_message);
  }

private:
  void retire_current()
  {
    if(current)
      abort_attempt(*current);
    current.reset();
    open = false;
  }

  static void abort_attempt(attempt& a) noexcept
  {
    a.resolver.cancel();
    a.timer.cancel();
    beast::get_lowest_layer(a.ws).close();
  }

  bool is_current(const attempt_ptr& a) const noexcept { return a == current; }

  template <typename F>
  void arm_timer(const attempt_ptr& a, std::chrono::milliseconds delay, F on_expiry)
  {
    a->timer.expires_after(delay);
    a->timer.async_wait([self = shared_from_this(), a,
                         on_expiry = std::move(on_expiry)](beast::error_code ec) {
      if(ec || !self->is_current(a))
        return;
      on_expiry(*self, *a);
    });
  }

  void start(ws_parsed_uri uri, std::string full_uri)
  {
    if(stopped)
      return;

    retire_current();
    target = std::move(full_uri);
    host_header = websocket_host_header(uri);
    path = uri.path;

    auto a = std::make_shared<attempt>(strand);
    current = a;
    a->ws.set_option(
        websocket::stream_base::timeout::suggested(beast::role_type::client));
    a->ws.set_option(websocket::stream_base::decorator([](websocket::request_type& req) {
      req.set(beast::http::field::user_agent, "ossia");
    }));
    a->ws.read_message_max(read_message_max.load());

    state = phase::connecting;
    arm_timer(
        a, std::chrono::milliseconds{connect_timeout_ms.load()},
        [](session& s, attempt&) {
      if(s.state != phase::connecting)
        return;
      s.fail("connection", beast::error::timeout);
    });

    a->resolver.async_resolve(
        uri.host, uri.port,
        [self = shared_from_this(),
         a](beast::error_code ec, tcp::resolver::results_type results) {
      self->on_resolve(a, ec, std::move(results));
    });
  }

  void on_resolve(
      const attempt_ptr& a, beast::error_code ec, tcp::resolver::results_type results)
  {
    if(!is_current(a) || state != phase::connecting)
      return;
    if(ec)
      return fail("resolve", ec);

    beast::get_lowest_layer(a->ws).async_connect(
        results, [self = shared_from_this(),
                  a](beast::error_code ec, const tcp::resolver::endpoint_type&) {
      self->on_connect(a, ec);
    });
  }

  void on_connect(const attempt_ptr& a, beast::error_code ec)
  {
    if(!is_current(a) || state != phase::connecting)
      return;
    if(ec)
      return fail("connect", ec);

    beast::get_lowest_layer(a->ws).expires_never();
    beast::error_code ignored;
    beast::get_lowest_layer(a->ws).socket().set_option(tcp::no_delay{true}, ignored);

    a->ws.async_handshake(
        host_header, path, [self = shared_from_this(), a](beast::error_code ec) {
      self->on_handshake(a, ec);
    });
  }

  void on_handshake(const attempt_ptr& a, beast::error_code ec)
  {
    if(!is_current(a) || state != phase::connecting)
      return;
    if(ec)
      return fail("handshake", ec);

    a->timer.cancel();
    state = phase::open;
    if(!stopped)
    {
      open = true;
      emit(&websocket_client_interface::on_open);
    }

    if(is_current(a) && (state == phase::open || state == phase::closing))
      do_read(a);
  }

  void fail(const char* step, beast::error_code ec)
  {
    state = phase::closed;
    open = false;
    if(current)
      abort_attempt(*current);
    if(stopped)
      return;
    ossia::logger().error("WebSocket: {} to {} failed: {}", step, target, ec.message());
    emit(&websocket_client_interface::on_fail);
  }

  void do_read(const attempt_ptr& a)
  {
    a->ws.async_read(
        a->buffer, [self = shared_from_this(), a](beast::error_code ec, std::size_t) {
      self->on_read(a, ec);
    });
  }

  void on_read(const attempt_ptr& a, beast::error_code ec)
  {
    if(!is_current(a))
      return;

    if(ec)
    {
      const bool was_open = state == phase::open;
      state = phase::closed;
      open = false;
      abort_attempt(*a);
      if(!a->writing)
        a->write_queue.clear();
      if(was_open && !stopped)
      {
        if(ec != websocket::error::closed)
          ossia::logger().warn("WebSocket: connection to {} lost: {}", target, ec.message());
        emit(&websocket_client_interface::on_close);
      }
      return;
    }

    if(!stopped)
    {
      const auto opcode = a->ws.got_text() ? ws_opcode::text : ws_opcode::binary;
      auto data = beast::buffers_to_string(a->buffer.data());
      a->buffer.consume(a->buffer.size());
      with_owner([&](websocket_client_beast&) {
        if(m_on_message)
        {
          ws_connection_handle hdl;
          m_on_message(hdl, opcode, data);
        }
      });
    }
    else
    {
      a->buffer.consume(a->buffer.size());
    }

    if(is_current(a) && (state == phase::open || state == phase::closing))
      do_read(a);
  }

  void do_write(const attempt_ptr& a)
  {
    a->writing = true;
    a->ws.text(a->write_queue.front().first);
    a->ws.async_write(
        boost::asio::buffer(a->write_queue.front().second),
        [self = shared_from_this(), a](beast::error_code ec, std::size_t) {
      self->on_write(a, ec);
    });
  }

  void on_write(const attempt_ptr& a, beast::error_code ec)
  {
    a->writing = false;
    if(!is_current(a))
    {
      a->write_queue.clear();
      return;
    }

    if(ec || !(state == phase::open || state == phase::closing))
    {
      a->write_queue.clear();
      if(ec && (state == phase::open || state == phase::closing))
      {
        if(!stopped)
          ossia::logger().error("WebSocket: send to {} failed: {}", target, ec.message());
        abort_attempt(*a);
      }
      return;
    }

    a->write_queue.pop_front();
    if(!a->write_queue.empty())
      do_write(a);
    else if(state == phase::closing)
      do_close(a);
  }

  void begin_close()
  {
    switch(state)
    {
      case phase::idle:
      case phase::closed:
        state = phase::closed;
        break;
      case phase::connecting:
        state = phase::closed;
        if(current)
          abort_attempt(*current);
        break;
      case phase::open:
        state = phase::closing;
        arm_timer(current, default_close_timeout, [](session&, attempt& a) {
          abort_attempt(a);
        });
        if(!current->writing)
          do_close(current);
        break;
      case phase::closing:
        break;
    }
  }

  void do_close(const attempt_ptr& a)
  {
    websocket::stream_base::timeout opt;
    a->ws.get_option(opt);
    opt.handshake_timeout = default_close_timeout;
    a->ws.set_option(opt);
    a->ws.async_close(
        websocket::close_code::normal,
        [self = shared_from_this(), a](beast::error_code) {
      if(!self->is_current(a))
        return;
      self->state = phase::closed;
      abort_attempt(*a);
    });
  }

  void emit(signal_type sig)
  {
    with_owner([sig](websocket_client_beast& owner) { (owner.*sig)(); });
  }

  template <typename F>
  void with_owner(F&& f)
  {
    ws_client_message_handler released;
    std::lock_guard lock{m_owner_mutex};
    if(!m_owner)
      return;

    ++m_callback_depth;
    try
    {
      f(*m_owner);
    }
    catch(const std::exception& e)
    {
      ossia::logger().error("WebSocket client callback: {}", e.what());
    }
    catch(...)
    {
      ossia::logger().error("WebSocket client callback: unknown exception");
    }
    --m_callback_depth;

    if(m_callback_depth == 0 && !m_owner)
      released = std::move(m_on_message);
  }

  std::recursive_mutex m_owner_mutex;
  websocket_client_beast* m_owner{};
  ws_client_message_handler m_on_message;
  int m_callback_depth{};
};

websocket_client_beast::websocket_client_beast(boost::asio::io_context& ctx)
    : websocket_client_beast{ctx, ws_client_message_handler{}}
{
}

websocket_client_beast::websocket_client_beast(
    boost::asio::io_context& ctx, ws_client_message_handler handler)
    : m_context{ctx}
    , m_session{std::make_shared<session>(ctx, *this, std::move(handler))}
{
}

websocket_client_beast::websocket_client_beast(ws_client_message_handler handler)
    : m_owned_context{std::make_unique<boost::asio::io_context>()}
    , m_context{*m_owned_context}
    , m_session{std::make_shared<session>(*m_owned_context, *this, std::move(handler))}
{
}

websocket_client_beast::~websocket_client_beast()
{
  stop();
}

void websocket_client_beast::connect(const std::string& uri)
{
  if(m_session->stopped)
    return;

  auto parsed = parse_websocket_uri(uri);
  if(parsed.secure)
  {
    ossia::logger().error(
        "WebSocket: {} needs TLS, which this client does not implement", uri);
    m_session->request_failure(uri);
    return;
  }
  if(!parsed.valid)
  {
    ossia::logger().error("WebSocket: invalid URI {}", uri);
    m_session->request_failure(uri);
    return;
  }

  m_session->request_connect(std::move(parsed), uri);
}

void websocket_client_beast::connect_and_run(const std::string& uri)
{
  connect(uri);
  m_context.run();
  if(m_owned_context)
    m_context.restart();
}

void websocket_client_beast::stop()
{
  m_session->request_stop();
}

bool websocket_client_beast::connected() const
{
  return m_session->open;
}

void websocket_client_beast::send_message(const std::string& request)
{
  m_session->enqueue_write(true, request);
}

void websocket_client_beast::send_message(const rapidjson::StringBuffer& request)
{
  m_session->enqueue_write(true, std::string(request.GetString(), request.GetSize()));
}

void websocket_client_beast::send_binary_message(std::string_view request)
{
  m_session->enqueue_write(false, std::string(request));
}

void websocket_client_beast::set_connect_timeout(std::chrono::milliseconds t) noexcept
{
  m_session->connect_timeout_ms = t.count();
}

void websocket_client_beast::set_read_message_max(std::size_t bytes) noexcept
{
  m_session->read_message_max = bytes;
}

}
#endif
