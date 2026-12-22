#pragma once
#include <ossia/detail/logger.hpp>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_future.hpp>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace ossia
{

//! Calls a function periodically on a strand.
//!
//! Once stop() returns, the function is not called any more: stop() raises a
//! flag the handler checks before calling the function and before re-arming,
//! waits for a call in progress on another thread, and cancels the wait on the
//! strand. The cancel has to run on the strand: a handler running there re-arms
//! the asio timer, and a cancel from another thread would race with it and miss
//! the new wait.
//! The asio timer and the flag live in a state the handlers share, so a handler
//! that runs late, or after the ossia::timer moved, never reaches freed memory.
class timer
{
public:
  template <typename Executor>
  explicit timer(boost::asio::strand<Executor>& ctx, boost::asio::io_context&)
      : m_executor{ctx}
      , m_state{std::make_shared<state>(m_executor)}
  {
  }

  explicit timer(boost::asio::io_context& ctx)
      : m_executor{boost::asio::make_strand(ctx)}
      , m_state{std::make_shared<state>(m_executor)}
  {
  }

  timer(const timer&) = delete;
  timer(timer&& other) noexcept
      : m_executor{other.m_executor}
      , m_state{std::move(other.m_state)}
      , m_delay{other.m_delay}
  {
  }

  timer& operator=(const timer&) = delete;
  timer& operator=(timer&& other) noexcept
  {
    stop();
    m_executor = other.m_executor;
    m_state = std::move(other.m_state);
    m_delay = other.m_delay;
    return *this;
  }

  ~timer() { stop(); }

  //! Applies from the next wait on when the timer runs.
  void set_delay(std::chrono::milliseconds ms) noexcept
  {
    m_delay = ms;
    if(m_state)
      m_state->delay = ms.count();
  }
  void set_delay(std::chrono::microseconds ms) noexcept
  {
    set_delay(std::chrono::duration_cast<std::chrono::milliseconds>(ms));
  }

  template <typename F>
  void start(F f)
  {
    // Handlers of a stopped run may still be queued: they keep the old state.
    if(!m_state || m_state->is_stopped())
      m_state = std::make_shared<state>(m_executor);
    m_state->delay = m_delay.count();
    arm(m_state, std::move(f));
  }

  void stop()
  {
    if(!m_state)
      return;
    bool was_stopped{};
    {
      std::unique_lock lock{m_state->mutex};
      was_stopped = std::exchange(m_state->stopped, true);
      m_state->idle.wait(lock, [st = m_state.get()] {
        return !st->calling || st->caller == std::this_thread::get_id();
      });
    }

    if(!was_stopped)
      boost::asio::dispatch(m_executor, [st = m_state] { st->timer.cancel(); });
  }

private:
  struct state
  {
    explicit state(const boost::asio::any_io_executor& exec)
        : timer{exec}
    {
    }

    bool is_stopped()
    {
      std::lock_guard lock{mutex};
      return stopped;
    }

    bool enter()
    {
      std::lock_guard lock{mutex};
      if(stopped)
        return false;
      calling = true;
      caller = std::this_thread::get_id();
      return true;
    }

    bool leave()
    {
      std::lock_guard lock{mutex};
      calling = false;
      idle.notify_all();
      return !stopped;
    }

    boost::asio::steady_timer timer;
    std::atomic<std::chrono::milliseconds::rep> delay{};
    std::mutex mutex;
    std::condition_variable idle;
    bool stopped{false};
    bool calling{false};
    std::thread::id caller;
  };

  template <typename F>
  static void arm(std::shared_ptr<state> st, F f)
  {
    auto& t = st->timer;
    t.expires_after(std::chrono::milliseconds{st->delay.load()});
    t.async_wait([st = std::move(st), ff = std::move(f)](auto ec) mutable {
      if(ec == boost::asio::error::operation_aborted)
        return;
      else if(ec)
      {
        ossia::logger().error("timer error: {}", ec.message());
        return;
      }

      if(!st->enter())
        return;
      try
      {
        ff();
      }
      catch(...)
      {
        st->leave();
        throw;
      }
      if(st->leave())
        arm(std::move(st), std::move(ff));
    });
  }

  boost::asio::any_io_executor m_executor;
  std::shared_ptr<state> m_state;
  std::chrono::milliseconds m_delay{};
};

}
