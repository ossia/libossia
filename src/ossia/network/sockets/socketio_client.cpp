#include <ossia/network/sockets/socketio_client.hpp>

#include <ossia/detail/json.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/network/sockets/websocket_client_beast.hpp>

#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <vector>

namespace ossia::net
{
namespace
{
using clock_type = std::chrono::steady_clock;

constexpr std::string_view binary_message_header
    = R"(451-["message",{"_placeholder":true,"num":0}])";

// Removes "/nsp," in front of a packet; false for a namespace other than "/"
bool in_default_namespace(std::string_view& s)
{
  if(s.empty() || s.front() != '/')
    return true;
  const auto comma = s.find(',');
  if(s.substr(0, comma) != "/")
    return false;
  s = comma == std::string_view::npos ? std::string_view{} : s.substr(comma + 1);
  return true;
}

std::optional<uint64_t> leading_number(std::string_view& s)
{
  uint64_t v{};
  const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
  if(ec != std::errc{})
    return std::nullopt;
  s.remove_prefix(p - s.data());
  return v;
}

std::string to_json(const rapidjson::Value& v)
{
  rapidjson::StringBuffer buf;
  rapidjson::Writer<rapidjson::StringBuffer> w{buf};
  v.Accept(w);
  return {buf.GetString(), buf.GetSize()};
}

std::optional<uint64_t> placeholder(const rapidjson::Value& v)
{
  if(!v.IsObject())
    return std::nullopt;
  auto ph = v.FindMember("_placeholder");
  auto num = v.FindMember("num");
  if(ph == v.MemberEnd() || !ph->value.IsBool() || !ph->value.GetBool()
     || num == v.MemberEnd() || !num->value.IsUint64())
    return std::nullopt;
  return num->value.GetUint64();
}

std::optional<int64_t> int_member(const rapidjson::Value& v, const char* name)
{
  auto it = v.FindMember(name);
  if(it == v.MemberEnd() || !it->value.IsInt64())
    return std::nullopt;
  return it->value.GetInt64();
}

thread_local const void* tl_emitting{};
}

struct socketio_client::impl : std::enable_shared_from_this<impl>
{
  enum phase_t : int
  {
    idle,
    connecting,
    open,
    done
  };

  impl(boost::asio::io_context& ctx, socketio_client& owner, ws_client_message_handler h)
      : context{ctx}
      , strand{boost::asio::make_strand(ctx)}
      , watchdog{strand}
      , owner{owner}
      , on_message{std::move(h)}
      , ws{ctx, [this](const ws_connection_handle&, ws_opcode op, std::string& m) {
    on_frame(op, m);
  }}
  {
    ws.on_close.connect<&impl::on_ws_end>(*this);
    ws.on_fail.connect<&impl::on_ws_end>(*this);
  }

  void start(const std::string& uri)
  {
    int expected = idle;
    if(!phase.compare_exchange_strong(expected, connecting))
      return;
    last_seen = clock_type::now().time_since_epoch().count();
    arm_watchdog(std::chrono::milliseconds{limit_ms.load()});
    ws.connect(engineio_uri(uri));
  }

  void send_text(std::string_view packet)
  {
    std::lock_guard lock{send_mutex};
    ws.send_message(std::string{packet});
  }

  void send_event(std::string_view text)
  {
    if(phase != open)
      return;
    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w{buf};
    w.StartArray();
    w.String("message");
    w.String(text.data(), text.size());
    w.EndArray();
    std::string packet = "42";
    packet.append(buf.GetString(), buf.GetSize());
    send_text(packet);
  }

  void send_binary_event(std::string_view bytes)
  {
    if(phase != open)
      return;
    std::lock_guard lock{send_mutex};
    ws.send_message(std::string{binary_message_header});
    ws.send_binary_message(bytes);
  }

  bool send_named_event(
      std::string_view event, std::string_view arguments,
      std::function<void(std::string&)> on_reply)
  {
    if(phase != open)
      return false;
    rapidjson::Document args;
    args.Parse(arguments.data(), arguments.size());
    if(args.HasParseError() || !args.IsArray())
      return false;

    rapidjson::StringBuffer buf;
    rapidjson::Writer<rapidjson::StringBuffer> w{buf};
    w.StartArray();
    w.String(event.data(), event.size());
    for(const auto& v : args.GetArray())
      v.Accept(w);
    w.EndArray();

    std::string packet = "42";
    if(on_reply)
    {
      const auto id = next_request++;
      {
        std::lock_guard lock{requests_mutex};
        requests.emplace_back(id, std::move(on_reply));
      }
      packet += std::to_string(id);
    }
    packet.append(buf.GetString(), buf.GetSize());
    send_text(packet);
    return true;
  }

