#pragma once
#include <ossia/detail/logger.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/http/http_client.hpp>
#include <ossia/network/resolve.hpp>

#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/erase.hpp>

#include <chrono>
#include <mutex>

namespace ossia::oscquery_asio
{

template <typename State>
class async_run_scope
{
public:
  explicit async_run_scope(State& s) noexcept
  {
    std::lock_guard lock{s.mutex};
    if(s.active)
    {
      ++s.running;
      m_state = &s;
    }
  }

  ~async_run_scope()
  {
    if(m_state)
    {
      std::lock_guard lock{m_state->mutex};
      if(--m_state->running == 0)
        m_state->idle.notify_all();
    }
  }

  async_run_scope(const async_run_scope&) = delete;
  async_run_scope& operator=(const async_run_scope&) = delete;

  explicit operator bool() const noexcept { return m_state != nullptr; }

private:
  State* m_state{};
};

//! No reply of the run starts once it returns. Whether none runs any more.
template <typename State>
bool end_async_run(const std::shared_ptr<State>& s)
{
  std::lock_guard lock{s->mutex};
  s->active = false;
  return s->running == 0;
}

template <typename State>
bool async_run_idle(const std::shared_ptr<State>& s)
{
  std::lock_guard lock{s->mutex};
  return s->running == 0;
}

//! Waits for the replies of an ended run, at most 5 s, and not on a thread
//! that runs the context, where one of them may wait for this thread.
template <typename State>
void wait_async_run(const std::shared_ptr<State>& s, boost::asio::io_context& ctx)
{
  if(ctx.get_executor().running_in_this_thread())
    return;

  std::unique_lock lock{s->mutex};
  using namespace std::chrono_literals;
  if(!s->idle.wait_for(lock, 5s, [&] { return s->running == 0; }))
    ossia::logger().error(
        "OSCQuery mirror: a reply still runs after 5 s, stopping without waiting for it");
}

template <typename State>
struct http_async_answer
{
  static constexpr auto reserve_expect = 65535 * 8;
  std::weak_ptr<State> state;

  template <typename T, typename S>
  void operator()(T& req, const S& str)
  {
    if(auto ptr = state.lock())
    {
      if(async_run_scope run{*ptr})
      {
        ptr->self.on_text_message(*ptr, str);
      }
    }
  }
};

template <typename State>
struct http_async_value_answer
{
  static constexpr auto reserve_expect = 1500;
  std::weak_ptr<State> state;
  std::string source_address;

  template <typename T, typename S>
  void operator()(T& req, const S& str)
  {
    if(auto ptr = state.lock())
    {
      if(async_run_scope run{*ptr})
      {
        ptr->self.on_value_http_message(source_address, str);
      }
    }
  }
};

struct http_async_error
{
  template <typename T>
  void operator()(T& req)
  {
    req.close();
  }
};

template <typename T>
auto wait_for_future(
    const std::future<T>& fut, std::chrono::milliseconds timeout,
    boost::asio::io_context& ctx)
{
  std::future_status status = fut.wait_for(std::chrono::seconds(0));

  auto t0 = std::chrono::steady_clock::now();

  while(status != std::future_status::ready)
  {
    ctx.poll_one();
    if((status = fut.wait_for(std::chrono::seconds(0))) == std::future_status::ready)
      return status;

    auto t1 = std::chrono::steady_clock::now();
    if(std::chrono::duration_cast<std::chrono::seconds>(t1 - t0) > timeout)
    {
      return status;
      break;
    }
  }

  return status;
}
template <typename State>
struct http_async_request
    : ossia::net::http_get_request<http_async_answer<State>, http_async_error>
{
  using ossia::net::http_get_request<
      http_async_answer<State>, http_async_error>::http_get_request;
};

template <typename State>
struct http_async_value_request
    : ossia::net::http_get_request<http_async_value_answer<State>, http_async_error>
{
  using ossia::net::http_get_request<
      http_async_value_answer<State>, http_async_error>::http_get_request;
};

struct http_async_client_context
{
  using ctx = boost::asio::io_context;
  using executor = ctx::executor_type;
  using work = boost::asio::executor_work_guard<executor>;
  std::shared_ptr<work> worker;
};

inline std::string asio_to_ip(std::string_view uri)
{
  return std::string(ossia::url_to_host_and_port(uri).host);
}
}
