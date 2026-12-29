#pragma once
#include <ossia/network/context.hpp>
#include <ossia/network/sockets/configuration.hpp>
#include <ossia/network/sockets/writers.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/ip/v6_only.hpp>
#include <boost/asio/local/datagram_protocol.hpp>
#include <boost/asio/placeholders.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/write.hpp>

#include <nano_signal_slot.hpp>

#include <cstdint>

namespace ossia::net
{
class tcp_listener
{
public:
  using proto = boost::asio::ip::tcp;
  using socket = typename proto::socket;

  tcp_listener() = delete;
  tcp_listener(const tcp_listener&) = delete;
  tcp_listener& operator=(const tcp_listener&) = delete;
  tcp_listener(tcp_listener&&) = default;
  tcp_listener& operator=(tcp_listener&&) = default;
  explicit tcp_listener(proto::socket sock)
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

  void write(const boost::asio::const_buffer& buf)
  {
    boost::system::error_code ec;
    boost::asio::write(m_socket, buf, ec);
  }

  void on_close() { }

  void on_fail() { }

  proto::socket m_socket;
};

class tcp_server
{
public:
  using proto = boost::asio::ip::tcp;
  using socket = typename proto::socket;
  using listener = tcp_listener;

  tcp_server(const inbound_socket_configuration& conf, boost::asio::io_context& ctx)
      : m_context{ctx}
      , m_acceptor{boost::asio::make_strand(ctx)}
  {
#if !defined(__EMSCRIPTEN__)
    auto addr = boost::asio::ip::make_address(conf.bind);
    proto::endpoint ep{addr, conf.port};
    m_acceptor.open(ep.protocol());
#if defined(_WIN32)
    // On Windows SO_REUSEADDR lets two sockets listen on one port, and a client
    // reaches either; as in websocket_server_beast.cpp
    m_acceptor.set_option(
        boost::asio::detail::socket_option::boolean<SOL_SOCKET, SO_EXCLUSIVEADDRUSE>{
            true});
#else
    m_acceptor.set_option(boost::asio::socket_base::reuse_address(true));
#endif
    if(addr.is_v6())
    {
      boost::system::error_code ec;
      m_acceptor.set_option(boost::asio::ip::v6_only(false), ec);
    }
    m_acceptor.bind(ep);
    m_acceptor.listen();
#endif
  }

  tcp_server(
      const inbound_socket_configuration& conf, ossia::net::network_context_ptr ctx)
      : tcp_server{conf, ctx->context}
  {
  }

  boost::asio::io_context& m_context;
  proto::acceptor m_acceptor;
};

class tcp_client
{
public:
  using proto = boost::asio::ip::tcp;
  using socket = typename proto::socket;

  tcp_client(const outbound_socket_configuration& conf, boost::asio::io_context& ctx)
      : m_context{ctx}
      , m_endpoint{boost::asio::ip::make_address(conf.host), conf.port}
      , m_socket{boost::asio::make_strand(ctx)}
  {
  }

  void connect()
  {
    boost::system::error_code ec;
    m_connected = false;
    if(m_socket.is_open())
      m_socket.close(ec);
    m_socket.open(m_endpoint.protocol(), ec);
    if(ec)
    {
      on_fail();
      return;
    }
    m_socket.set_option(boost::asio::ip::tcp::no_delay{true}, ec);
    m_socket.set_option(boost::asio::socket_base::reuse_address{true}, ec);

    m_socket.async_connect(
        m_endpoint, [this, alive = m_lifetime.watch()](
                        const boost::system::error_code& ec, auto&&...) {
      // The client may have been destroyed while the connect was in flight;
      // see lifetime_token.
      if(alive.expired() || ec == boost::asio::error::operation_aborted)
        return;

      if(m_socket.is_open() && !ec)
      {
        m_connected = true;
        m_connection++;
        on_open();
      }
      else
      {
        m_connected = false;
        puts(ec.message().c_str());
        boost::system::error_code close_ec;
        m_socket.close(close_ec);
        on_fail();
      }
    });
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
      m_connected = false;
      on_close();
    });
  }

  void write(const char* data, std::size_t sz)
  {
    boost::system::error_code ec;
    boost::asio::write(m_socket, boost::asio::const_buffer(data, sz), ec);
  }

  Nano::Signal<void()> on_open;
  Nano::Signal<void()> on_close;
  Nano::Signal<void()> on_fail;

  boost::asio::io_context& m_context;
  proto::endpoint m_endpoint;
  proto::socket m_socket;
  bool m_connected{false};
  //! Counts the connections opened, on the executor of the socket
  std::uint64_t m_connection{};

  // Guards the handlers of connect() and close(); the pending reads of a framed
  // client are guarded by the decoder's receive_guard. See lifetime_token.
  lifetime_token m_lifetime;
};
}
