#pragma once
#include <ossia/detail/logger.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/sockets/configuration.hpp>
#include <ossia/network/sockets/writers.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/local/datagram_protocol.hpp>
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/placeholders.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/write.hpp>

#include <nano_signal_slot.hpp>

#include <memory>
#include <mutex>

namespace ossia::net
{
#if defined(BOOST_ASIO_HAS_LOCAL_SOCKETS)
class unix_datagram_socket
{
  using proto = boost::asio::local::datagram_protocol;

public:
  unix_datagram_socket(const fd_configuration& conf, boost::asio::io_context& ctx)
      : m_context{ctx}
      , m_endpoint{conf.fd}
      , m_socket{boost::asio::make_strand(ctx)}
  {
  }

  void open()
  {
    {
      std::lock_guard lock{m_receiving->mutex};
      m_receiving->on = true;
    }
    ::unlink(m_endpoint.path().data());
    m_socket.open();
    m_socket.bind(m_endpoint);
  }

  void connect()
  {
    m_socket.open();
    // m_socket.connect(m_endpoint);
  }

  //! No datagram is handed to a callback from now on; waits for one being
  //! handled on another thread. Not to be called with a lock that callback
  //! takes. open() receives again.
  void stop_receiving()
  {
    std::lock_guard lock{m_receiving->mutex};
    m_receiving->on = false;
  }

  //! Runs f while no datagram is being handed to a callback, e.g. to change
  //! what the callback reads. Not to be called with a lock that callback takes.
  template <typename F>
  void with_receive_lock(F&& f)
  {
    std::lock_guard lock{m_receiving->mutex};
    f();
  }

  void close()
  {
    // The posted lambda can run after the socket is gone, or while it is
    // destroyed on another thread: it runs under the mutex the destructor takes.
    if(m_socket.is_open())
    {
      boost::asio::post(m_context, [this, receiving = m_receiving] {
        std::lock_guard lock{receiving->mutex};
        if(!receiving->alive)
          return;

        try
        {
          m_socket.shutdown(boost::asio::ip::udp::socket::shutdown_both);
        }
        catch(...)
        {
        }
        m_socket.close();
        on_close();
      });
    }
  }

  //! As udp_receive_socket::receive: a datagram is handed to the callback
  //! under the mutex of m_receiving, and only while receiving, so that
  //! stop_receiving() and the destruction of the socket wait for a datagram
  //! being handled on another thread, and none is handled after them. A
  //! completion queued before the socket went touches nothing of it.
  template <typename F>
  void receive(F f)
  {
    m_socket.async_receive_from(
        boost::asio::mutable_buffer(&m_data[0], std::size(m_data)), m_endpoint,
        [this, f, receiving = m_receiving](
            boost::system::error_code ec, std::size_t sz) {
      if(ec == boost::asio::error::operation_aborted)
        return;
      std::lock_guard lock{receiving->mutex};
      if(!receiving->on)
        return;

      if(!ec && sz > 0)
        try
        {
          f(m_data, sz);
        }
        catch(...)
        {
        }

      if(!receiving->on)
        return;
      this->receive(f);
        });
  }

  void write(const char* data, std::size_t sz)
  {
    m_socket.send_to(boost::asio::buffer(data, sz), m_endpoint);
  }

  ~unix_datagram_socket()
  {
    // Waits for a datagram being handled, or a close() being run, on another
    // thread; none of them touches the socket afterwards.
    {
      std::lock_guard lock{m_receiving->mutex};
      m_receiving->on = false;
      m_receiving->alive = false;
    }

    // Cancel pending async_receive_from + drain so the recv_op's stored
    // completion handler runs (with operation_aborted) and gets cleanly
    // freed *before* `this` and m_data go out of scope. Otherwise the
    // op outlives this object, and when its captured handler is later
    // destroyed by the io_context the dangling layout corrupts libc++'s
    // std::function vtable pointer (SIGBUS / EXC_ARM_DA_ALIGN @ 0x2 on
    // macos-15 arm64 Debug shared).
    if(m_socket.is_open())
    {
      boost::system::error_code ec;
      m_socket.cancel(ec);
      m_socket.close(ec);
    }
    while(m_context.poll() > 0) { }
  }

