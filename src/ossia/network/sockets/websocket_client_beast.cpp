#include <ossia/network/sockets/websocket_client_beast.hpp>
#include <ossia/network/sockets/websocket_frame_layer.hpp>
#include <ossia/network/sockets/websocket_write_queue.hpp>

#include <ossia/detail/json.hpp>
#include <ossia/detail/mutex.hpp>

#include <boost/asio/any_completion_handler.hpp>
#include <boost/asio/append.hpp>
#include <boost/asio/bind_immediate_executor.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/websocket/detail/prng.hpp>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <exception>
#include <functional>
#include <limits>
#include <mutex>
#include <span>
#include <vector>

namespace ossia::net
{
namespace beast = boost::beast;
namespace websocket = boost::beast::websocket;
using tcp = boost::asio::ip::tcp;

namespace
{
using client_strand = boost::asio::strand<boost::asio::io_context::executor_type>;
using client_socket = boost::asio::basic_stream_socket<tcp, client_strand>;
using raw_write_handler
    = boost::asio::any_completion_handler<void(beast::error_code, std::size_t)>;
using raw_writer = std::function<void(std::string, raw_write_handler)>;

class client_read_layer : public detail::websocket_frame_layer<client_socket>
{
public:
  using websocket_frame_layer::websocket_frame_layer;

  template <typename ConstBufferSequence, typename WriteHandler>
  auto async_write_some(const ConstBufferSequence& buffers, WriteHandler&& handler)
  {
    return boost::asio::async_initiate<WriteHandler, void(beast::error_code, std::size_t)>(
        [this](raw_write_handler h, const ConstBufferSequence& b) {
      if(m_writer)
        m_writer(beast::buffers_to_string(b), std::move(h));
      else
        next_layer().async_write_some(b, std::move(h));
    }, handler, buffers);
  }

  //! After the handshake, what Beast writes goes to `w`
  void set_writer(raw_writer w) { m_writer = std::move(w); }

private:
  raw_writer m_writer;
};

inline void
teardown(beast::role_type role, client_read_layer& s, beast::error_code& ec)
{
  using websocket::teardown;
  teardown(role, s.next_layer(), ec);
}

template <typename Handler>
void async_teardown(beast::role_type role, client_read_layer& s, Handler&& h)
{
  using websocket::async_teardown;
  async_teardown(role, s.next_layer(), std::forward<Handler>(h));
}
}

struct websocket_client_beast::session : std::enable_shared_from_this<session>
{
  using strand_type = client_strand;
  using stream_type = websocket::stream<client_read_layer>;
  using signal_type = Nano::Signal<void()> websocket_client_interface::*;
  static constexpr int max_inline_batch = 64;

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
        , keepalive{strand}
        , ws{strand}
    {
      frames.reserve(max_frames_per_write);
    }

    tcp::resolver resolver;
    boost::asio::steady_timer timer;
    boost::asio::steady_timer keepalive;
    stream_type ws;
    beast::flat_buffer buffer;
    std::string message;

    struct raw_write
    {
      raw_write_handler handler;
      std::size_t size{};
    };
    std::string out;
    std::vector<detail::ws_frame*> frames;
    std::size_t frames_payload{};
    std::vector<boost::asio::const_buffer> iov;
    std::vector<raw_write> raw;
    std::string out_next;
    std::vector<raw_write> raw_next;
    beast::error_code write_error;
    std::uint64_t epoch{};
    std::chrono::steady_clock::time_point last_received{}, next_ping{};
    std::chrono::milliseconds ping_interval{}, idle_timeout{};
    uint64_t bytes_seen{};
    bool ping_in_flight{};
    bool writing{};
    bool close_sent{};
    bool starting_read{};
    bool read_done_inline{};
    int inline_batch{};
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
  std::atomic<std::uint64_t> open_epoch{0};
  std::atomic_bool stopped{false};
  std::atomic_bool prefer_ipv4{false};
  std::atomic<std::chrono::milliseconds::rep> connect_timeout_ms{
      default_connect_timeout.count()};
  std::atomic<std::size_t> read_message_max{default_read_message_max};
  std::atomic<std::chrono::milliseconds::rep> ping_interval_ms{
      default_ping_interval.count()};
  std::atomic<std::chrono::milliseconds::rep> idle_timeout_ms{
      default_idle_timeout.count()};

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
    if(!stopped.exchange(true))
      boost::asio::post(strand, [self = shared_from_this()] { self->begin_close(); });
    open_epoch = 0;
    detach();
  }

