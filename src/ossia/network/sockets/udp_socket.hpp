#pragma once
#include <ossia/detail/call_gate.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/detail/mutex.hpp>
#include <ossia/network/sockets/configuration.hpp>
#include <ossia/network/sockets/writers.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/multicast.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/ip/v6_only.hpp>
#include <boost/asio/local/datagram_protocol.hpp>
#include <boost/asio/placeholders.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/write.hpp>

#if !defined(_WIN32)
#include <sys/socket.h>
#endif

#include <nano_signal_slot.hpp>

#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace ossia::net
{

inline boost::asio::ip::address unmapped(const boost::asio::ip::address& addr)
{
  if(addr.is_v6() && addr.to_v6().is_v4_mapped())
    return boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, addr.to_v6());
  return addr;
}

//! An IPv6 interface is designated by its index: given as a number, a name, or the
//! scope of an address
inline unsigned int ipv6_interface_index(const std::string& iface)
{
  if(iface.empty())
    return 0;
  boost::system::error_code ec;
  auto addr = boost::asio::ip::make_address(iface, ec);
  if(!ec)
    return addr.is_v6() ? addr.to_v6().scope_id() : 0;
  if(iface.find_first_not_of("0123456789") == std::string::npos)
    return std::stoul(iface);
  return boost::asio::ip::make_address_v6("fe80::%" + iface).scope_id();
}

class udp_receive_socket
{
  using proto = boost::asio::ip::udp;

public:
  udp_receive_socket(boost::asio::io_context& ctx)
      : m_context{ctx}
      , m_socket{boost::asio::make_strand(ctx)}
  {
  }

  udp_receive_socket(const inbound_socket_configuration& conf, boost::asio::io_context& ctx)
      : m_context{ctx}
      , m_endpoint{boost::asio::ip::make_address(conf.bind), conf.port}
      , m_socket{boost::asio::make_strand(ctx)}
      , m_multicast_group{conf.multicast_group}
      , m_multicast_interface{conf.multicast_interface}
  {
  }

  //! Waits for a datagram being handled, or a close() being run, on another
  //! thread; none of them touches the socket afterwards.
  ~udp_receive_socket()
  {
    std::lock_guard lock{m_receiving->mutex};
    m_receiving->on = false;
    m_receiving->alive = false;
  }

  void assign(int sock) { m_socket.assign(m_endpoint.protocol(), sock); }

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

  void open()
  {
    {
      std::lock_guard lock{m_receiving->mutex};
      m_receiving->on = true;
    }
#if defined(__EMSCRIPTEN__)
    // A browser has no way to bind a port.
    return;
#else
    boost::system::error_code ec;
    m_socket.open(m_endpoint.protocol(), ec);
    if(ec && m_endpoint.address().is_v6() && m_endpoint.address().is_unspecified())
    {
      m_endpoint = proto::endpoint{boost::asio::ip::address_v4::any(), m_endpoint.port()};
      ec = {};
      m_socket.open(m_endpoint.protocol(), ec);
    }
    if(ec)
      throw boost::system::system_error{ec};
    struct close_on_failure
    {
      proto::socket& socket;
      int exceptions = std::uncaught_exceptions();
      ~close_on_failure()
      {
        if(std::uncaught_exceptions() > exceptions)
        {
          boost::system::error_code ignore;
          socket.close(ignore);
        }
      }
    } guard{m_socket};
    if(m_endpoint.address().is_v6())
      m_socket.set_option(boost::asio::ip::v6_only(false), ec);
    if(!m_multicast_group.empty())
    {
      m_socket.set_option(boost::asio::ip::udp::socket::reuse_address(true));
#if defined(SO_REUSEPORT)
      // macOS / *BSD require SO_REUSEPORT in addition to SO_REUSEADDR for
      // multiple processes to share a multicast port. On Linux it's harmless
      // (kernel allows it for multicast). Windows has no SO_REUSEPORT.
      using reuse_port
          = boost::asio::detail::socket_option::boolean<SOL_SOCKET, SO_REUSEPORT>;
      boost::system::error_code ec;
      m_socket.set_option(reuse_port(true), ec);
#endif
    }
    reserve_receive_buffer();
    m_socket.bind(m_endpoint);
    if(!m_multicast_group.empty())
    {
      const auto group = boost::asio::ip::make_address(m_multicast_group);
      if(group.is_v6())
      {
        m_socket.set_option(boost::asio::ip::multicast::join_group(
            group.to_v6(), ipv6_interface_index(m_multicast_interface)));
      }
      else
      {
        const auto iface = boost::asio::ip::make_address_v4(m_multicast_interface);
        m_socket.set_option(
            boost::asio::ip::multicast::join_group(group.to_v4(), iface));
      }
    }
#endif
  }

