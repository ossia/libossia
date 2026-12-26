#pragma once
#include <ossia/network/sockets/cobs_framing.hpp>
#include <ossia/network/sockets/fixed_length_framing.hpp>
#include <ossia/network/sockets/size_prefix_framing.hpp>
#include <ossia/network/sockets/slip_framing.hpp>
#include <ossia/network/sockets/stx_etx_framing.hpp>
#include <ossia/network/sockets/tcp_socket.hpp>
#include <ossia/network/sockets/udp_socket.hpp>
#include <ossia/network/sockets/unix_socket.hpp>
#include <ossia/network/sockets/var_size_prefix_framing.hpp>
#include <ossia/network/sockets/writers.hpp>

#include <boost/asio/post.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

namespace ossia::net
{

template <typename Base, typename Framing>
struct framed_listener : public Base
{
  using proto = typename Base::proto;
  using socket = typename proto::socket;
  using decoder = typename Framing::template decoder<socket>;

  template <typename F>
  framed_listener(socket&& sock, F f)
      : Base{std::move(sock)}
      , m_decoder{this->m_socket}
  {
    m_decoder.receive(stream_processor<framed_listener, F>{*this, std::move(f)});
  }

  decoder m_decoder;
};

template <typename Base, typename Framing>
struct framed_server : Base
{
public:
  using proto = typename Base::proto;
  using socket = typename proto::socket;
  using listener = framed_listener<typename Base::listener, Framing>;
  using encoder =
      typename Framing::template encoder<multi_socket_writer<std::shared_ptr<listener>>>;
  using decoder = typename Framing::template decoder<socket>;

  template <typename... Args>
  framed_server(Args&&... args)
      : Base{std::forward<Args>(args)...}
      , m_writer{m_written}
      , m_encoder{m_writer}
  {
  }

  template <typename F>
  void close(F f)
  {
    this->m_context.post([this, f] {
      for(auto& sock : m_sockets)
      {
        sock.close();
      }
      f();
    });
  }

  //! Accepts connections and hands f what they receive. Under the guard of the
  //! server: stop_receiving() and the destruction of the server wait for a
  //! connection being accepted on another thread, and none is accepted after.
  template <typename F>
  void listen(F f)
  {
    this->m_acceptor.async_accept(
        [this, receiving = m_receiving.watch(),
         f = std::move(f)](boost::system::error_code ec, socket socket) {
      auto lock = receive_guard::hold(receiving);
      if(!lock)
        return;
      if(ec == boost::asio::error::operation_aborted)
        return;

      if(!ec)
      {
        auto l = std::make_shared<listener>(std::move(socket), f);
        std::lock_guard sockets{m_sockets_mutex};
        m_sockets.push_back(std::move(l));
      }

      listen(std::move(f));
    });
  }

  //! No connection is accepted and nothing received is handed on from now on;
  //! waits for what is being handed on on another thread. Not to be called
  //! with a lock that what it is handed to takes.
  void stop_receiving()
  {
    m_receiving.with_lock([this] {
      m_receiving.stop();
      for(auto& sock : m_sockets)
        sock->m_decoder.m_receiving.stop();
    });
  }

  //! Runs f while nothing received is handed on, e.g. to change what it is
  //! handed to. Not to be called with a lock that this takes.
  template <typename F>
  void with_receive_lock(F&& f)
  {
    m_receiving.with_lock([&] { with_listeners_locked(0, f); });
  }

  //! Any thread; waits for another write. The writes block on a client that
  //! does not read, so they go to a copy of the list: connections are still
  //! accepted meanwhile.
  void write(const char* data, std::size_t sz)
  {
    std::lock_guard writing{m_write_mutex};
    {
      std::lock_guard sockets{m_sockets_mutex};
      m_written.assign(m_sockets.begin(), m_sockets.end());
    }
    m_encoder.write(data, sz);
    m_written.clear();
  }

  std::mutex m_sockets_mutex;
  std::vector<std::shared_ptr<listener>> m_sockets;
  std::mutex m_write_mutex;
  std::vector<std::shared_ptr<listener>> m_written;
  multi_socket_writer<std::shared_ptr<listener>> m_writer;
  encoder m_encoder;
  receive_guard m_receiving;

private:
  template <typename F>
  void with_listeners_locked(std::size_t i, F& f)
  {
    if(i == m_sockets.size())
      f();
    else
      m_sockets[i]->m_decoder.m_receiving.with_lock(
          [&] { with_listeners_locked(i + 1, f); });
  }
};

template <typename Base, typename Framing>
struct framed_client : Base
{
  using socket = typename Base::socket;
  using encoder = typename Framing::template encoder<socket>;
  using decoder = typename Framing::template decoder<socket>;

