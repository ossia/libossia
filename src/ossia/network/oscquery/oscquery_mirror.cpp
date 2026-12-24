// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include "oscquery_mirror.hpp"

#include <ossia/detail/thread.hpp>
#include <ossia/network/base/device.hpp>
#include <ossia/network/common/node_visitor.hpp>
#include <ossia/network/exceptions.hpp>
#include <ossia/network/http/http_client.hpp>
#include <ossia/network/osc/detail/osc.hpp>
#include <ossia/network/osc/detail/osc_receive.hpp>
#include <ossia/network/osc/detail/receiver.hpp>
#include <ossia/network/osc/detail/sender.hpp>
#include <ossia/network/oscquery/detail/json_parser.hpp>
#include <ossia/network/oscquery/detail/json_writer.hpp>
#include <ossia/network/oscquery/detail/osc_writer.hpp>
#include <ossia/network/oscquery/detail/outbound_visitor.hpp>
#include <ossia/network/oscquery/detail/value_to_json.hpp>
#include <ossia/network/sockets/websocket_client.hpp>

#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/erase.hpp>

#include <atomic>
#include <deque>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <vector>
namespace ossia::oscquery
{
struct http_answer
{
  static constexpr auto reserve_expect = 65536 * 8;
  oscquery_mirror_protocol& self;

  template <typename T, typename S>
  void operator()(T& req, const S& str)
  {
    self.on_WSMessage({}, str);
  }
};

struct http_error
{
  template <typename T>
  void operator()(T& req)
  {
    req.close();
  }
};

using http_request = ossia::net::http_get_request<http_answer, http_error>;

// A value read: its answer goes to the address it was asked for, whatever
// the order the answers come back in, and a failed read fails its future
struct value_read
{
  std::string address;
  std::promise<void> promise;
  std::atomic_flag done = ATOMIC_FLAG_INIT;
  //! The answer is applied only if it changes the value
  bool only_if_differs{};

  void succeed()
  {
    if(!done.test_and_set())
      promise.set_value();
  }
  void fail()
  {
    if(!done.test_and_set())
      promise.set_exception(
          std::make_exception_ptr(std::runtime_error("value read failed: " + address)));
  }
};

struct http_value_answer
{
  static constexpr auto reserve_expect = 65536 * 8;
  oscquery_mirror_protocol& self;
  std::shared_ptr<value_read> read;

  template <typename T, typename S>
  void operator()(T& req, int status, const S& body)
  {
    if(status >= 200 && status < 300)
    {
      self.on_value_read(read->address, body, read->only_if_differs);
      read->succeed();
    }
    else
    {
      // Through the queues, the mirror writes these errors itself, at most
      // one line a second
      if(self.m_requestQueues)
        self.on_value_read_failed(read->address, status);
      else
        ossia::logger().error("HTTP Error: {}: status code {}", read->address, status);
      read->fail();
    }
  }
};

struct http_value_error
{
  std::shared_ptr<value_read> read;
  // Through the queues: told of the failure, for get_value_read_stats
  oscquery_mirror_protocol* self{};

  template <typename T>
  void operator()(T& req, std::string_view)
  {
    if(self)
      self->on_value_read_failed(read->address, 0);
    read->fail();
    req.close();
  }
};

// The reading of an address that changed: its structure, or a 404 if it is
// gone
struct http_path_answer
{
  static constexpr auto reserve_expect = 65536 * 8;
  oscquery_mirror_protocol& self;
  std::string path;

  template <typename T, typename S>
  void operator()(T& req, int status, const S& body)
  {
    if(status >= 200 && status < 300)
      self.on_path_read(path, body);
    else if(status == 404)
      self.on_path_gone(path);
  }
};

struct http_path_error
{
  template <typename T>
  void operator()(T& req, std::string_view)
  {
    req.close();
  }
};

// Run when a request is over, whatever its outcome: when the last of its
// callbacks, which hold it, is destroyed with the request
struct request_done
{
  std::function<void()> f;
  ~request_done()
  {
    if(f)
      try
      {
        f();
      }
      catch(...)
      {
      }
  }
};

// A callback of a request in one of the queues of set_request_queues
template <typename F>
struct queued_callback : F
{
  std::shared_ptr<request_done> done;
};

struct http_client_context
{
  ossia::thread thread;
  boost::asio::io_context context;
  std::shared_ptr<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>> worker;
};
/*
auto wait_for(std::future<void>& fut, std::chrono::milliseconds dur)
{
  using clk = std::chrono::high_resolution_clock;
  std::future_status status = std::future_status::deferred;
  while(dur.count() > 0 || !(status == std::future_status::ready))
  {
    auto start = clk::now();
    auto next = start;
    for(int n = 0; n < 1000; n++)
    {
      next = std::chrono::system_clock::now();
    }
    dur -= std::chrono::duration_cast<std::chrono::milliseconds>(next - start);
    status = fut.wait_for(std::chrono::milliseconds(dur / 8));
    start = std::chrono::system_clock::now();
    dur -= std::chrono::duration_cast<std::chrono::milliseconds>(start - next);
  }
  return status;
}
*/

struct oscquery_mirror_protocol::http_queues
{
  std::mutex mutex;
  bool alive{true};

  // Values, HOST_INFO, commands: in order, one at a time. A value read has
  // its read; the others their target.
  bool value_busy{};
  struct queued
  {
    std::string target;
    std::shared_ptr<value_read> read;
  };
  std::deque<queued> values;
  std::size_t reads_sent{}, reads_failed{}, reads_cancelled{};

  // The errors of value reads not written yet, and when the last line was
  std::chrono::steady_clock::time_point last_error_line{};
  std::size_t errors_since{};
  std::string first_error;
  std::unique_ptr<boost::asio::steady_timer> error_timer;

  // Paths removed, and when: a value read sent before is not an error
  std::deque<std::pair<std::string, std::chrono::steady_clock::time_point>> removed;
  // Readings of the tree answered, by path, and when
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> tree_reads;