  void on_acknowledgement(std::string_view s)
  {
    const auto id = leading_number(s);
    if(!id)
      return;
    std::function<void(std::string&)> f;
    {
      std::lock_guard lock{requests_mutex};
      auto it = std::find_if(
          requests.begin(), requests.end(), [&](auto& r) { return r.first == *id; });
      if(it == requests.end())
        return;
      f = std::move(it->second);
      requests.erase(it);
    }
    std::string reply{s};
    emit([&] { f(reply); });
  }

  // Engine.IO
  void on_frame(ws_opcode op, std::string& msg)
  {
    const auto keep = shared_from_this();
    last_seen = clock_type::now().time_since_epoch().count();
    if(op == ws_opcode::binary)
    {
      on_attachment(msg);
      return;
    }
    if(msg.empty())
      return;
    std::string_view s{msg};
    const char type = s.front();
    s.remove_prefix(1);
    switch(type)
    {
      case '0':
        on_engineio_open(s);
        break;
      case '1':
        end_connection();
        break;
      case '2':
        send_text("3");
        break;
      case '4':
        on_socketio(s);
        break;
      default:
        break;
    }
  }

  void on_engineio_open(std::string_view s)
  {
    rapidjson::Document doc;
    doc.Parse(s.data(), s.size());
    if(doc.HasParseError() || !doc.IsObject())
    {
      ossia::logger().error("Socket.IO: invalid Engine.IO handshake");
      end_connection();
      return;
    }
    const auto interval = int_member(doc, "pingInterval");
    const auto timeout = int_member(doc, "pingTimeout");
    if(interval && timeout && *interval > 0 && *timeout > 0)
    {
      limit_ms = *interval + *timeout;
      arm_watchdog(std::chrono::milliseconds{limit_ms.load()});
    }
    send_text("40");
  }

  // Socket.IO
  void on_socketio(std::string_view s)
  {
    if(s.empty())
      return;
    const char type = s.front();
    s.remove_prefix(1);
    if(type == '5' || type == '6')
    {
      on_binary_packet(type, s);
      return;
    }
    if(!in_default_namespace(s))
      return;
    switch(type)
    {
      case '0': {
        int expected = connecting;
        if(phase.compare_exchange_strong(expected, open))
          emit([this] { owner.on_open(); });
        break;
      }
      case '1':
        end_connection();
        break;
      case '2': {
        const auto ack = leading_number(s);
        rapidjson::Document doc;
        doc.Parse(s.data(), s.size());
        std::vector<std::string> none;
        if(!doc.HasParseError())
          deliver_event(doc, none);
        if(ack)
          acknowledge(*ack);
        break;
      }
      case '3':
        on_acknowledgement(s);
        break;
      case '4':
        ossia::logger().error("Socket.IO: the server refused the connection: {}", s);
        end_connection();
        break;
      default:
        break;
    }
  }

  void on_binary_packet(char type, std::string_view s)
  {
    const auto count = leading_number(s);
    if(!count || s.empty() || s.front() != '-')
      return;
    if(*count > max_attachments)
    {
      ossia::logger().error("Socket.IO: a packet of {} attachments: disconnected", *count);
      end_connection();
      return;
    }
    s.remove_prefix(1);
    pending.reset();
    pending_attachments.clear();
    pending_bytes = 0;
    expected_attachments = *count;
    pending_ack.reset();
    // An acknowledgement, or a packet of another namespace: its attachments are
    // read and dropped
    pending_kept = type == '5' && in_default_namespace(s);
    if(pending_kept)
    {
      pending_ack = leading_number(s);
      pending.emplace();
      pending->Parse(s.data(), s.size());
      if(pending->HasParseError())
        pending.reset();
    }
    if(expected_attachments == 0)
      complete_binary_packet();
  }