  bool request_stop_without_waiting()
  {
    if(!stopped.exchange(true))
      boost::asio::post(strand, [self = shared_from_this()] { self->begin_close(); });
    open_epoch = 0;
    m_detached = true;

    ws_client_message_handler released;
    std::unique_lock lock{m_owner_mutex, std::try_to_lock};
    if(!lock)
      return false;
    released = detach_locked();
    return m_callback_depth == 0;
  }

  //! Any thread; the frame is masked on the strand
  void enqueue_write(bool text, std::string_view data)
  {
    const auto epoch = open_epoch.load();
    if(!epoch)
      return;

    const std::size_t n = data.size();
    char header[14]{};
    std::size_t header_size = 2;
    header[0] = char(text ? 0x81 : 0x82);
    if(n < 126)
    {
      header[1] = char(0x80 | n);
    }
    else if(n < 65536)
    {
      header[1] = char(0x80 | 126);
      header[2] = char(n >> 8);
      header[3] = char(n);
      header_size = 4;
    }
    else
    {
      header[1] = char(0x80 | 127);
      for(int i = 0; i < 8; i++)
        header[2 + i] = char(uint64_t(n) >> (56 - 8 * i));
      header_size = 10;
    }

    const std::size_t cost = n + detail::ws_send_queue::frame_overhead;
    const auto before = m_queued.fetch_add(cost, std::memory_order_relaxed);
    if((before != 0 && before + cost > write_queue_max)
       || !m_queue.push({header, header_size + 4}, data, epoch))
    {
      m_queued.fetch_sub(cost, std::memory_order_relaxed);
      overflow(epoch);
      return;
    }
    if(!m_flush_scheduled.exchange(true, std::memory_order_seq_cst))
      boost::asio::post(strand, [self = shared_from_this()] {
        if(self->current)
          self->flush(self->current);
        else
          self->drop_pending();
      });
  }

  void overflow(std::uint64_t epoch)
  {
    if(m_overflowed.exchange(true))
      return;
    boost::asio::post(strand, [self = shared_from_this(), epoch] {
      self->m_overflowed = false;
      if(!self->current || self->state != phase::open || self->current->epoch != epoch)
        return;
      ossia::logger().warn("WebSocket: {} does not read: disconnected", self->target);
      abort_attempt(*self->current);
    });
  }

  void detach() noexcept
  {
    m_detached = true;
    if(m_released)
      return;
    ws_client_message_handler released;
    std::lock_guard lock{m_owner_mutex};
    released = detach_locked();
  }

private:
  [[nodiscard]] ws_client_message_handler detach_locked() noexcept
  {
    m_owner = nullptr;
    if(m_callback_depth == 0)
    {
      m_released = true;
      return std::move(m_on_message);
    }
    return {};
  }

  void retire_current()
  {
    if(current)
      abort_attempt(*current);
    current.reset();
    open_epoch = 0;
    drop_pending();
  }

  static void abort_attempt(attempt& a) noexcept
  {
    a.resolver.cancel();
    a.timer.cancel();
    a.keepalive.cancel();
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

    if(prefer_ipv4)
    {
      std::vector<tcp::endpoint> endpoints;
      for(const auto& r : results)
        endpoints.push_back(r.endpoint());
      std::stable_partition(endpoints.begin(), endpoints.end(), [](const auto& e) {
        return e.address().is_v4();
      });
      return connect_to(a, endpoints);
    }
    connect_to(a, results);
  }