  void close()
  {
    // Posts a lambda that can run after the socket is gone: the usual shutdown
    // is close() followed by dropping the owner, maybe on another thread. It
    // runs under the mutex of m_receiving, which the destructor takes: a
    // socket is not destroyed while it is being closed.
    if(m_socket.is_open())
    {
      boost::asio::post(
          m_context, [this, alive = m_lifetime.watch(), receiving = m_receiving] {
        if(alive.expired())
          return;
        std::lock_guard lock{receiving->mutex};
        if(!receiving->alive)
          return;

        boost::system::error_code ec;
        m_socket.shutdown(boost::asio::ip::udp::socket::shutdown_both, ec);
        m_socket.close(ec);
        on_close();
      });
    }
  }

  //! The receive handler returns on operation_aborted before touching anything,
  //! and hands the callback a buffer rather than something referencing the
  //! socket - so it is safe after the socket is gone; SocketLifetimeTest checks
  //! it under ASan. The callback belongs to the owner of the socket: a datagram
  //! is handed to it under the mutex of m_receiving, and only while receiving,
  //! so that stop_receiving() and the destruction of the socket wait for a
  //! datagram being handled on another thread, and none is handled after them.
  template <typename F>
  void receive(F f)
  {
#if defined(__EMSCRIPTEN__)
    (void)f;
    return;
#else
    m_socket.async_receive_from(
        boost::asio::mutable_buffer(&m_data[0], std::size(m_data)), m_endpoint,
        [this, f, receiving = m_receiving](auto ec, std::size_t sz) {
      if(ec == boost::asio::error::operation_aborted
         || ec == boost::asio::error::bad_descriptor)
        return;
      // Nothing of a socket that is gone or stopped is touched
      std::lock_guard lock{receiving->mutex};
      if(!receiving->on)
        return;

      if(!ec && sz > 0)
      {
        try
        {
          f(m_data, sz);
        }
        catch(const std::exception& e)
        {
          ossia::logger().error("[udp_socket::receive]: {}", e.what());
        }
        catch(...)
        {
          ossia::logger().error("[udp_socket::receive]: unknown error");
        }
      }

      if(!receiving->on)
        return;
      this->receive(f);
        });
#endif
  }

  //! A device with a thousand addresses is sent as many datagrams at once: with
  //! the default of Linux, some 220 small ones wait and the others are dropped.
  //! The system may give less than what is asked (net.core.rmem_max).
  static constexpr int receive_buffer_bytes = 1024 * 1024;
  void reserve_receive_buffer()
  {
    boost::system::error_code ec;
    boost::asio::socket_base::receive_buffer_size size;
    m_socket.get_option(size, ec);
    if(!ec && size.value() < receive_buffer_bytes)
      m_socket.set_option(
          boost::asio::socket_base::receive_buffer_size{receive_buffer_bytes}, ec);
  }

  Nano::Signal<void()> on_close;

  boost::asio::io_context& m_context;
  proto::endpoint m_endpoint;
  proto::socket m_socket;
  std::string m_multicast_group;
  std::string m_multicast_interface;
  alignas(16) char m_data[65535];
  lifetime_token m_lifetime;

  // Recursive: a callback, or on_close, may stop or destroy its own socket
  struct receiving_state
  {
    std::recursive_mutex mutex;
    bool on{true};
    bool alive{true};
  };
  std::shared_ptr<receiving_state> m_receiving{std::make_shared<receiving_state>()};
};

//! A UDP receiver whose close() releases the port before it returns, from any
//! thread, and after which its callback is not running on another thread.
//! The callback may close it. The pending receive owns the receiver.
//! close_without_waiting() releases the port and stops the receives without
//! waiting; wait_idle() then waits for a callback still running.
class udp_guarded_receiver : public std::enable_shared_from_this<udp_guarded_receiver>
{
public:
  using callback = std::function<void(const char*, std::size_t)>;

  udp_guarded_receiver(
      const inbound_socket_configuration& conf, boost::asio::io_context& ctx)
      : m_socket{conf, ctx}
  {
  }

  udp_guarded_receiver(const udp_guarded_receiver&) = delete;
  udp_guarded_receiver& operator=(const udp_guarded_receiver&) = delete;

  void open()
  {
    ossia::lock_t lock{m_mutex};
    m_socket.open();
  }

  uint16_t local_port()
  {
    ossia::lock_t lock{m_mutex};
    boost::system::error_code ec;
    auto ep = m_socket.m_socket.local_endpoint(ec);
    return ec ? 0 : ep.port();
  }

  void receive(callback f)
  {
    ossia::lock_t lock{m_mutex};
    m_callback = std::move(f);
    if(!m_calls.closed())
      arm();
  }

  void close()
  {
    close_without_waiting();
    wait_idle();
  }

  //! Whether no callback runs on another thread
  bool close_without_waiting()
  {
    {
      ossia::lock_t lock{m_mutex};
      m_calls.close();
      boost::system::error_code ec;
      m_socket.m_socket.close(ec);
    }
    return idle();
  }