  void on_attachment(std::string& bytes)
  {
    if(expected_attachments == 0)
      return;
    pending_bytes += bytes.size();
    if(pending_bytes > max_attachment_bytes)
    {
      ossia::logger().error("Socket.IO: attachments larger than {} bytes: disconnected",
                            max_attachment_bytes);
      expected_attachments = 0;
      pending.reset();
      pending_attachments.clear();
      end_connection();
      return;
    }
    if(pending_kept)
      pending_attachments.push_back(std::move(bytes));
    if(--expected_attachments == 0)
      complete_binary_packet();
  }

  void complete_binary_packet()
  {
    if(pending_kept)
    {
      if(pending)
        deliver_event(*pending, pending_attachments);
      if(pending_ack)
        acknowledge(*pending_ack);
    }
    pending.reset();
    pending_attachments.clear();
  }

  void deliver_event(const rapidjson::Value& event, std::vector<std::string>& attachments)
  {
    if(!event.IsArray() || event.Empty())
      return;
    const auto& name = event[0];
    if(name.IsString() && std::string_view{name.GetString()} == "message"
       && event.Size() >= 2)
    {
      const auto& arg = event[1];
      if(auto num = placeholder(arg); num && *num < attachments.size())
        deliver(ws_opcode::binary, attachments[*num]);
      else if(arg.IsString())
      {
        std::string text{arg.GetString(), arg.GetStringLength()};
        deliver(ws_opcode::text, text);
      }
      else
      {
        std::string text = to_json(arg);
        deliver(ws_opcode::text, text);
      }
      return;
    }
    std::string text = to_json(event);
    deliver(ws_opcode::text, text);
  }

  void deliver(ws_opcode op, std::string& data)
  {
    if(phase != open || !on_message)
      return;
    emit([&] {
      ws_connection_handle hdl;
      on_message(hdl, op, data);
    });
  }

  void acknowledge(uint64_t id)
  {
    send_text("43" + std::to_string(id) + "[]");
  }

  // The end of the connection, from the server, the watchdog or the transport
  void end_connection()
  {
    ws.stop_without_waiting();
    finish();
  }

  void on_ws_end()
  {
    const auto keep = shared_from_this();
    finish();
  }

  void finish()
  {
    const int previous = phase.exchange(done);
    if(previous == done || previous == idle)
      return;
    cancel_watchdog();
    {
      std::lock_guard lock{requests_mutex};
      requests.clear();
    }
    if(previous == open)
      emit([this] { owner.on_close(); });
    else
      emit([this] { owner.on_fail(); });
  }

  void arm_watchdog(std::chrono::milliseconds delay)
  {
    boost::asio::post(strand, [weak = weak_from_this(), delay] {
      auto self = weak.lock();
      if(!self || self->phase == done)
        return;
      self->watchdog.expires_after(delay);
      self->watchdog.async_wait([weak = std::weak_ptr<impl>(self)](
                                    boost::system::error_code ec) {
        if(ec)
          return;
        if(auto self = weak.lock())
          self->check_alive();
      });
    });
  }

  void check_alive()
  {
    if(phase == done)
      return;
    const auto limit = std::chrono::milliseconds{limit_ms.load()};
    const auto since = clock_type::now()
                       - clock_type::time_point{clock_type::duration{last_seen.load()}};
    if(since >= limit)
    {
      ossia::logger().warn("Socket.IO: no ping from the server: disconnected");
      end_connection();
      return;
    }
    arm_watchdog(std::chrono::duration_cast<std::chrono::milliseconds>(limit - since)
                 + std::chrono::milliseconds{1});
  }

  void cancel_watchdog()
  {
    boost::asio::post(strand, [weak = weak_from_this()] {
      if(auto self = weak.lock())
        self->watchdog.cancel();
    });
  }

  // A handler of the owner runs without a lock held; stop() waits for one
  // that runs on another thread
  template <typename F>
  void emit(F&& f)
  {
    {
      std::lock_guard lock{emit_mutex};
      if(stopped)
        return;
      running++;
    }
    const void* outer = tl_emitting;
    tl_emitting = this;
    f();
    tl_emitting = outer;
    {
      std::lock_guard lock{emit_mutex};
      running--;
    }
    emit_cv.notify_all();
  }

  int running_elsewhere() const noexcept
  {
    return running - (tl_emitting == this ? 1 : 0);
  }