  template <typename Endpoints>
  void connect_to(const attempt_ptr& a, const Endpoints& endpoints)
  {
    boost::asio::async_connect(
        beast::get_lowest_layer(a->ws), endpoints,
        [self = shared_from_this(),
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

    beast::error_code ignored;
    beast::get_lowest_layer(a->ws).set_option(tcp::no_delay{true}, ignored);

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
    a->ws.next_layer().set_writer(
        [w = weak_from_this(), wa = std::weak_ptr<attempt>{a}, ex = strand](
            std::string bytes, raw_write_handler h) {
      auto self = w.lock();
      auto a = wa.lock();
      if(!self || !a)
      {
        complete_raw(ex, std::move(h), boost::asio::error::operation_aborted, 0);
        return;
      }
      self->write_raw(a, std::move(bytes), std::move(h));
    });
    a->ws.next_layer().start_frames();
    state = phase::open;
    start_keepalive(a);
    if(!stopped)
    {
      a->epoch = ++m_epochs;
      open_epoch = a->epoch;
      emit(&websocket_client_interface::on_open);
    }

    if(is_current(a) && (state == phase::open || state == phase::closing))
      do_read(a);
  }

  void start_keepalive(const attempt_ptr& a)
  {
    using ms = std::chrono::milliseconds;
    const auto idle = ms{idle_timeout_ms.load()};
    if(idle.count() <= 0)
      return;
    auto ping = ms{ping_interval_ms.load()};
    if(ping.count() <= 0 || ping >= idle)
    {
      ossia::logger().warn(
          "WebSocket: a ping interval of {} ms does not fit an idle timeout of {} ms, "
          "{} ms is used",
          ping.count(), idle.count(), (idle / 2).count());
      ping = idle / 2;
    }
    const auto now = std::chrono::steady_clock::now();
    a->ping_interval = ping;
    a->idle_timeout = idle;
    a->bytes_seen = a->ws.next_layer().bytes_received();
    a->last_received = now;
    a->next_ping = now + ping;
    arm_keepalive(a);
  }

  void arm_keepalive(const attempt_ptr& a)
  {
    a->keepalive.expires_at(std::min(a->next_ping, a->last_received + a->idle_timeout));
    a->keepalive.async_wait(
        [w = weak_from_this(), wa = std::weak_ptr<attempt>{a}](beast::error_code ec) {
      if(ec)
        return;
      auto self = w.lock();
      auto a = wa.lock();
      if(self && a)
        self->on_keepalive(a);
    });
  }

  void on_keepalive(const attempt_ptr& a)
  {
    if(!is_current(a) || state != phase::open)
      return;

    const auto now = std::chrono::steady_clock::now();
    if(const auto bytes = a->ws.next_layer().bytes_received(); bytes != a->bytes_seen)
    {
      a->bytes_seen = bytes;
      a->last_received = now;
    }

    if(now - a->last_received >= a->idle_timeout)
    {
      ossia::logger().warn(
          "WebSocket: nothing from {} for {} ms, the connection is closed", target,
          a->idle_timeout.count());
      beast::error_code ignored;
      beast::get_lowest_layer(a->ws).close(ignored);
      return;
    }

    if(now >= a->next_ping)
    {
      if(!a->ping_in_flight)
      {
        a->ping_in_flight = true;
        a->ws.async_ping(
            {}, [wa = std::weak_ptr<attempt>{a}](beast::error_code) {
          if(auto a = wa.lock())
            a->ping_in_flight = false;
        });
      }
      a->next_ping = now + a->ping_interval;
    }
    arm_keepalive(a);
  }

  void fail(const char* step, beast::error_code ec)
  {
    state = phase::closed;
    open_epoch = 0;
    drop_pending();
    if(current)
      abort_attempt(*current);
    if(stopped)
      return;
    ossia::logger().error("WebSocket: {} to {} failed: {}", step, target, ec.message());
    emit(&websocket_client_interface::on_fail);
  }

  void do_read(const attempt_ptr& a)
  {
    do
    {
      if(!read_buffered(a))
        return;
      if(a->inline_batch >= max_inline_batch)
      {
        a->inline_batch = 0;
        boost::asio::post(strand, [self = shared_from_this(), a] {
          if(self->is_current(a)
             && (self->state == phase::open || self->state == phase::closing))
            self->do_read(a);
        });
        return;
      }
      a->read_done_inline = false;
      a->starting_read = true;
      a->ws.async_read(
          a->buffer, boost::asio::bind_immediate_executor(
                         strand, [self = shared_from_this(),
                                  a](beast::error_code ec, std::size_t) {
        self->on_read(a, ec);
      }));
      a->starting_read = false;
      if(!a->read_done_inline)
        a->inline_batch = 0;
    } while(a->read_done_inline);
  }

  bool read_buffered(const attempt_ptr& a)
  {
    auto& layer = a->ws.next_layer();
    client_read_layer::frame f;
    while(state == phase::open && a->inline_batch < max_inline_batch
          && layer.front_binary_frame(a->ws.read_message_max(), false, f))
    {
      if(!stopped)
        a->message.assign(f.data, f.size);
      layer.drop(f.total);
      ++a->inline_batch;
      deliver(*a, ws_opcode::binary);
      if(!is_current(a))
        return false;
    }
    return is_current(a) && (state == phase::open || state == phase::closing);
  }

  void deliver(attempt& a, ws_opcode opcode)
  {
    if(stopped)
      return;
    with_owner([&](websocket_client_beast&) {
      if(m_on_message)
      {
        ws_connection_handle hdl;
        m_on_message(hdl, opcode, a.message);
      }
    });
  }

  void read_next(const attempt_ptr& a)
  {
    if(a->starting_read)
      a->read_done_inline = true;
    else
      do_read(a);
  }

  void on_read(const attempt_ptr& a, beast::error_code ec)
  {
    if(!is_current(a))
      return;

    if(ec)
    {
      const bool was_open = state == phase::open;
      state = phase::closed;
      open_epoch = 0;
      abort_attempt(*a);
      drop_pending();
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
      const auto data = a->buffer.data();
      a->message.assign(static_cast<const char*>(data.data()), data.size());
    }
    a->buffer.consume(a->buffer.size());
    ++a->inline_batch;
    deliver(*a, a->ws.got_text() ? ws_opcode::text : ws_opcode::binary);

    if(is_current(a) && (state == phase::open || state == phase::closing))
      read_next(a);
  }

  void write_raw(const attempt_ptr& a, std::string bytes, raw_write_handler h)
  {
    if(a->write_error)
    {
      complete_raw(strand, std::move(h), a->write_error, 0);
      return;
    }
    a->out_next.append(bytes);
    a->raw_next.push_back({std::move(h), bytes.size()});
    flush(a);
  }

  bool may_send(const attempt& a) const noexcept
  {
    return (state == phase::open || state == phase::closing) && !a.close_sent
           && !a.write_error && a.ws.is_open();
  }

  void flush(const attempt_ptr& a)
  {
    if(a->writing)
      return;

    auto& out = a->out;
    if(!a->out_next.empty())
      out.swap(a->out_next);
    a->raw.swap(a->raw_next);

    auto& frames = a->frames;
    if(is_current(a))
    {
      m_flush_scheduled.exchange(false, std::memory_order_seq_cst);
      if(may_send(*a))
      {
        while(frames.size() < max_frames_per_write)
        {
          auto* f = m_queue.pop();
          if(!f)
            break;
          if(f->tag != a->epoch)
          {
            m_queued.fetch_sub(f->cost, std::memory_order_relaxed);
            m_queue.recycle(f);
            continue;
          }
          a->frames_payload += f->cost;
          frames.push_back(f);
        }
      }
      else
      {
        m_queued.fetch_sub(m_queue.drop_all(), std::memory_order_relaxed);
      }
    }
    for(auto* f : frames)
      mask_frames(reinterpret_cast<unsigned char*>(f->data.data()), f->data.size());

    if(out.empty() && frames.empty())
    {
      for(auto& op : a->raw)
        complete_raw(strand, std::move(op.handler), {}, 0);
      a->raw.clear();
      if(is_current(a) && state == phase::closing && !a->close_sent)
        do_close(a);
      return;
    }

    a->writing = true;
    detail::ws_gather(a->iov, out, frames);
    boost::asio::async_write(
        beast::get_lowest_layer(a->ws), std::span<const boost::asio::const_buffer>{a->iov},
        write_completion{shared_from_this(), a});
  }

  //! Destroyed without being invoked, it destroys the parked raw writes
  struct write_completion
  {
    std::shared_ptr<session> self;
    attempt_ptr a;

    write_completion(std::shared_ptr<session> s, attempt_ptr at) noexcept
        : self{std::move(s)}
        , a{std::move(at)}
    {
    }
    write_completion(write_completion&&) noexcept = default;
    write_completion& operator=(write_completion&&) = delete;
    ~write_completion()
    {
      if(a)
      {
        auto raw = std::move(a->raw);
        auto next = std::move(a->raw_next);
        a->raw.clear();
        a->raw_next.clear();
      }
    }

    void operator()(beast::error_code ec, std::size_t)
    {
      const auto s = std::move(self);
      const auto at = std::move(a);
      s->on_write(at, ec);
    }
  };

  void on_write(const attempt_ptr& a, beast::error_code ec)
  {
    a->writing = false;
    a->out.clear();
    if(a->out.capacity() > max_kept_capacity)
      std::string{}.swap(a->out);
    for(auto* f : a->frames)
      m_queue.recycle(f);
    a->frames.clear();
    m_queued.fetch_sub(std::exchange(a->frames_payload, 0), std::memory_order_relaxed);

    for(auto& op : a->raw)
      complete_raw(strand, std::move(op.handler), ec, ec ? 0 : op.size);
    a->raw.clear();

    if(ec)
    {
      a->write_error = ec;
      for(auto& op : a->raw_next)
        complete_raw(strand, std::move(op.handler), ec, 0);
      a->raw_next.clear();
      a->out_next.clear();
      if(!is_current(a))
        return;
      drop_pending();
      if(state == phase::open || state == phase::closing)
      {
        if(!stopped)
          ossia::logger().error("WebSocket: send to {} failed: {}", target, ec.message());
        abort_attempt(*a);
      }
      return;
    }

    flush(a);
  }

  static void complete_raw(
      const strand_type& ex, raw_write_handler h, beast::error_code ec, std::size_t n)
  {
    boost::asio::post(ex, beast::bind_handler(std::move(h), ec, n));
  }

  void mask_frames(unsigned char* p, const std::size_t end)
  {
    std::size_t pos = 0;
    while(pos < end)
    {
      std::size_t header = 2;
      uint64_t len = p[pos + 1] & 0x7f;
      if(len == 126)
      {
        len = (uint64_t(p[pos + 2]) << 8) | p[pos + 3];
        header = 4;
      }
      else if(len == 127)
      {
        len = 0;
        for(int i = 2; i < 10; i++)
          len = (len << 8) | p[pos + i];
        header = 10;
      }
      unsigned char* key = p + pos + header;
      uint32_t k{};
      while(k == 0)
        k = m_mask_generator();
      std::memcpy(key, &k, 4);
      detail::mask_in_place(key + 4, std::size_t(len), key);
      pos += header + 4 + len;
    }
  }

  void drop_pending()
  {
    m_queued.fetch_sub(m_queue.drop_all(), std::memory_order_relaxed);
    m_flush_scheduled.store(false, std::memory_order_seq_cst);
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
        flush(current);
        break;
      case phase::closing:
        break;
    }
  }

  void do_close(const attempt_ptr& a)
  {
    a->close_sent = true;
    drop_pending();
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
    if(!m_owner || m_detached)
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

    if(m_callback_depth == 0 && (!m_owner || m_detached))
    {
      released = std::move(m_on_message);
      if(!m_owner)
        m_released = true;
    }
  }

  static constexpr std::size_t max_kept_capacity = 1024 * 1024;

  static constexpr std::size_t max_frames_per_write = 1024;
  static constexpr std::size_t write_queue_max = 64 * 1024 * 1024;

  detail::ws_send_queue m_queue{256, 1 << 20};
  std::atomic_size_t m_queued{};

  // Strand only
  std::uint64_t m_epochs{};
  websocket::detail::generator m_mask_generator{websocket::detail::make_prng(true)};

  std::recursive_mutex m_owner_mutex;
  std::atomic_bool m_detached{};
  std::atomic_bool m_released{};
  std::atomic_bool m_flush_scheduled{};
  std::atomic_bool m_overflowed{};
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

bool websocket_client_beast::stop_without_waiting()
{
  return m_session->request_stop_without_waiting();
}

bool websocket_client_beast::connected() const
{
  return m_session->open_epoch != 0;
}

void websocket_client_beast::send_message(const std::string& request)
{
  m_session->enqueue_write(true, request);
}

void websocket_client_beast::send_message(const rapidjson::StringBuffer& request)
{
  m_session->enqueue_write(true, std::string_view{request.GetString(), request.GetSize()});
}

void websocket_client_beast::send_binary_message(std::string_view request)
{
  m_session->enqueue_write(false, request);
}

void websocket_client_beast::set_connect_timeout(std::chrono::milliseconds t) noexcept
{
  m_session->connect_timeout_ms = t.count();
}

void websocket_client_beast::set_ping_interval(std::chrono::milliseconds t) noexcept
{
  m_session->ping_interval_ms = std::max(t.count(), std::chrono::milliseconds::rep{});
}

void websocket_client_beast::set_idle_timeout(std::chrono::milliseconds t) noexcept
{
  m_session->idle_timeout_ms = std::max(t.count(), std::chrono::milliseconds::rep{});
}

void websocket_client_beast::set_read_message_max(std::size_t bytes) noexcept
{
  m_session->read_message_max = bytes;
}

void websocket_client_beast::set_prefer_ipv4(bool b) noexcept
{
  m_session->prefer_ipv4 = b;
}

}