  template <typename... Args>
  framed_client(Args&&... args)
      : Base{std::forward<Args>(args)...}
      , m_encoder{this->m_socket}
      , m_decoder{this->m_socket}
  {
    this->on_open.template connect<&framed_client::start_reading>(*this);
  }

  //! Any thread. The reads start on the executor of the socket, now if it is
  //! connected and again on each connection it opens.
  template <typename F>
  void receive(F f)
  {
    boost::asio::post(
        this->m_socket.get_executor(),
        [this, receiving = m_decoder.m_receiving.watch(), f = std::move(f)]() mutable {
      auto lock = receive_guard::hold(receiving);
      if(!lock)
        return;
      m_start_reading = [this, f = std::move(f)] {
        m_decoder.receive(stream_processor<framed_client, F>{*this, f});
      };
      start_reading();
    });
  }

  //! Nothing received is handed on from now on; waits for what is being handed
  //! on on another thread. Not to be called with a lock that what it is handed
  //! to takes.
  void stop_receiving() { m_decoder.m_receiving.stop(); }

  //! Runs f while nothing received is handed on, e.g. to change what it is
  //! handed to. Not to be called with a lock that this takes.
  template <typename F>
  void with_receive_lock(F&& f)
  {
    m_decoder.m_receiving.with_lock(std::forward<F>(f));
  }

  void write(const char* data, std::size_t sz)
  {
    m_encoder.write(data, sz);
  }

  encoder m_encoder;
  decoder m_decoder;

private:
  //! On the executor of the socket; once for each connection
  void start_reading()
  {
    if(!m_start_reading || !this->m_connected || m_reading == this->m_connection)
      return;
    m_reading = this->m_connection;
    m_start_reading();
  }

  std::function<void()> m_start_reading;
  std::uint64_t m_reading{};
};

template <typename Base, typename Framing>
struct framed_socket : Base
{
  using socket = typename Base::socket;
  using encoder = typename Framing::template encoder<socket>;
  using decoder = typename Framing::template decoder<socket>;

  template <typename... Args>
  framed_socket(Args&&... args)
      : Base{std::forward<Args>(args)...}
      , m_encoder{this->m_socket}
      , m_decoder{this->m_socket}
  {
  }

  template <typename F>
  void listen(F f)
  {
    Base::open();
    m_decoder.receive(stream_processor<framed_socket, F>{*this, std::move(f)});
  }

  template <typename F>
  void receive(F f)
  {
    m_decoder.receive(stream_processor<framed_socket, F>{*this, std::move(f)});
  }

  //! Nothing received is handed on from now on; waits for what is being handed
  //! on on another thread. Not to be called with a lock that what it is handed
  //! to takes.
  void stop_receiving() { m_decoder.m_receiving.stop(); }

  //! Runs f while nothing received is handed on, e.g. to change what it is
  //! handed to. Not to be called with a lock that this takes.
  template <typename F>
  void with_receive_lock(F&& f)
  {
    m_decoder.m_receiving.with_lock(std::forward<F>(f));
  }

  void write(const char* data, std::size_t sz)
  {
    m_encoder.write(data, sz);
  }

  encoder m_encoder;
  decoder m_decoder;
};

struct tcp_size_prefix_server : framed_server<tcp_server, size_prefix_framing>
{
  using framed_server::framed_server;
};
struct tcp_slip_server : framed_server<tcp_server, slip_framing>
{
  using framed_server::framed_server;
};

struct tcp_size_prefix_client : framed_client<tcp_client, size_prefix_framing>
{
  using framed_client::framed_client;
};
struct tcp_slip_client : framed_client<tcp_client, slip_framing>
{
  using framed_client::framed_client;
};
struct tcp_cobs_client : framed_client<tcp_client, cobs_framing>
{
  using framed_client::framed_client;
};
struct tcp_cobs_server : framed_server<tcp_server, cobs_framing>
{
  using framed_server::framed_server;
};

#if defined(BOOST_ASIO_HAS_LOCAL_SOCKETS)
struct unix_stream_size_prefix_server
    : framed_server<unix_stream_server, size_prefix_framing>
{
  using framed_server::framed_server;
};
struct unix_stream_slip_server : framed_server<unix_stream_server, slip_framing>
{
  using framed_server::framed_server;
};
struct unix_stream_cobs_server : framed_server<unix_stream_server, cobs_framing>
{
  using framed_server::framed_server;
};

struct unix_stream_size_prefix_client
    : framed_socket<unix_stream_client, size_prefix_framing>
{
  using framed_socket::framed_socket;
};
struct unix_stream_slip_client : framed_socket<unix_stream_client, slip_framing>
{
  using framed_socket::framed_socket;
};
struct unix_stream_cobs_client : framed_socket<unix_stream_client, cobs_framing>
{
  using framed_socket::framed_socket;
};
#endif

}