  bool idle() const noexcept { return m_calls.wait(std::chrono::milliseconds{0}); }

  void wait_idle() const noexcept { m_calls.wait(); }

private:
  void arm() TS_REQUIRES(m_mutex)
  {
#if !defined(__EMSCRIPTEN__)
    m_socket.m_socket.async_receive_from(
        boost::asio::mutable_buffer(m_socket.m_data, std::size(m_socket.m_data)),
        m_sender, [self = shared_from_this()](boost::system::error_code ec, std::size_t sz) {
      self->on_receive(ec, sz);
    });
#endif
  }

  void on_receive(boost::system::error_code ec, std::size_t sz)
  {
    if(ec == boost::asio::error::operation_aborted
       || ec == boost::asio::error::bad_descriptor)
      return;

    if(!ec && sz > 0)
    {
      ossia::call_gate::scope call{m_calls};
      if(!call)
        return;
      try
      {
        m_callback(m_socket.m_data, sz);
      }
      catch(const std::exception& e)
      {
        ossia::logger().error("[udp_socket::receive]: {}", e.what());
      }
      catch(...)
      {
        ossia::logger().error("[udp_socket::receive]: unknown error");
      }
    }

    ossia::lock_t lock{m_mutex};
    if(!m_calls.closed())
      arm();
  }

  ossia::mutex_t m_mutex;
  ossia::call_gate m_calls;
  udp_receive_socket m_socket;
  boost::asio::ip::udp::endpoint m_sender;
  callback m_callback;
};

class udp_send_socket
{
  using proto = boost::asio::ip::udp;

public:
  udp_send_socket(const outbound_socket_configuration& conf, boost::asio::io_context& ctx)
      : m_context{ctx}
      , m_endpoint{boost::asio::ip::make_address(conf.host), conf.port}
      , m_socket{boost::asio::make_strand(ctx)}
      , m_broadcast{conf.broadcast}
      , m_multicast_ttl{conf.multicast_ttl}
      , m_multicast_interface{conf.multicast_interface}
      , m_multicast_loopback{conf.multicast_loopback}
  {
  }

  udp_send_socket(
      const boost::asio::ip::address& host, const uint16_t port,
      boost::asio::io_context& ctx)
      : m_context{ctx}
      , m_endpoint{host, port}
      , m_socket{boost::asio::make_strand(ctx)}
  {
  }

  void connect()
  {
#if defined(__EMSCRIPTEN__)
    return;
#else
    m_socket.open(m_endpoint.protocol());

    m_socket.set_option(boost::asio::ip::udp::socket::reuse_address(true));

    if(m_endpoint.address().is_v6())
    {
      boost::system::error_code ec;
      m_socket.set_option(boost::asio::ip::v6_only(false), ec);
    }

    if(m_broadcast)
      m_socket.set_option(boost::asio::socket_base::broadcast(true));

    if(m_endpoint.address().is_multicast())
    {
      if(m_multicast_ttl)
        m_socket.set_option(boost::asio::ip::multicast::hops(*m_multicast_ttl));
      if(!m_multicast_interface.empty())
      {
        if(m_endpoint.address().is_v6())
          m_socket.set_option(boost::asio::ip::multicast::outbound_interface(
              ipv6_interface_index(m_multicast_interface)));
        else
          m_socket.set_option(boost::asio::ip::multicast::outbound_interface(
              boost::asio::ip::make_address_v4(m_multicast_interface)));
      }
      if(m_multicast_loopback)
      {
        m_socket.set_option(
            boost::asio::ip::multicast::enable_loopback(*m_multicast_loopback));
      }
    }
#endif
  }

  void close()
  {
    // Same as udp_receive_socket::close(): the posted lambda outlives us.
    if(m_socket.is_open())
    {
      boost::asio::post(m_context, [this, alive = m_lifetime.watch()] {
        if(alive.expired())
          return;

        boost::system::error_code ec;
        m_socket.shutdown(boost::asio::ip::udp::socket::shutdown_both, ec);
        m_socket.close(ec);
        on_close();
      });
    }
  }

  void write(const proto::endpoint& ep, const char* data, std::size_t sz)
  {
    boost::system::error_code ec;
    m_socket.send_to(boost::asio::const_buffer(data, sz), ep, 0, ec);
  }

  void write(const char* data, std::size_t sz) { write(m_endpoint, data, sz); }

  Nano::Signal<void()> on_close;

  boost::asio::io_context& m_context;
  proto::endpoint m_endpoint;
  proto::socket m_socket;
  bool m_broadcast{};
  std::optional<int> m_multicast_ttl;
  std::string m_multicast_interface;
  std::optional<bool> m_multicast_loopback;
  lifetime_token m_lifetime;
};

}
