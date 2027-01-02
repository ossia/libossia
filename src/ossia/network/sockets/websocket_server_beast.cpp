#include <ossia/detail/call_gate.hpp>
#include <ossia/detail/hash_map.hpp>
#include <ossia/detail/json.hpp>
#include <ossia/detail/mutex.hpp>
#include <ossia/network/exceptions.hpp>
#include <ossia/network/sockets/websocket_frame_layer.hpp>
#include <ossia/network/sockets/websocket_server_beast.hpp>
#include <ossia/network/sockets/websocket_write_queue.hpp>

#include <boost/asio/any_completion_handler.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ip/v6_only.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>

#include <atomic>
#include <mutex>
#include <optional>
#include <span>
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

  ossia::call_gate calls;
  std::recursive_mutex handlers_mutex;
  ws_open_handler on_open TS_GUARDED_BY(handlers_mutex);
  ws_close_handler on_close TS_GUARDED_BY(handlers_mutex);
  ws_pong_handler on_pong TS_GUARDED_BY(handlers_mutex);
  ws_server_message_handler on_message TS_GUARDED_BY(handlers_mutex);

  ossia::mutex_t connections_mutex;
  bool stopping TS_GUARDED_BY(connections_mutex){};
  ossia::hash_map<beast_ws_connection*, std::weak_ptr<beast_ws_connection>>
      connections TS_GUARDED_BY(connections_mutex);

  //! Runs f with the handlers unless the server is stopped; false if it was.
  //! stop() does not take handlers_mutex, so that a handler waiting for a lock
  //! that the caller of stop() holds does not block it. A handler waiting for
  //! handlers_mutex has not entered the gate yet, so stop() does not wait for it.
  template <typename F>
  bool invoke(F&& f)
  {
    std::lock_guard lock{handlers_mutex};
    ossia::call_gate::scope call{calls};
    if(!call)
      return false;
    f();
    return true;
  }

  //! Waits for the handlers running on other threads; drops them and what they
  //! captured once none runs
  void wait()
  {
    calls.wait();
    if(!calls.idle())
      return;
    std::unique_lock lock{handlers_mutex};
    auto o = std::move(on_open);
    auto c = std::move(on_close);
    auto p = std::move(on_pong);
    auto m = std::move(on_message);
    on_open = {};
    on_close = {};
    on_pong = {};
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

using raw_write_handler
    = boost::asio::any_completion_handler<void(beast::error_code, std::size_t)>;

struct prefixed_tcp_stream : websocket_frame_layer<beast::tcp_stream>
{
  using websocket_frame_layer::websocket_frame_layer;

  template <typename ConstBufferSequence, typename WriteHandler>
  auto async_write_some(const ConstBufferSequence& buffers, WriteHandler&& handler)
  {
    return boost::asio::async_initiate<WriteHandler, void(beast::error_code, std::size_t)>(
        [this](raw_write_handler h, const ConstBufferSequence& b) {
      write_raw(b, std::move(h));
    }, handler, buffers);
  }

  template <typename ConstBufferSequence>
  void write_raw(const ConstBufferSequence& buffers, raw_write_handler h);

  std::weak_ptr<beast_ws_connection> owner;
};

inline void
teardown(beast::role_type role, prefixed_tcp_stream& s, beast::error_code& ec)
{
  using websocket::teardown;
  teardown(role, s.next_layer(), ec);
}

template <typename Handler>
auto async_teardown(beast::role_type role, prefixed_tcp_stream& s, Handler&& h)
{
  auto& sock = s.next_layer().socket();
  return boost::asio::async_compose<Handler, void(beast::error_code)>(
      [&sock, role, buf = std::unique_ptr<char[]>{}](
          auto& self, beast::error_code ec = {}, std::size_t = 0) mutable {
    constexpr std::size_t size = 4096;
    if(!buf)
    {
      buf = std::make_unique_for_overwrite<char[]>(size);
      if(role == beast::role_type::server)
        sock.shutdown(tcp::socket::shutdown_send, ec);
    }
    else if(ec)
    {
      if(ec == boost::asio::error::eof)
      {
        ec = {};
        if(role == beast::role_type::client)
          sock.shutdown(tcp::socket::shutdown_send, ec);
      }
      beast::error_code ignored;
      sock.close(ignored);
      self.complete(ec);
      return;
    }
    sock.async_read_some(boost::asio::buffer(buf.get(), size), std::move(self));
  }, h, sock);
}

class beast_ws_connection final
    : public std::enable_shared_from_this<beast_ws_connection>
{
public:
  beast_ws_connection(tcp::socket&& socket, std::shared_ptr<beast_server_state> st)
      : m_executor{socket.get_executor()}
      , m_ws{std::move(socket)}
      , m_close_timer{m_executor}
      , m_ping_timer{m_executor}
      , m_pong_timer{m_executor}
      , m_state{std::move(st)}
  {
    m_frames.reserve(max_frames_per_write);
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
    m_ws.next_layer().owner = weak_from_this();
    boost::asio::dispatch(m_executor, [self = shared_from_this()] {
      self->do_read_http();
    });
  }

  //! Any thread
  void send(bool text, std::string_view data)
  {
    if(m_stopped.load(std::memory_order_relaxed))
      return;

    const std::size_t cost = data.size() + detail::ws_send_queue::frame_overhead;
    if(!reserve(cost))
      return;

    if(!enqueue(text, data))
    {
      m_queued.fetch_sub(cost, std::memory_order_relaxed);
      overflow();
      return;
    }

    if(!m_flush_scheduled.exchange(true, std::memory_order_seq_cst))
      boost::asio::post(m_executor, [self = shared_from_this()] { self->flush(); });
  }

  bool ping(std::string_view payload, std::chrono::milliseconds answer_within)
  {
    if(payload.size() > 125 || m_stopped.load(std::memory_order_relaxed))
      return false;

    // Counted, but beyond the limit: one ping for each start of a stream does
    // not disconnect a client whose queue is full, and is not lost either
    const std::size_t cost = payload.size() + detail::ws_send_queue::frame_overhead;
    m_queued.fetch_add(cost, std::memory_order_relaxed);

    if(!enqueue_frame(char(0x89), payload))
    {
      m_queued.fetch_sub(cost, std::memory_order_relaxed);
      overflow();
      return false;
    }

    if(!m_flush_scheduled.exchange(true, std::memory_order_seq_cst))
      boost::asio::post(m_executor, [self = shared_from_this()] { self->flush(); });

    boost::asio::post(
        m_executor, [self = shared_from_this(), awaited = std::string{payload},
                     answer_within]() mutable {
      self->await_pong(std::move(awaited), answer_within);
    });
    return true;
  }

  //! Strand
  void await_pong(std::string payload, std::chrono::milliseconds answer_within)
  {
    if(m_phase != phase::open)
      return;
    m_awaited_pong = std::move(payload);
    m_pong_timer.expires_after(answer_within);
    m_pong_timer.async_wait([w = weak_from_this(), awaited = *m_awaited_pong](
                                beast::error_code ec) {
      if(ec)
        return;
      auto self = w.lock();
      if(!self || self->m_phase != phase::open || self->m_awaited_pong != awaited)
        return;
      self->m_awaited_pong.reset();
      self->notify("pong", [&] {
        if(self->m_state->on_pong)
          self->m_state->on_pong(self, awaited, false);
      });
    });
  }

  //! Strand; what Beast writes itself: handshake reply, control frames
  template <typename ConstBufferSequence>
  void write_raw(const ConstBufferSequence& buffers, raw_write_handler h)
  {
    if(m_write_error)
    {
      complete_raw(std::move(h), m_write_error, 0);
      return;
    }
    const auto n = boost::asio::buffer_size(buffers);
    const auto old = m_out_next.size();
    m_out_next.resize(old + n);
    boost::asio::buffer_copy(boost::asio::buffer(m_out_next.data() + old, n), buffers);
    m_raw_next.push_back({std::move(h), n});
    flush();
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
  enum class phase : uint8_t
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
      if(limits.ws_idle_timeout.count() > 0)
      {
        opt.idle_timeout = limits.ws_idle_timeout;
        opt.keep_alive_pings = true;
      }
      else
      {
        opt.idle_timeout = websocket::stream_base::none();
        opt.keep_alive_pings = false;
      }
      m_ws.set_option(opt);
      m_ws.read_message_max(limits.read_message_max);
      m_ws.control_callback(
          [this](websocket::frame_type kind, beast::string_view payload) {
        if(kind != websocket::frame_type::pong || m_phase != phase::open)
          return;
        const std::string_view answer{payload.data(), payload.size()};
        if(m_awaited_pong && answer == *m_awaited_pong)
        {
          m_awaited_pong.reset();
          m_pong_timer.cancel();
        }
        auto self = shared_from_this();
        notify("pong", [&] {
          if(m_state->on_pong)
            m_state->on_pong(self, answer, true);
        });
      });

      m_ws.next_layer().start_frames();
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

    m_writer.emplace(m_response);
    // Without a limit, a part is everything that is left, and on Windows a
    // write completes only once its last byte has been taken
    m_writer->limit(64 * 1024);
    write_http_some();
  }

  // The timeout applies to each part, not to the whole reply: a client that
  // keeps reading a large one slowly gets all of it
  void write_http_some()
  {
    auto& tcp = beast::get_lowest_layer(m_ws);
    tcp.expires_after(m_state->limits.http_response_timeout);
    http::async_write_some(
        tcp, *m_writer, [self = shared_from_this()](beast::error_code ec, std::size_t) {
      if(!ec && !self->m_writer->is_done())
      {
        self->write_http_some();
        return;
      }
      if(ec)
      {
        self->finish();
        return;
      }
      auto& stream = beast::get_lowest_layer(self->m_ws);
      stream.socket().shutdown(tcp::socket::shutdown_send, ec);
      stream.expires_after(self->m_state->limits.close_timeout);
      self->m_buffer.clear();
      self->drain_http();
    });
  }

  void drain_http()
  {
    beast::get_lowest_layer(m_ws).async_read_some(
        m_buffer.prepare(4096),
        [self = shared_from_this()](beast::error_code ec, std::size_t) {
      if(ec)
        self->finish();
      else
        self->drain_http();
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
    m_beast_read = std::chrono::steady_clock::now();
    if(m_state->limits.ws_idle_timeout.count() <= 0
       && m_state->limits.ws_ping_interval.count() > 0)
      arm_ping();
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
    auto& layer = m_ws.next_layer();
    prefixed_tcp_stream::frame f;
    for(int n = 0; m_phase == phase::open
                   && layer.front_binary_frame(m_state->limits.read_message_max, true, f);
        n++)
    {
      if(n == max_inline_batch)
      {
        const auto idle = m_state->limits.ws_idle_timeout;
        if(std::chrono::steady_clock::now() - m_beast_read
           >= (idle.count() > 0 ? idle / 4 : std::chrono::milliseconds{1000}))
          break;
        boost::asio::post(m_executor, [self = shared_from_this()] { self->do_read_ws(); });
        return;
      }
      m_message.assign(f.data, f.size);
      mask_in_place(reinterpret_cast<unsigned char*>(m_message.data()), f.size, f.key);
      layer.drop(f.total);
      on_message(ws_opcode::binary);
    }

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

    m_beast_read = std::chrono::steady_clock::now();
    if(m_phase == phase::open)
    {
      const auto data = m_buffer.data();
      m_message.assign(static_cast<const char*>(data.data()), data.size());
      m_buffer.clear();
      on_message(m_ws.got_text() ? ws_opcode::text : ws_opcode::binary);
    }

    do_read_ws();
  }

  void on_message(ws_opcode opcode)
  {
    const auto& data = m_message;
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

    const std::size_t cost = reply.data.size() + detail::ws_send_queue::frame_overhead;
    if(!reply.data.empty() && reserve(cost))
    {
      if(enqueue(reply.type != server_reply::data_type::binary, reply.data))
      {
        flush();
      }
      else
      {
        m_queued.fetch_sub(cost, std::memory_order_relaxed);
        overflow();
      }
    }

    if(m_message.capacity() > max_kept_capacity)
      std::string{}.swap(m_message);
  }

  //! Any thread; false if the queue is full
  bool enqueue(bool text, std::string_view data)
  {
    return enqueue_frame(char(text ? 0x81 : 0x82), data);
  }

  bool enqueue_frame(char first, std::string_view data)
  {
    const std::size_t n = data.size();
    char header[10];
    std::size_t header_size = 2;
    header[0] = first;
    if(n < 126)
    {
      header[1] = char(n);
    }
    else if(n < 65536)
    {
      header[1] = 126;
      header[2] = char(n >> 8);
      header[3] = char(n);
      header_size = 4;
    }
    else
    {
      header[1] = 127;
      for(int i = 0; i < 8; i++)
        header[2 + i] = char(uint64_t(n) >> (56 - 8 * i));
      header_size = 10;
    }

    return m_queue.push({header, header_size}, data);
  }

  void flush()
  {
    if(m_writing)
      return;

    if(!m_out_next.empty())
      m_out.swap(m_out_next);
    m_raw.swap(m_raw_next);
    m_flush_scheduled.exchange(false, std::memory_order_seq_cst);
    if(m_phase == phase::open && m_ws.is_open() && !m_write_error)
    {
      while(m_frames.size() < max_frames_per_write)
      {
        auto* f = m_queue.pop();
        if(!f)
          break;
        m_out_payload += f->cost;
        m_frames.push_back(f);
      }
    }
    else
    {
      m_queued.fetch_sub(m_queue.drop_all(), std::memory_order_relaxed);
    }

    if(m_out.empty() && m_frames.empty())
    {
      for(auto& op : m_raw)
        complete_raw(std::move(op.handler), {}, 0);
      m_raw.clear();
      return;
    }

    m_writing = true;
    detail::ws_gather(m_iov, m_out, m_frames);
    boost::asio::async_write(
        beast::get_lowest_layer(m_ws), std::span<const boost::asio::const_buffer>{m_iov},
        write_completion{shared_from_this()});
  }

  //! Destroyed without being invoked, it destroys the parked raw writes
  struct write_completion
  {
    std::shared_ptr<beast_ws_connection> self;

    explicit write_completion(std::shared_ptr<beast_ws_connection> s) noexcept
        : self{std::move(s)}
    {
    }
    write_completion(write_completion&&) noexcept = default;
    write_completion& operator=(write_completion&&) = delete;
    ~write_completion()
    {
      if(self)
        self->drop_raw();
    }

    void operator()(beast::error_code ec, std::size_t)
    {
      const auto s = std::move(self);
      s->on_write(ec);
    }
  };

  void drop_raw() noexcept
  {
    auto raw = std::move(m_raw);
    auto next = std::move(m_raw_next);
    m_raw.clear();
    m_raw_next.clear();
  }

  void on_write(beast::error_code ec)
  {
    m_writing = false;
    m_queued.fetch_sub(m_out_payload, std::memory_order_relaxed);
    m_out_payload = 0;
    m_out.clear();
    if(m_out.capacity() > max_kept_capacity)
      std::string{}.swap(m_out);
    for(auto* f : m_frames)
      m_queue.recycle(f);
    m_frames.clear();

    for(auto& op : m_raw)
      complete_raw(std::move(op.handler), ec, ec ? 0 : op.size);
    m_raw.clear();

    if(ec)
    {
      m_write_error = ec;
      for(auto& op : m_raw_next)
        complete_raw(std::move(op.handler), ec, 0);
      m_raw_next.clear();
      m_out_next.clear();
      drop_pending();
      abort();
      return;
    }

    flush();
  }

  void complete_raw(raw_write_handler h, beast::error_code ec, std::size_t n)
  {
    boost::asio::post(m_executor, beast::bind_handler(std::move(h), ec, n));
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

  void arm_ping()
  {
    m_ping_timer.expires_after(m_state->limits.ws_ping_interval);
    m_ping_timer.async_wait([w = weak_from_this()](beast::error_code ec) {
      if(ec)
        return;
      if(auto self = w.lock())
        self->on_ping();
    });
  }

  void on_ping()
  {
    if(m_phase != phase::open)
      return;
    if(!m_ping_in_flight)
    {
      m_ping_in_flight = true;
      m_ws.async_ping({}, [w = weak_from_this()](beast::error_code) {
        if(auto self = w.lock())
          self->m_ping_in_flight = false;
      });
    }
    arm_ping();
  }

  void drop_pending()
  {
    m_queued.fetch_sub(m_queue.drop_all(), std::memory_order_relaxed);
    m_flush_scheduled.store(false, std::memory_order_seq_cst);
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
    m_ping_timer.cancel();
    m_pong_timer.cancel();
    drop_pending();
    if(m_writing)
      abort();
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
  std::string m_message;
  std::optional<http::request_parser<http::string_body>> m_parser;
  http::response<http::string_body> m_response;
  std::optional<http::response_serializer<http::string_body>> m_writer;
  boost::asio::steady_timer m_close_timer;
  boost::asio::steady_timer m_ping_timer;
  boost::asio::steady_timer m_pong_timer;
  std::optional<std::string> m_awaited_pong;
  std::shared_ptr<beast_server_state> m_state;

  struct raw_write
  {
    raw_write_handler handler;
    std::size_t size{};
  };
  static constexpr std::size_t max_kept_capacity = 1024 * 1024;
  static constexpr int max_inline_batch = 64;

  static constexpr std::size_t max_frames_per_write = 1024;

  detail::ws_send_queue m_queue{256, 1 << 20};

  std::string m_out;
  std::vector<detail::ws_frame*> m_frames;
  std::vector<boost::asio::const_buffer> m_iov;
  std::size_t m_out_payload{};
  std::vector<raw_write> m_raw;
  std::string m_out_next;
  std::vector<raw_write> m_raw_next;
  beast::error_code m_write_error;

  std::atomic_size_t m_queued{};
  std::chrono::steady_clock::time_point m_beast_read;
  phase m_phase{phase::http};
  std::atomic_bool m_flush_scheduled{};
  std::atomic_bool m_stopped{};
  std::atomic_bool m_overflowed{};
  bool m_writing{};
  bool m_notified_open{};
  bool m_ping_in_flight{};
};

template <typename ConstBufferSequence>
void prefixed_tcp_stream::write_raw(
    const ConstBufferSequence& buffers, raw_write_handler h)
{
  auto conn = owner.lock();
  if(!conn)
  {
    boost::asio::post(
        get_executor(),
        beast::bind_handler(std::move(h), boost::asio::error::operation_aborted, 0));
    return;
  }
  conn->write_raw(buffers, std::move(h));
}

void beast_server_state::stop()
{
  calls.close();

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
#if defined(__APPLE__)
    if(port != 0 && ipv4_port_taken(port))
      throw ossia::connection_error{
          "WebSocket server: cannot listen on port " + std::to_string(port)
          + ": Address already in use"};
#endif
    if(!bind(tcp::v6(), port, ec))
    {
      if(ec == boost::asio::error::address_in_use
         || ec == boost::asio::error::access_denied)
        throw ossia::connection_error{
            "WebSocket server: cannot listen on port " + std::to_string(port) + ": "
            + ec.message()};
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

#if defined(__APPLE__)
  bool ipv4_port_taken(uint16_t port)
  {
    tcp::acceptor probe{context};
    boost::system::error_code ec;
    probe.open(tcp::v4(), ec);
    if(ec)
      return false;
    probe.set_option(boost::asio::socket_base::reuse_address(true), ec);
    probe.bind(tcp::endpoint{tcp::v4(), port}, ec);
    return ec == boost::asio::error::address_in_use;
  }
#endif

  bool bind(const tcp& proto, uint16_t port, boost::system::error_code& ec)
      TS_REQUIRES(mutex)
  {
    acceptor.open(proto, ec);
    if(ec)
      return false;
    [&] {
#if defined(_WIN32)
      acceptor.set_option(
          boost::asio::detail::socket_option::boolean<SOL_SOCKET, SO_EXCLUSIVEADDRUSE>{
              true},
          ec);
#else
      acceptor.set_option(boost::asio::socket_base::reuse_address(true), ec);
#endif
      if(ec)
        return;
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

const websocket_server_limits& websocket_server_beast::limits() const noexcept
{
  return m_state->limits;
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
  stop_without_waiting();
  wait_idle();
}

void websocket_server_beast::stop_without_waiting()
{
  m_listener->close();
  m_state->stop();
}

void websocket_server_beast::wait_idle()
{
  m_state->wait();
}

void websocket_server_beast::close(ws_connection_handle hdl)
{
  if(auto conn = detail::connection_of(hdl, *m_state))
    conn->close();
}

void websocket_server_beast::set_open_handler(ws_open_handler h)
{
  std::lock_guard lock{m_state->handlers_mutex};
  if(!m_state->calls.closed())
    m_state->on_open = std::move(h);
}

void websocket_server_beast::set_close_handler(ws_close_handler h)
{
  std::lock_guard lock{m_state->handlers_mutex};
  if(!m_state->calls.closed())
    m_state->on_close = std::move(h);
}

void websocket_server_beast::set_pong_handler(ws_pong_handler h)
{
  std::lock_guard lock{m_state->handlers_mutex};
  if(!m_state->calls.closed())
    m_state->on_pong = std::move(h);
}

bool websocket_server_beast::ping(
    const ws_connection_handle& hdl, std::string_view payload,
    std::chrono::milliseconds answer_within)
{
  if(auto conn = detail::connection_of(hdl, *m_state))
    return conn->ping(payload, answer_within);
  return false;
}

void websocket_server_beast::set_message_handler(ws_server_message_handler h)
{
  std::lock_guard lock{m_state->handlers_mutex};
  if(!m_state->calls.closed())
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
