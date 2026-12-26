#pragma once
#include <ossia/detail/config.hpp>

#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>

#include <cinttypes>
#include <memory>
#include <mutex>
#include <vector>

namespace ossia::net
{
/**
 * Liveness token for a socket's asio completion handlers.
 *
 * Closing a descriptor does not make asio forget the operations pending on it:
 * they complete with operation_aborted on a later poll(), often after the owner
 * is gone. Handlers capture `this`, so they take a weak reference to this token
 * and give up once it has expired.
 *
 * Held by value in the tracked object, hence non-copyable.
 */
struct lifetime_token
{
  lifetime_token() = default;
  lifetime_token(const lifetime_token&) = delete;
  lifetime_token(lifetime_token&&) = delete;
  lifetime_token& operator=(const lifetime_token&) = delete;
  lifetime_token& operator=(lifetime_token&&) = delete;

  [[nodiscard]] std::weak_ptr<void> watch() const noexcept { return m_token; }

  //! Expire every watch. Members die after the destructor body, so a socket
  //! closing itself there still looks alive unless this is called first.
  void reset() noexcept { m_token.reset(); }

private:
  std::shared_ptr<void> m_token{std::make_shared<char>()};
};

/**
 * Lets a reader stop handing data on, from any thread.
 *
 * The completion handlers of the reads a reader arms take its state with
 * watch(), and hold() it before touching the reader: they get the lock only
 * while the reader receives. stop() and the destruction of the guard take the
 * same lock, so they wait for data being handed on, on another thread, and
 * none is handed on after them; a handler that runs after the reader is gone
 * touches nothing of it. Recursive: what the data is handed to may stop its
 * own reader: the reader then hands nothing more on, and is not read again.
 * Not to be stopped or destroyed with a lock that what the data is handed to
 * takes.
 *
 * Held by value in the reader, as its last member so that it is destroyed
 * first; non-copyable.
 */
class receive_guard
{
public:
  struct state
  {
    std::recursive_mutex mutex;
    bool on{true};
  };
  using lock_type = std::unique_lock<std::recursive_mutex>;

  receive_guard() = default;
  receive_guard(const receive_guard&) = delete;
  receive_guard(receive_guard&&) = delete;
  receive_guard& operator=(const receive_guard&) = delete;
  receive_guard& operator=(receive_guard&&) = delete;
  ~receive_guard() { stop(); }

  [[nodiscard]] std::shared_ptr<state> watch() const noexcept { return m_state; }

  //! Owns the lock while the reader receives, nothing once it stopped
  [[nodiscard]] static lock_type hold(const std::shared_ptr<state>& s)
  {
    lock_type lock{s->mutex};
    if(!s->on)
      lock.unlock();
    return lock;
  }

  void stop()
  {
    std::lock_guard lock{m_state->mutex};
    m_state->on = false;
  }

  //! Runs f while no data is handed on
  template <typename F>
  void with_lock(F&& f)
  {
    std::lock_guard lock{m_state->mutex};
    f();
  }

private:
  std::shared_ptr<state> m_state{std::make_shared<state>()};
};

template <typename T>
struct socket_writer
{
  T& socket;
  void operator()(const char* data, std::size_t sz) const { socket.write(data, sz); }
};

template <typename Socket>
struct multi_socket_writer
{
  std::vector<Socket>& sockets;
  void write(const boost::asio::const_buffer& buf)
  {
    for(auto& sock : sockets)
    {
      sock->write(buf);
    }
  }
  void write_some(const boost::asio::const_buffer& buf)
  {
    for(auto& sock : sockets)
    {
      sock->write(buf);
    }
  }
};

template <typename T, typename F>
struct stream_processor
{
  T& self;
  F on_message;
  template <typename... Args>
  void operator()(Args&&... args) const
  {
    this->on_message(std::forward<Args>(args)...);
  }

  //! Any error ends the reads: armed again, a read on a socket that is closed
  //! or not connected fails at once, for ever
  bool validate_stream(boost::system::error_code ec) const
  {
    if(!ec)
      return true;

    if(ec == boost::asio::error::eof)
      self.on_close();
    else
      self.on_fail();
    return false;
  }
};
}