  Nano::Signal<void()> on_close;

  boost::asio::io_context& m_context;
  proto::endpoint m_endpoint;
  proto::socket m_socket;
  alignas(16) char m_data[65535];

  // Recursive: a callback, or on_close, may stop or destroy its own socket
  struct receiving_state
  {
    std::recursive_mutex mutex;
    bool on{true};
    bool alive{true};
  };
  std::shared_ptr<receiving_state> m_receiving{std::make_shared<receiving_state>()};
};

class unix_stream_listener
{
public:
  using proto = boost::asio::local::stream_protocol;
  unix_stream_listener() = delete;
  unix_stream_listener(const unix_stream_listener&) = delete;
  unix_stream_listener& operator=(const unix_stream_listener&) = delete;
  unix_stream_listener(unix_stream_listener&&) = default;
  unix_stream_listener& operator=(unix_stream_listener&&) = default;
  explicit unix_stream_listener(proto::socket sock)
      : m_socket{std::move(sock)}
  {
  }

  void close()
  {
    // FIXME async?
    try
    {
      m_socket.shutdown(boost::asio::ip::udp::socket::shutdown_both);
    }
    catch(...)
    {
    }
    m_socket.close();
  }

  //! A client that left is skipped, as with TCP: the others still get it
  void write(const boost::asio::const_buffer& buf)
  {
    boost::system::error_code ec;
    boost::asio::write(m_socket, buf, ec);
  }

  void on_close() { }

  void on_fail() { }

  proto::socket m_socket;
};

class unix_stream_server
{
public:
  using proto = boost::asio::local::stream_protocol;
  using listener = unix_stream_listener;
  [[no_unique_address]] struct ensure_reuse
  {
    explicit ensure_reuse(const proto::endpoint& endpoint)
    {
      ::unlink(endpoint.path().data());
    }
  } m_ensure_reuse;

  unix_stream_server(const fd_configuration& conf, boost::asio::io_context& ctx)
      : m_ensure_reuse{conf.fd}
      , m_context{ctx}
      , m_acceptor{boost::asio::make_strand(ctx), conf.fd}
  {
  }

  unix_stream_server(const fd_configuration& conf, ossia::net::network_context_ptr ctx)
      : unix_stream_server{conf, ctx->context}
  {
  }

  boost::asio::io_context& m_context;
  proto::acceptor m_acceptor;
};

class unix_stream_client
{
public:
  using proto = boost::asio::local::stream_protocol;
  using socket = typename proto::socket;

  unix_stream_client(const fd_configuration& conf, boost::asio::io_context& ctx)
      : m_context{ctx}
      , m_endpoint{conf.fd}
      , m_socket{boost::asio::make_strand(ctx)}
  {
  }

  void connect()
  {
    m_socket.connect(m_endpoint);
    on_open();
  }

  bool connected() const { return m_connected; }

  void close()
  {
    boost::asio::post(m_context, [this, alive = m_lifetime.watch()] {
      if(alive.expired())
        return;

      try
      {
        m_socket.shutdown(boost::asio::ip::udp::socket::shutdown_both);
      }
      catch(...)
      {
      }
      m_socket.close();
      on_close();
    });
  }

  void write(const char* data, std::size_t sz)
  {
    boost::asio::write(m_socket, boost::asio::buffer(data, sz));
  }

  Nano::Signal<void()> on_open;
  Nano::Signal<void()> on_close;
  Nano::Signal<void()> on_fail;

  boost::asio::io_context& m_context;
  proto::endpoint m_endpoint;
  proto::socket m_socket;
  bool m_connected{false};

  // Guards the handler posted by close(); the pending reads of a framed client
  // are guarded by the decoder's receive_guard. See lifetime_token.
  lifetime_token m_lifetime;
};
#endif
}