  void stop()
  {
    {
      std::unique_lock lock{emit_mutex};
      stopped = true;
    }
    ws.stop();
    {
      std::unique_lock lock{emit_mutex};
      emit_cv.wait(lock, [this] { return running_elsewhere() <= 0; });
    }
    phase = done;
    cancel_watchdog();
  }

  bool stop_without_waiting()
  {
    bool idle_now{};
    {
      std::lock_guard lock{emit_mutex};
      stopped = true;
      idle_now = running_elsewhere() <= 0;
    }
    const bool ws_idle = ws.stop_without_waiting();
    phase = done;
    cancel_watchdog();
    return idle_now && ws_idle;
  }

  boost::asio::io_context& context;
  boost::asio::strand<boost::asio::io_context::executor_type> strand;
  boost::asio::steady_timer watchdog;
  socketio_client& owner;
  ws_client_message_handler on_message;

  std::atomic_int phase{idle};
  std::atomic<clock_type::rep> last_seen{};
  std::atomic<int64_t> limit_ms{45'000};

  std::mutex send_mutex;

  std::atomic<uint64_t> next_request{};
  std::mutex requests_mutex;
  std::vector<std::pair<uint64_t, std::function<void(std::string&)>>> requests;

  std::mutex emit_mutex;
  std::condition_variable emit_cv;
  int running{};
  bool stopped{};

  static constexpr uint64_t max_attachments = 256;
  static constexpr std::size_t max_attachment_bytes
      = websocket_client_beast::default_read_message_max;
  std::size_t pending_bytes{};
  std::optional<rapidjson::Document> pending;
  std::vector<std::string> pending_attachments;
  std::optional<uint64_t> pending_ack;
  uint64_t expected_attachments{};
  bool pending_kept{};

  websocket_client_beast ws;
};

socketio_client::socketio_client(boost::asio::io_context& ctx)
    : socketio_client{ctx, {}}
{
}

socketio_client::socketio_client(
    boost::asio::io_context& ctx, ws_client_message_handler handler)
    : m_impl{new impl(ctx, *this, std::move(handler))}
{
}

socketio_client::~socketio_client()
{
  m_impl->stop();
}

std::string socketio_client::engineio_uri(const std::string& uri)
{
  const auto scheme_end = uri.find("://");
  const auto authority_begin = scheme_end == std::string::npos ? 0 : scheme_end + 3;
  const auto authority_end = uri.find_first_of("/?#", authority_begin);
  std::string out = uri.substr(0, authority_end);
  if(authority_end == std::string::npos)
    return out + "/socket.io/?EIO=4&transport=websocket";

  std::string_view rest{uri};
  rest.remove_prefix(authority_end);
  if(auto frag = rest.find('#'); frag != std::string_view::npos)
    rest = rest.substr(0, frag);
  std::string_view path = rest, query;
  if(auto q = rest.find('?'); q != std::string_view::npos)
  {
    path = rest.substr(0, q);
    query = rest.substr(q + 1);
  }
  if(path.empty() || path == "/")
    out += "/socket.io/";
  else
  {
    out += path;
    if(path.back() != '/')
      out += '/';
  }
  out += '?';
  if(!query.empty())
  {
    out += query;
    out += '&';
  }
  out += "EIO=4&transport=websocket";
  return out;
}

void socketio_client::connect(const std::string& uri)
{
  m_impl->start(uri);
}

void socketio_client::connect_and_run(const std::string& uri)
{
  m_impl->start(uri);
  m_impl->context.run();
}

void socketio_client::stop()
{
  m_impl->stop();
}

bool socketio_client::stop_without_waiting()
{
  return m_impl->stop_without_waiting();
}

bool socketio_client::connected() const
{
  return m_impl->phase == impl::open;
}

void socketio_client::send_message(const std::string& request)
{
  m_impl->send_event(request);
}

void socketio_client::send_message(const rapidjson::StringBuffer& request)
{
  m_impl->send_event({request.GetString(), request.GetSize()});
}

void socketio_client::send_binary_message(std::string_view request)
{
  m_impl->send_binary_event(request);
}

bool socketio_client::emit(std::string_view event, std::string_view json_arguments)
{
  return m_impl->send_named_event(event, json_arguments, {});
}

bool socketio_client::request(
    std::string_view event, std::string_view json_arguments,
    std::function<void(std::string&)> on_reply)
{
  return m_impl->send_named_event(event, json_arguments, std::move(on_reply));
}

}