  // The tree: the reading under way, and those to come
  struct tree_reading
  {
    std::string path;
    bool name_space{};
  };
  std::optional<tree_reading> tree_current;
  std::deque<tree_reading> tree_pending;
};

namespace
{
// a is the path p or one of its ancestors
bool covers(std::string_view a, std::string_view p)
{
  if(a == "/" || a == p)
    return true;
  return p.size() > a.size() && p.substr(0, a.size()) == a && p[a.size()] == '/';
}
}

oscquery_mirror_protocol::oscquery_mirror_protocol(
    std::string host, uint16_t local_osc_port)
    : protocol_base{flags{SupportsMultiplex}}
    , m_queryHost{std::move(host)}
    , m_httpHost{m_queryHost}
    , m_osc_port{local_osc_port}
    , m_http{std::make_unique<http_client_context>()}
    , m_id{*this, {}}
{
  m_queues = std::make_shared<http_queues>();
  auto port_idx = m_queryHost.find_last_of(':');
  if(port_idx != std::string::npos)
    m_queryPort = m_queryHost.substr(port_idx + 1);
  else
    m_queryPort = "80";

  // for http, host should be only the name, e.g. example.com instead of
  // http://example.com:1234
  if(port_idx != std::string::npos)
    m_httpHost.erase(m_httpHost.begin() + port_idx, m_httpHost.end());
  if(boost::starts_with(m_httpHost, "http://"))
    m_httpHost.erase(m_httpHost.begin(), m_httpHost.begin() + 7);
  else if(boost::starts_with(m_httpHost, "ws://"))
    m_httpHost.erase(m_httpHost.begin(), m_httpHost.begin() + 5);
}

void oscquery_mirror_protocol::stop()
{
  cleanup_connections();
}

void oscquery_mirror_protocol::cleanup_connections()
{
  {
    // No request after the connections are gone
    std::lock_guard lock{m_queues->mutex};
    m_queues->alive = false;
    m_queues->values.clear();
    m_queues->tree_pending.clear();
  }
  try
  {
    m_oscServer->stop();
  }
  catch(...)
  {
    logger().error("Error when stopping osc server");
  }

  if(query_connected())
  {
    try
    {
      query_stop();
    }
    catch(...)
    {
      logger().error("Error when stopping WS server");
    }
  }

  if(m_wsThread.joinable())
  {
    try
    {
      query_stop();
      m_wsThread.join();
    }
    catch(std::exception& e)
    {
      logger().error("Error when stopping WS thread: {}", e.what());
    }
    catch(...)
    {
      logger().error("Error when stopping WS thread");
    }
  }

  try
  {
    m_http->context.stop();
    m_http->worker.reset();
    if(m_http->thread.joinable())
      m_http->thread.join();
  }
  catch(...)
  {
    logger().error("Error when stopping HTTP thread");
  }
  {
    std::lock_guard lock{m_queues->mutex};
    m_queues->error_timer.reset();
  }
}

void oscquery_mirror_protocol::http_send_message(const std::string& str)
{
  if(m_requestQueues)
    return queue_value_request(str, nullptr);
  auto hrq = std::make_shared<http_request>(
      http_answer{*this}, http_error{}, m_http->context, m_httpHost, str);
  hrq->resolve(m_httpHost, m_queryPort);
}

void oscquery_mirror_protocol::http_send_message(const rapidjson::StringBuffer& str)
{
  if(m_requestQueues)
    return queue_value_request(str.GetString(), nullptr);
  auto hrq = std::make_shared<http_request>(
      http_answer{*this}, http_error{}, m_http->context, m_httpHost, str.GetString());
  hrq->resolve(m_httpHost, m_queryPort);
}

void oscquery_mirror_protocol::queue_value_request(
    std::string target, std::shared_ptr<value_read> read)
{
  {
    std::lock_guard lock{m_queues->mutex};
    if(!m_queues->alive)
      return;
    m_queues->values.push_back({std::move(target), std::move(read)});
  }
  pump_value_queue();
}

void oscquery_mirror_protocol::pump_value_queue()
{
  auto queues = m_queues;
  http_queues::queued next;
  {
    std::lock_guard lock{queues->mutex};
    if(!queues->alive || queues->value_busy || queues->values.empty())
      return;
    queues->value_busy = true;
    next = std::move(queues->values.front());
    queues->values.pop_front();
    if(next.read)
      queues->reads_sent++;
  }
  // Once the connections are gone (alive false), this is not touched again
  auto done = std::make_shared<request_done>();
  done->f = [this, weak = std::weak_ptr<http_queues>{queues}] {
    auto q = weak.lock();
    if(!q)
      return;
    {
      std::lock_guard lock{q->mutex};
      if(!q->alive)
        return;
      q->value_busy = false;
    }
    pump_value_queue();
  };
  if(next.read)
  {
    using answer = queued_callback<http_value_answer>;
    using error = queued_callback<http_value_error>;
    using request = ossia::net::http_client_request<answer, error>;
    auto path = next.read->address;
    path += detail::query_value();
    auto hrq = std::make_shared<request>(
        answer{{*this, next.read}, done}, error{{next.read, this}, done},
        m_http->context, "GET", m_httpHost, path);
    hrq->resolve(m_httpHost, m_queryPort);
  }
  else
  {
    using answer = queued_callback<http_answer>;
    using error = queued_callback<http_error>;
    using request = ossia::net::http_get_request<answer, error>;
    auto hrq = std::make_shared<request>(
        answer{{*this}, done}, error{{}, done}, m_http->context, m_httpHost,
        next.target);
    hrq->resolve(m_httpHost, m_queryPort);
  }
}

void oscquery_mirror_protocol::on_value_read_failed(
    const std::string& address, int status)
{
  {
    std::lock_guard lock{m_queues->mutex};
    m_queues->reads_failed++;
  }
  // A network error: the HTTP client wrote it
  if(status == 0)
    return;
  if(status == 404 && removed_recently(address))
  {
    logger().debug("HTTP Error: {}: status code 404 (removed meanwhile)", address);
    return;
  }
  log_value_read_error(fmt::format("{}: status code {}", address, status));
}

void oscquery_mirror_protocol::log_value_read_error(const std::string& what)
{
  using namespace std::chrono;
  auto& q = *m_queues;
  {
    std::lock_guard lock{q.mutex};
    if(!q.alive)
      return;
    const auto now = steady_clock::now();
    if(q.errors_since == 0 && now - q.last_error_line >= seconds(1))
    {
      q.last_error_line = now;
    }
    else
    {
      if(q.errors_since++ == 0)
        q.first_error = what;
      if(!q.error_timer)
      {
        q.error_timer = std::make_unique<boost::asio::steady_timer>(m_http->context);
        q.error_timer->expires_at(q.last_error_line + seconds(1));
        q.error_timer->async_wait([this, weak = std::weak_ptr<http_queues>{m_queues}](
                                      const boost::system::error_code& ec) {
          if(ec)
            return;
          if(auto q = weak.lock())
            flush_value_read_errors();
        });
      }
      return;
    }
  }
  logger().error("HTTP Error: {}", what);
}

void oscquery_mirror_protocol::flush_value_read_errors()
{
  // On the HTTP thread, from the timer
  std::size_t n{};
  std::string first;
  {
    std::lock_guard lock{m_queues->mutex};
    auto& q = *m_queues;
    if(!q.alive)
      return;
    n = q.errors_since;
    first = std::move(q.first_error);
    q.errors_since = 0;
    q.first_error.clear();
    q.last_error_line = std::chrono::steady_clock::now();
    q.error_timer.reset();
  }
  if(n == 1)
    logger().error("HTTP Error: {}", first);
  else if(n > 1)
    logger().error(
        "HTTP Error: {} value reads failed in the last second; the first: {}", n, first);
}

void oscquery_mirror_protocol::cancel_value_reads(const std::string& path)
{
  if(!m_requestQueues)
    return;
  std::vector<std::shared_ptr<value_read>> dropped;
  {
    std::lock_guard lock{m_queues->mutex};
    auto& q = *m_queues;
    std::erase_if(q.values, [&](http_queues::queued& e) {
      if(e.read && covers(path, e.read->address))
      {
        dropped.push_back(std::move(e.read));
        return true;
      }
      return false;
    });
    q.reads_cancelled += dropped.size();
    const auto now = std::chrono::steady_clock::now();
    while(!q.removed.empty()
          && now - q.removed.front().second > std::chrono::seconds(10))
      q.removed.pop_front();
    q.removed.emplace_back(path, now);
  }
  for(auto& r : dropped)
    r->fail();
}

bool oscquery_mirror_protocol::removed_recently(const std::string& address)
{
  if(!m_requestQueues)
    return false;
  std::lock_guard lock{m_queues->mutex};
  const auto now = std::chrono::steady_clock::now();
  for(const auto& [path, when] : m_queues->removed)
    if(now - when <= std::chrono::seconds(10) && covers(path, address))
      return true;
  return false;
}

oscquery_mirror_protocol::value_read_stats
oscquery_mirror_protocol::get_value_read_stats() const
{
  std::lock_guard lock{m_queues->mutex};
  value_read_stats st;
  for(const auto& e : m_queues->values)
    if(e.read)
      st.queued++;
  st.sent = m_queues->reads_sent;
  st.failed = m_queues->reads_failed;
  st.cancelled = m_queues->reads_cancelled;
  return st;
}

void oscquery_mirror_protocol::read_path(const std::string& path)
{
  if(m_requestQueues)
    return queue_tree_reading(path, false);
  using request = ossia::net::http_client_request<http_path_answer, http_path_error>;
  auto hrq = std::make_shared<request>(
      http_path_answer{*this, path}, http_path_error{}, m_http->context, "GET",
      m_httpHost, path);
  hrq->resolve(m_httpHost, m_queryPort);
}

void oscquery_mirror_protocol::queue_tree_reading(std::string path, bool name_space)
{
  {
    std::lock_guard lock{m_queues->mutex};
    auto& q = *m_queues;
    if(!q.alive)
      return;
    if(name_space)
    {
      q.tree_pending.push_back({std::move(path), true});
    }
    else
    {
      // A reading of it or of an ancestor still to be asked is asked after
      // this change: it covers it
      for(const auto& r : q.tree_pending)
        if(covers(r.path, path))
          return;
      // The reading under way of it or of an ancestor was asked before this
      // change: that reading once more, after it
      if(q.tree_current && covers(q.tree_current->path, path))
      {
        q.tree_pending.push_back({q.tree_current->path, false});
        return;
      }
      // Its descendants still to be asked are covered by it
      std::erase_if(q.tree_pending, [&](const http_queues::tree_reading& r) {
        return !r.name_space && covers(path, r.path);
      });
      q.tree_pending.push_back({std::move(path), false});
    }
  }
  pump_tree_queue();
}

void oscquery_mirror_protocol::pump_tree_queue()
{
  auto queues = m_queues;
  http_queues::tree_reading next;
  {
    std::lock_guard lock{queues->mutex};
    if(!queues->alive || queues->tree_current || queues->tree_pending.empty())
      return;
    queues->tree_current = std::move(queues->tree_pending.front());
    queues->tree_pending.pop_front();
    next = *queues->tree_current;
  }
  auto done = std::make_shared<request_done>();
  done->f = [this, weak = std::weak_ptr<http_queues>{queues}] {
    auto q = weak.lock();
    if(!q)
      return;
    {
      std::lock_guard lock{q->mutex};
      if(!q->alive)
        return;
      q->tree_current.reset();
    }
    pump_tree_queue();
  };
  if(next.name_space)
  {
    using answer = queued_callback<http_answer>;
    using error = queued_callback<http_error>;
    using request = ossia::net::http_get_request<answer, error>;
    auto hrq = std::make_shared<request>(
        answer{{*this}, done}, error{{}, done}, m_http->context, m_httpHost, next.path);
    hrq->resolve(m_httpHost, m_queryPort);
  }
  else
  {
    using answer = queued_callback<http_path_answer>;
    using error = queued_callback<http_path_error>;
    using request = ossia::net::http_client_request<answer, error>;
    auto hrq = std::make_shared<request>(
        answer{{*this, next.path}, done}, error{{}, done}, m_http->context, "GET",
        m_httpHost, next.path);
    hrq->resolve(m_httpHost, m_queryPort);
  }
}

void oscquery_mirror_protocol::on_path_read(
    const std::string& path, const std::string& message)
{
  std::shared_ptr<rapidjson::Document> doc = json_parser::parse(message);
  if(doc->IsNull() || !doc->IsObject())
    return;
  note_tree_read(path);
  m_functionQueue.enqueue([this, path, doc = std::move(doc)] {
    auto& root = m_device->get_root_node();
    if(path == "/")
      json_parser::parse_namespace(root, *doc);
    else
      json_parser::parse_path_added(root, path, *doc);
  });
  if(m_commandCallback)
    m_commandCallback();
}

void oscquery_mirror_protocol::on_path_gone(const std::string& path)
{
  m_functionQueue.enqueue([this, path] {
    if(auto node = ossia::net::find_node(m_device->get_root_node(), path))
    {
      cancel_value_reads(path);
      if(m_zombie_on_remove)
        ossia::net::set_zombie(*node, true);
      else if(auto parent = node->get_parent())
        parent->remove_child(*node);
    }
  });
  if(m_commandCallback)
    m_commandCallback();
}

void oscquery_mirror_protocol::ws_send_message(const std::string& str)
{
  if(m_hasWS)
    m_websocketClient->send_message(str);
}

void oscquery_mirror_protocol::ws_send_message(const rapidjson::StringBuffer& str)
{
  if(m_hasWS)
    m_websocketClient->send_message(str);
}

void oscquery_mirror_protocol::ws_send_binary_message(const std::string& str)
{
  if(m_hasWS)
    m_websocketClient->send_binary_message(str);
}

bool oscquery_mirror_protocol::query_connected()
{
  if(m_hasWS)
    return m_websocketClient->connected();
  return true;
}

void oscquery_mirror_protocol::query_stop()
{
  if(m_hasWS)
  {
    m_hasWS = false;
    m_websocketClient->stop();
  }
}

oscquery_mirror_protocol::~oscquery_mirror_protocol()
{
  stop();
}

bool oscquery_mirror_protocol::pull(net::parameter_base& address)
{
#if defined(OSSIA_BENCHMARK)
  auto t1 = std::chrono::high_resolution_clock::now();
#endif
  auto fut = pull_async(address);
  auto status = fut.wait_for(std::chrono::milliseconds(3000));
  bool ok = false;
  if(status == std::future_status::ready)
  {
    try
    {
      fut.get();
      ok = true;
    }
    catch(...)
    {
    }
  }

#if defined(OSSIA_BENCHMARK)
  auto t2 = std::chrono::high_resolution_clock::now();
  ossia::logger().info(
      "Time taken: {}",
      std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count());
#endif
  return ok;
}

std::future<void> oscquery_mirror_protocol::pull_async(net::parameter_base& address)
{
  auto read = std::make_shared<value_read>();
  read->address = address.get_node().osc_address();
  auto fut = read->promise.get_future();
  read_value(std::move(read));
  return fut;
}

void oscquery_mirror_protocol::request(net::parameter_base& address)
{
  auto read = std::make_shared<value_read>();
  read->address = address.get_node().osc_address();
  read_value(std::move(read));
}

void oscquery_mirror_protocol::read_value(std::shared_ptr<value_read> read)
{
  if(m_requestQueues)
    return queue_value_request({}, std::move(read));
  using request = ossia::net::http_client_request<http_value_answer, http_value_error>;
  auto path = read->address;
  path += detail::query_value();
  auto hrq = std::make_shared<request>(
      http_value_answer{*this, read}, http_value_error{read}, m_http->context, "GET",
      m_httpHost, path);
  hrq->resolve(m_httpHost, m_queryPort);
}

void oscquery_mirror_protocol::on_value_read(
    const std::string& address, const std::string& message, bool only_if_differs)
{
  std::shared_ptr<rapidjson::Document> data = json_parser::parse(message);
  if(data->IsNull())
  {
    if(m_logger.inbound_logger)
      m_logger.inbound_logger->warn("Invalid value received: {}", message);
    return;
  }

  const rapidjson::Value* obj_value = data.get();
  if(obj_value->IsObject())
  {
    if(auto it = obj_value->FindMember("VALUE"); it != obj_value->MemberEnd())
    {
      obj_value = &it->value;
    }
  }

  auto node = ossia::net::find_node(m_device->get_root_node(), address);
  if(node)
  {
    if(auto addr = node->get_parameter())
    {
      if(only_if_differs)
      {
        // A read of a parameter nothing followed: a callback added since
        // gets the answer only if it is news
        auto val = addr->value();
        val.apply(detail::json_to_value_unchecked{*obj_value});
        if(val != addr->value())
        {
          addr->set_value(std::move(val));
          m_device->on_message(*addr);
        }
      }
      else
      {
        json_parser::parse_value(*addr, *obj_value);
        m_device->on_message(*addr);
      }
      return;
    }
  }
  // Removed while the read was on its way
  else if(removed_recently(address))
    return;
  m_device->on_unhandled_message(address, detail::ReadValue(*obj_value));
}

void oscquery_mirror_protocol::set_feedback(bool b)
{
  m_feedback = b;
}

bool oscquery_mirror_protocol::push(
    const net::parameter_base& addr, const ossia::value& v)
{
  if(!m_feedback)
    return false;

  if(addr.get_access() == ossia::access_mode::GET)
    return false;

  auto val = bound_value(addr, v);
  if(val.valid())
  {
    // Push to server
    auto critical = addr.get_critical();
    const auto& osc_addr = addr.get_node().osc_address();
    if(m_readUnfollowed)
    {
      std::lock_guard lock{m_unfollowedMutex};
      m_written[osc_addr] = std::chrono::steady_clock::now();
    }
    if((!critical || !m_hasWS) && m_oscSender)
    {
      if(m_logger.outbound_logger)
      {
        m_logger.outbound_logger->info("Out: {} {}", osc_addr, val);
      }
      ossia::oscquery::osc_writer::send_message(addr, val, m_oscSender->socket());
    }
    else if(m_hasWS)
    {
      if(m_logger.outbound_logger)
      {
        m_logger.outbound_logger->info("Out: {} {}", osc_addr, val);
      }
      ws_send_binary_message(osc_writer::to_message(addr, val));
    }

    if(m_logger.outbound_listened_logger)
      m_logger.outbound_listened_logger->info("Out: {0}", osc_addr, val);
    return true;
  }
  return false;
}

bool oscquery_mirror_protocol::echo_incoming_message(
    const ossia::net::message_origin_identifier& id,
    const ossia::net::parameter_base& addr, const value& val)
{
  if(!m_feedback)
    return false;

  if(&id.protocol == this && id.identifier == (uintptr_t)this->m_websocketClient.get())
    return true;

  auto critical = addr.get_critical();
  if((!critical || !m_hasWS) && m_oscSender)
  {
    if(m_logger.outbound_logger)
    {
      m_logger.outbound_logger->info("Out: {} {}", addr.get_node().osc_address(), val);
    }
    ossia::oscquery::osc_writer::send_message(addr, val, m_oscSender->socket());
    return true;
  }
  else if(m_hasWS)
  {
    if(m_logger.outbound_logger)
    {
      m_logger.outbound_logger->info("Out: {} {}", addr.get_node().osc_address(), val);
    }
    ws_send_binary_message(osc_writer::to_message(addr, val));
    return true;
  }
  return false;
}

bool oscquery_mirror_protocol::push_raw(const net::full_parameter_data& addr)
{
  if(!m_feedback)
    return false;

  if(addr.get_access() == ossia::access_mode::GET)
    return false;

  auto val = bound_value(addr, addr.value());
  if(val.valid())
  {
    // Push to server
    auto critical = addr.get_critical();
    if((!critical || !m_hasWS) && m_oscSender)
    {
      if(m_logger.outbound_logger)
      {
        m_logger.outbound_logger->info("Out: {} {}", addr.address, val);
      }
      ossia::oscquery::osc_writer::send_message(addr, val, m_oscSender->socket());
    }
    else if(m_hasWS)
    {
      if(m_logger.outbound_logger)
      {
        m_logger.outbound_logger->info("Out: {} {}", addr.address, val);
      }
      ws_send_binary_message(osc_writer::to_message(addr, val));
    }
    return true;
  }
  return false;
}

bool oscquery_mirror_protocol::push_bundle(
    const std::vector<const ossia::net::parameter_base*>& addresses)
{
  /* TODO
  json_bundle_builder b;
  for(auto a : addresses)
  {
    const ossia::net::parameter_base& addr = *a;
    ossia::value val = net::filter_value(addr);
    if (val.valid())
    {
      b.add_message(addr, val);
    }
  }

  m_websocketClient->send_binary_message(b.finish());
  */
  return false;
}

bool oscquery_mirror_protocol::push_raw_bundle(
    const std::vector<ossia::net::full_parameter_data>& addresses)
{
  /* TODO
  json_bundle_builder b;
  for(const auto& addr : addresses)
  {
    ossia::value val = net::filter_value(addr);
    if (val.valid())
    {
      b.add_message(addr, val);
    }
  }

  m_websocketClient->send_message(b.finish());
  */
  return false;
}

bool oscquery_mirror_protocol::observe(net::parameter_base& address, bool enable)
{
  if(enable)
  {
    auto str = address.get_node().osc_address();

    if(m_hasWS)
      ws_send_message(json_writer::listen(str));

    m_listening.insert(std::make_pair(std::move(str), &address));
  }
  else
  {
    const auto& str = address.get_node().osc_address();

    if(m_hasWS)
      ws_send_message(json_writer::ignore(str));

    m_listening.erase(str);
  }
  return true;
}

bool oscquery_mirror_protocol::observe_quietly(net::parameter_base& address, bool enable)
{
  if(enable)
    m_listening.insert(std::make_pair(address.get_node().osc_address(), &address));
  else
    m_listening.erase(address.get_node().osc_address());

  return true;
}

bool oscquery_mirror_protocol::update(net::node_base& b)
{
  auto fut = update_async(b);
  auto status = fut.wait_for(std::chrono::seconds(3));
  return status == std::future_status::ready;
}

std::future<void> oscquery_mirror_protocol::update_async(net::node_base& b)
{
  std::future<void> fut;
  {
    std::lock_guard lock{m_namespaceMutex};
    m_namespacePromise = std::promise<void>{};
    fut = m_namespacePromise.get_future();
  }
  if(m_requestQueues)
    queue_tree_reading(b.osc_address(), true);
  else
    http_send_message(b.osc_address());
  return fut;
}

void oscquery_mirror_protocol::on_nodeRenamed(
    const net::node_base& n, std::string oldname)
try
{
  // Normally, the only reason this function could be called
  // is because of a path_renamed oscquery message
  {
    // Local listening
    auto old_addr = n.osc_address();
    auto it = old_addr.find_last_of('/');
    old_addr.resize(it + 1);
    old_addr += oldname;
    m_listening.rename(old_addr, n.osc_address());
  }
}
catch(const std::exception& e)
{
  logger().error("oscquery_mirror_protocol::on_nodeRenamed: {}", e.what());
}
catch(...)
{
  logger().error("oscquery_mirror_protocol::on_nodeRenamed: error.");
}

void oscquery_mirror_protocol::set_device(net::device_base& dev)
{
  if(m_device)
  {
    auto& old = *m_device;
    old.on_node_renamed.disconnect<&oscquery_mirror_protocol::on_nodeRenamed>(this);

    ossia::net::visit_parameters(
        old.get_root_node(),
        [&](ossia::net::node_base& n, ossia::net::parameter_base& p) {
      if(p.callback_count() > 0)
        observe(p, false);
        });
  }

  m_device = &dev;

  init();

  m_device->on_node_renamed.connect<&oscquery_mirror_protocol::on_nodeRenamed>(this);
  ossia::net::visit_parameters(
      dev.get_root_node(), [&](ossia::net::node_base& n, ossia::net::parameter_base& p) {
        if(p.callback_count() > 0)
          observe(p, true);
      });
}

void oscquery_mirror_protocol::run_commands()
{
  bool ok = false;
  std::function<void()> cmd;
  do
  {
    ok = m_functionQueue.try_dequeue(cmd);
    if(ok && cmd)
      cmd();
  } while(ok);
}

void oscquery_mirror_protocol::set_command_callback(std::function<void()> cb)
{
  m_commandCallback = std::move(cb);
}

void oscquery_mirror_protocol::request_remove_node(net::node_base& self)
{
  if(auto parent = self.get_parent())
  {
    std::string req;
    req.reserve(64);
    req = parent->osc_address();
    req += '?';
    req += detail::remove_node();
    req += '=';
    req += self.get_name();

    http_send_message(std::move(req));
  }
}

void oscquery_mirror_protocol::request_rename_node(
    net::node_base& node, const std::string& new_name)
{
  std::string req;
  req.reserve(64);
  req = node.osc_address();
  req += '?';
  req += detail::rename_node();
  req += '=';
  req += new_name;

  http_send_message(std::move(req));
}

host_info oscquery_mirror_protocol::get_host_info() const noexcept
{
  std::lock_guard lock{m_host_info_mutex};
  return m_host_info;
}

void oscquery_mirror_protocol::connect()
{
  init();
}

void oscquery_mirror_protocol::init()
{
  // After stop(): new queues for the new connections. The HTTP thread is
  // joined, nothing else touches them.
  if(!m_queues->alive)
    m_queues = std::make_shared<http_queues>();
  m_oscServer = std::make_unique<osc::receiver>(
      m_osc_port,
      [this](const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName& ip) {
    this->on_OSCMessage(m, ip);
      });

  m_websocketClient = std::make_unique<ossia::net::websocket_client>(
      [this](
          connection_handler hdl, websocketpp::frame::opcode::value op,
          std::string& msg) {
    switch(op)
    {
      case websocketpp::frame::opcode::value::TEXT:
        this->on_WSMessage(hdl, msg);
        break;
      case websocketpp::frame::opcode::value::BINARY:
        this->on_BinaryWSMessage(hdl, msg);
        break;
      default:
        break;
    }
  });
  m_id.identifier = (uintptr_t)m_websocketClient.get();

  m_websocketClient->on_close.connect<&oscquery_mirror_protocol::on_ws_disconnected>(
      *this);
  m_websocketClient->on_fail.connect<&oscquery_mirror_protocol::on_ws_disconnected>(
      *this);

  m_websocketClient->on_open.connect(this->on_connection_open);
  m_websocketClient->on_close.connect(this->on_connection_closed);
  m_websocketClient->on_fail.connect(this->on_connection_failure);

  start_http();

  m_hasWS = true;
  std::atomic_bool started{false};
  m_wsThread = ossia::thread([this, &started] {
    ossia::set_thread_name("ossia oscq ws");
    try
    {
      started = true;
      m_websocketClient->connect_and_run(m_queryHost);
    }
    catch(...)
    {
      // Websocket does not connect, so let's try http requests
      // m_websocketClient.reset(); // TODO unsafe non-atomic access
    }
    m_hasWS = false;

    // m_websocketClient.reset(); TODO
  });

  while(!started)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  int n = 0;
  while(!query_connected())
  {
    n++;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if(n > 1500)
    {
      cleanup_connections();
      throw ossia::connection_error{
          "oscquery_mirror_protocol::oscquery_mirror_protocol: "
          "Could not connect to "
          + m_queryHost};
    }
  }

  http_send_message("/?HOST_INFO=1");
  m_oscServer->run();
}

void oscquery_mirror_protocol::start_http()
{
  m_http->worker = std::make_shared<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>>(m_http->context.get_executor());
  m_http->thread = ossia::thread([this] {
    ossia::set_thread_name("ossia oscq http");
    m_http->context.run();
  });
}

void oscquery_mirror_protocol::request_add_node(
    net::node_base& parent, const net::parameter_data& dat)
{
  std::string req;
  req.reserve(64);
  req += parent.osc_address();
  req += '?';
  req += detail::add_node();
  req += '=';
  req += dat.name;

  // TODO the other attributes
  http_send_message(std::move(req));
}

void oscquery_mirror_protocol::on_OSCMessage(
    const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName& ip)
{
#if defined(OSSIA_BENCHMARK)
  auto t1 = std::chrono::high_resolution_clock::now();
#endif

  ossia::net::on_input_message<true>(
      m.AddressPattern(), ossia::net::osc_message_applier{m_id, m}, m_listening,
      *m_device, m_logger);

#if defined(OSSIA_BENCHMARK)
  auto t2 = std::chrono::high_resolution_clock::now();
  ossia::logger().info(
      "on_OSCMessage : Time taken: {}",
      std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count());
#endif
}

std::string to_ip(std::string uri)
{
  uri = boost::algorithm::ierase_first_copy(uri, "http://");
  uri = boost::algorithm::ierase_first_copy(uri, "https://");
  uri = boost::algorithm::ierase_first_copy(uri, "ws://");
  uri = boost::algorithm::ierase_first_copy(uri, "wss://");

  auto pos = uri.find_last_of(':');
  if(pos != std::string::npos)
    uri.erase(pos, uri.size());

  return uri;
}

bool oscquery_mirror_protocol::on_WSMessage(
    oscquery_mirror_protocol::connection_handler, const std::string& message)
{
#if defined(OSSIA_BENCHMARK)
  auto t1 = std::chrono::high_resolution_clock::now();
#endif
  try
  {
    std::shared_ptr<rapidjson::Document> data = json_parser::parse(message);
    if(data->IsNull())
    {
      if(m_logger.inbound_logger)
        m_logger.inbound_logger->warn("Invalid WS message received: {}", message);
      return false;
    }
    if(data->IsArray())
    {
      // TODO
    }
    else
    {

      switch(json_parser::message_type(*data))
      {
        case message_type::HostInfo: {
          // TODO oscquery_mirror should actually take a host_info
          // as argument - or we should provide a factory function.
          // The ip of the OSC server on the server
          auto info = json_parser::parse_host_info(*data);
          if(!info.osc_ip)
            info.osc_ip = m_queryHost;
          if(!info.osc_port)
            info.osc_port = std::stoi(m_queryPort);
          {
            std::lock_guard lock{m_host_info_mutex};
            m_host_info = info;
          }
          // From here on, the local copy: get_host_info() reads m_host_info
          // on other threads
          if(info.osc_transport == host_info::UDP)
          {
            m_oscSender = std::make_unique<osc::sender<oscquery::osc_outbound_visitor>>(
                m_logger, to_ip(*info.osc_ip), *info.osc_port);

            // Send to the server the local receiver port
            if(auto it = info.extensions.find("OSC_STREAMING");
               it != info.extensions.end() && it->second)
            {
              ws_send_message(json_writer::start_osc_streaming(
                  m_oscServer->port(), m_oscSender->localPort()));
            }
          }
          else
          {
            // TODO
          }

          break;
        }
        case message_type::Namespace: {
          // Its values are fresh for a bulk refresh
          note_tree_read("/");
          json_parser::parse_namespace(m_device->get_root_node(), *data);
          std::lock_guard lock{m_namespaceMutex};
          try
          {
            m_namespacePromise.set_value();
          }
          catch(const std::future_error&)
          {
            // A namespace nobody waits for any more
          }
          break;
        }
        case message_type::Value: {
          // Values pushed by the server (critical parameters): the answers
          // to value reads go to on_value_read
          {
            for(auto it = data->MemberBegin(), end = data->MemberEnd(); it != end; ++it)
            {
              auto path = get_string_view(it->name);
              if(!path.empty() && path[0] == '/')
              {
                auto node = ossia::net::find_node(m_device->get_root_node(), path);
                if(node)
                {
                  auto addr = node->get_parameter();
                  if(addr)
                  {
                    auto val = addr->value();
                    json_parser::parse_value(*addr, it->value);
                    // val.apply(detail::json_to_value_unchecked{it->value});
                    m_device->on_message(*addr);
                    continue;
                  }
                }
              }

              m_device->on_unhandled_message(
                  std::string(path), detail::ReadValue(it->value));
            }
          }

          break;
        }

        case message_type::PathAdded: {
          auto dat_it = data->FindMember(detail::data());
          if(dat_it != data->MemberEnd())
          {
            auto& dat = dat_it->value;
            if(dat.IsString())
            {
              std::string full_path{dat.GetString(), dat.GetStringLength()};

              m_functionQueue.enqueue(
                  [this, f = std::move(full_path), doc = std::move(data)] {
                json_parser::parse_path_added(m_device->get_root_node(), f, *doc);
              });
            }
          }
          if(m_commandCallback)
            m_commandCallback();
          break;
        }

        case message_type::PathRenamed: {
          m_functionQueue.enqueue([this, doc = std::move(data)] {
            json_parser::parse_path_renamed(m_device->get_root_node(), *doc);
          });
          if(m_commandCallback)
            m_commandCallback();
          break;
        }

        case message_type::PathChanged: {
          // The proposal: the client asks for the structure of that address
          auto dat_it = data->FindMember(detail::data());
          if(dat_it != data->MemberEnd() && dat_it->value.IsString())
            read_path(
                std::string(dat_it->value.GetString(), dat_it->value.GetStringLength()));
          break;
        }

        case message_type::PathRemoved: {
          m_functionQueue.enqueue([this, doc = std::move(data)] {
            // The value reads still to send under it are dropped
            if(auto dat_it = doc->FindMember(detail::data());
               dat_it != doc->MemberEnd() && dat_it->value.IsString())
              cancel_value_reads(std::string(
                  dat_it->value.GetString(), dat_it->value.GetStringLength()));
            json_parser::parse_path_removed(
                m_device->get_root_node(), *doc, m_zombie_on_remove);
          });
          if(m_commandCallback)
            m_commandCallback();
          break;
        }

        case message_type::AttributesChanged: {
          m_functionQueue.enqueue([this, doc = std::move(data), message] {
            ossia::net::parameter_base* request_value = nullptr;
            json_parser::parse_attributes_changed(
                m_device->get_root_node(), *doc, request_value);
            // TODO investigate why those are called twice in
            // OSCQueryValueCallbackTest
            if(request_value)
            {
              pull_async(*request_value);
            }
          });
          if(m_commandCallback)
            m_commandCallback();
          break;
        }
        default:
          break;
      }
    }
  }
  catch(std::exception& e)
  {
    if(m_logger.inbound_logger)
      m_logger.inbound_logger->warn("Error while parsing: {} ==> {}", e.what(), message);
    return false;
  }

  if(m_logger.inbound_logger)
    m_logger.inbound_logger->info("WS In: {}", message);
#if defined(OSSIA_BENCHMARK)
  auto t2 = std::chrono::high_resolution_clock::now();
  ossia::logger().info(
      "on_WSMessage : Time taken: {}",
      std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count());
#endif
  return true;
}

bool oscquery_mirror_protocol::on_BinaryWSMessage(
    oscquery_mirror_protocol::connection_handler hdl, const std::string& message)
{
  auto handler
      = [this](const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName& ip) {
    this->on_OSCMessage(m, ip);
  };
  osc::listener<decltype(handler)> h{handler};
  // TODO use proper ip / port
  h.ProcessPacket(message.data(), message.size(), {});

  return {};
}

bool oscquery_mirror_protocol::written_recently(const std::string& address)
{
  std::lock_guard lock{m_unfollowedMutex};
  auto it = m_written.find(address);
  return it != m_written.end()
         && std::chrono::steady_clock::now() - it->second
                <= std::chrono::milliseconds{500};
}

void oscquery_mirror_protocol::refresh_unfollowed(
    const std::string& address, bool unless_fresh_tree)
{
  using namespace std::chrono;
  // A bulk refresh: its value came with a reading of the tree a moment ago
  if(unless_fresh_tree && fresh_from_tree(address))
    return;
  const auto now = steady_clock::now();
  auto read = std::make_shared<value_read>();
  read->address = address;
  // A callback added while the request is in flight (a binding that reads
  // the value, then follows it) gets the answer only if it differs
  read->only_if_differs = true;
  {
    std::lock_guard lock{m_unfollowedMutex};
    auto& r = m_unfollowed[address];
    // An answer that never comes does not hold the address for good
    const bool in_flight = r.answer.valid()
                           && r.answer.wait_for(seconds(0)) != std::future_status::ready
                           && now - r.asked < seconds(1);
    if(in_flight || now - r.asked < refresh_interval)
      return;
    r.answer = read->promise.get_future();
    r.asked = now;
  }
  read_value(std::move(read));
}

ossia::value read_followed_value(ossia::net::parameter_base& param)
{
  auto* mirror = dynamic_cast<oscquery_mirror_protocol*>(
      &param.get_node().get_device().get_protocol());
  // What this client has just written may not have reached the server yet
  if(mirror && mirror->get_read_unfollowed() && param.callback_count() == 0
     && param.get_access() != ossia::access_mode::SET
     && !mirror->written_recently(param.get_node().osc_address()))
    mirror->refresh_unfollowed(param.get_node().osc_address());
  return param.value();
}

void oscquery_mirror_protocol::note_tree_read(const std::string& path)
{
  std::lock_guard lock{m_queues->mutex};
  const auto now = std::chrono::steady_clock::now();
  std::erase_if(m_queues->tree_reads, [&](const auto& e) {
    return now - e.second > tree_fresh_window;
  });
  m_queues->tree_reads[path] = now;
}

bool oscquery_mirror_protocol::fresh_from_tree(const std::string& address)
{
  std::lock_guard lock{m_queues->mutex};
  const auto now = std::chrono::steady_clock::now();
  for(const auto& [path, when] : m_queues->tree_reads)
    if(now - when < tree_fresh_window && covers(path, address))
      return true;
  return false;
}

void oscquery_mirror_protocol::refresh_tree(const std::string& path)
{
  // The root is read only by update(), which rebuilds the tree
  if(path.empty() || path == "/" || fresh_from_tree(path))
    return;
  if(m_requestQueues)
  {
    // A reading of it or of an ancestor under way or to come brings it
    std::lock_guard lock{m_queues->mutex};
    auto& q = *m_queues;
    if(!q.alive)
      return;
    if(q.tree_current && covers(q.tree_current->path, path))
      return;
    for(const auto& r : q.tree_pending)
      if(covers(r.path, path))
        return;
  }
  read_path(path);
}

namespace
{
// The deepest path that holds a and b: "/" at least
std::string common_parent(std::string_view a, std::string_view b)
{
  std::size_t end = 0;
  for(std::size_t i = 1;; i++)
  {
    const bool a_end = i >= a.size() || a[i] == '/';
    const bool b_end = i >= b.size() || b[i] == '/';
    if(a_end && b_end)
    {
      end = i;
      if(i >= a.size() || i >= b.size())
        break;
      continue;
    }
    if(a_end != b_end || a[i] != b[i])
      break;
  }
  return end == 0 ? std::string{"/"} : std::string{a.substr(0, end)};
}
}

void refresh_followed_values(const std::vector<ossia::net::parameter_base*>& params)
{
  struct group
  {
    std::vector<std::string> addresses;
    std::string parent;
  };
  std::unordered_map<oscquery_mirror_protocol*, group> groups;
  for(auto* p : params)
  {
    if(!p || p->callback_count() != 0 || p->get_access() == ossia::access_mode::SET)
      continue;
    auto* mirror = dynamic_cast<oscquery_mirror_protocol*>(
        &p->get_node().get_device().get_protocol());
    if(!mirror)
      continue;
    const auto& address = p->get_node().osc_address();
    // What this client has just written may not have reached the server yet
    if(mirror->written_recently(address))
      continue;
    auto& g = groups[mirror];
    g.parent = g.addresses.empty() ? address : common_parent(g.parent, address);
    g.addresses.push_back(address);
  }
  for(auto& [mirror, g] : groups)
  {
    if(g.addresses.size() > oscquery_mirror_protocol::bulk_refresh_threshold
       && g.parent != "/")
      mirror->refresh_tree(g.parent);
    else
      for(const auto& a : g.addresses)
        mirror->refresh_unfollowed(a, true);
  }
}

void load_oscquery_device(net::device_base& dev, std::string json)
{
  rapidjson::Document doc;
  doc.Parse(json.c_str());
  if(!doc.HasParseError())
    json_parser::parse_namespace(dev.get_root_node(), doc);
}
}
