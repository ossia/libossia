#pragma once

// A minimal, fully header-only WebSocket client.
//
// Unlike websocket_client_beast (whose implementation lives in a .cpp and thus
// requires linking libossia), this client is entirely inline so it can be used
// by tiny standalone executables that consume ossia headers only
// (e.g. score's vst/vst3/clap puppets, which link `$<COMPILE_ONLY:ossia>` and
// must not depend on libossia.so).
//
// It supports exactly what those tools need: connect to a ws:// endpoint, fire
// on_open/on_fail/on_close, send text/binary frames and close. It is driven by
// a single-threaded io_context (the caller runs ctx.run()) and must be used and
// destroyed on that thread. Sends are synchronous. No signal is emitted after
// close() or the destructor. wss:// is not supported and fails.

#include <ossia/network/sockets/websocket_common.hpp>

#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include <nano_signal_slot.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <string_view>

namespace ossia::net
{

class websocket_simple_header_client
{
public:
  explicit websocket_simple_header_client(boost::asio::io_context& ctx)
      : m_impl{std::make_shared<impl>(ctx, *this)}
  {
  }

  websocket_simple_header_client(const websocket_simple_header_client&) = delete;
  websocket_simple_header_client& operator=(const websocket_simple_header_client&)
      = delete;

  ~websocket_simple_header_client() { close(); }

  void connect(std::string_view uri) { m_impl->connect(uri); }

  //! False when the frame could not be written.
  bool send_message(std::string_view msg) { return m_impl->send(true, msg); }
  bool send_binary_message(std::string_view msg) { return m_impl->send(false, msg); }

  void close()
  {
    m_impl->owner = nullptr;
    m_impl->close();
  }

  bool connected() const { return m_impl->state == impl::phase::open; }

  Nano::Signal<void()> on_open;
  Nano::Signal<void()> on_close;
  Nano::Signal<void()> on_fail;

private:
  struct impl : std::enable_shared_from_this<impl>
  {
    enum class phase
    {
      idle,
      connecting,
      open,
      closing,
      closed
    };

    impl(boost::asio::io_context& ctx, websocket_simple_header_client& o)
        : resolver{ctx}
        , ws{ctx}
        , timer{ctx}
        , owner{&o}
    {
    }

    void connect(std::string_view uri)
    {
      if(state != phase::idle)
        return;
      auto parsed = parse_websocket_uri(uri);
      if(parsed.secure || !parsed.valid)
      {
        state = phase::closed;
        boost::asio::post(resolver.get_executor(), [self = shared_from_this()] {
          self->emit(&websocket_simple_header_client::on_fail);
        });
        return;
      }

      state = phase::connecting;
      host = websocket_host_header(parsed);
      path = parsed.path;
      ws.read_message_max(32'000'000);
      ws.set_option(boost::beast::websocket::stream_base::timeout::suggested(
          boost::beast::role_type::client));
      resolver.async_resolve(
          parsed.host, parsed.port,
          [self = shared_from_this()](
              boost::beast::error_code ec,
              boost::asio::ip::tcp::resolver::results_type results) {
        self->on_resolve(ec, std::move(results));
      });
    }

    bool send(bool text, std::string_view msg)
    {
      if(state != phase::open)
        return false;
      boost::beast::error_code ec;
      ws.text(text);
      ws.write(boost::asio::buffer(msg.data(), msg.size()), ec);
      if(ec)
      {
        shutdown();
        emit(&websocket_simple_header_client::on_close);
        return false;
      }
      return true;
    }

    void close()
    {
      switch(state)
      {
        case phase::idle:
          state = phase::closed;
          break;
        case phase::connecting:
          shutdown();
          break;
        case phase::open:
          state = phase::closing;
          timer.expires_after(std::chrono::seconds(1));
          timer.async_wait([self = shared_from_this()](boost::beast::error_code ec) {
            if(!ec)
              self->shutdown();
          });
          {
            boost::beast::websocket::stream_base::timeout opt;
            ws.get_option(opt);
            opt.handshake_timeout = std::chrono::seconds(1);
            ws.set_option(opt);
          }
          ws.async_close(
              boost::beast::websocket::close_code::normal,
              [self = shared_from_this()](boost::beast::error_code) {
            self->shutdown();
          });
          break;
        case phase::closing:
        case phase::closed:
          break;
      }
    }

    void shutdown() noexcept
    {
      state = phase::closed;
      timer.cancel();
      resolver.cancel();
      boost::beast::get_lowest_layer(ws).close();
    }

    void emit(Nano::Signal<void()> websocket_simple_header_client::* sig)
    {
      if(owner)
        (owner->*sig)();
    }

    void fail()
    {
      shutdown();
      emit(&websocket_simple_header_client::on_fail);
    }

    void on_resolve(
        boost::beast::error_code ec,
        boost::asio::ip::tcp::resolver::results_type results)
    {
      if(state != phase::connecting)
        return;
      if(ec)
        return fail();
      boost::beast::get_lowest_layer(ws).async_connect(
          results, [self = shared_from_this()](
                       boost::beast::error_code ec,
                       const boost::asio::ip::tcp::resolver::endpoint_type&) {
        self->on_connect(ec);
      });
    }

    void on_connect(boost::beast::error_code ec)
    {
      if(state != phase::connecting)
        return;
      if(ec)
        return fail();
      boost::beast::get_lowest_layer(ws).expires_never();
      ws.async_handshake(
          host, path, [self = shared_from_this()](boost::beast::error_code ec) {
        self->on_handshake(ec);
      });
    }

    void on_handshake(boost::beast::error_code ec)
    {
      if(state != phase::connecting)
        return;
      if(ec)
        return fail();
      state = phase::open;
      do_read();
      emit(&websocket_simple_header_client::on_open);
    }

    void do_read()
    {
      ws.async_read(
          buffer, [self = shared_from_this()](boost::beast::error_code ec, std::size_t) {
        if(ec)
        {
          const bool was_open = self->state == phase::open;
          self->shutdown();
          if(was_open)
            self->emit(&websocket_simple_header_client::on_close);
          return;
        }
        self->buffer.clear();
        if(self->state == phase::open || self->state == phase::closing)
          self->do_read();
      });
    }

    boost::asio::ip::tcp::resolver resolver;
    boost::beast::websocket::stream<boost::beast::tcp_stream> ws;
    boost::asio::steady_timer timer;
    boost::beast::flat_buffer buffer;
    std::string host;
    std::string path;
    websocket_simple_header_client* owner{};
    phase state{phase::idle};
  };

  std::shared_ptr<impl> m_impl;
};

}
