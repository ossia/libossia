#pragma once
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/mutex.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/sockets/configuration.hpp>
#include <ossia/network/sockets/websocket_client_interface.hpp>
#include <ossia/network/sockets/websocket_factory.hpp>
#include <ossia/network/sockets/websocket_server_beast.hpp>
#include <ossia/network/sockets/writers.hpp>

#include <mutex>

namespace ossia::net
{

/// Duck-typed simple websocket client for use with osc_generic_client_protocol.
/// Replaces websocket_simple_client (wspp-based) with beast-based implementation.
struct websocket_simple_client_beast
{
  websocket_simple_client_beast(
      const ws_client_configuration& conf, boost::asio::io_context& ctx)
      : m_context{ctx}
      , m_host{conf.url}
  {
  }

  void connect() { }

  template <typename F>
  void receive(F onMessage)
  {
    m_client = make_websocket_client(
        m_context,
        [handler = std::move(onMessage), receiving = m_receiving.watch()](
            const ws_connection_handle&, ws_opcode, std::string& data) {
      auto lock = receive_guard::hold(receiving);
      if(!lock)
        return;
      handler((const unsigned char*)data.data(), data.size());
    });
    m_client->on_open.connect<&websocket_simple_client_beast::forward_open>(*this);
    m_client->on_close.connect<&websocket_simple_client_beast::forward_close>(*this);
    m_client->on_fail.connect<&websocket_simple_client_beast::forward_fail>(*this);

    m_client->connect(m_host);
  }

  void stop_receiving() { m_receiving.stop(); }

  template <typename F>
  void with_receive_lock(F&& f)
  {
    m_receiving.with_lock(std::forward<F>(f));
  }

  void write(const char* data, std::size_t sz)
  {
    if(m_client)
      m_client->send_binary_message(std::string_view{data, sz});
  }

  void close()
  {
    if(m_client)
      m_client->stop();
  }

  bool connected() const { return m_client && m_client->connected(); }

  Nano::Signal<void()> on_open;
  Nano::Signal<void()> on_close;
  Nano::Signal<void()> on_fail;

  void forward_open() { on_open(); }
  void forward_close() { on_close(); }
  void forward_fail() { on_fail(); }

  boost::asio::io_context& m_context;
  std::string m_host;
  std::unique_ptr<websocket_client_interface> m_client;
  receive_guard m_receiving;
};

/// Duck-typed simple websocket server for use with osc_generic_server_protocol.
/// Replaces websocket_simple_server (wspp-based) with beast-based implementation.
struct websocket_simple_server_beast
{
  websocket_simple_server_beast(
      const ws_server_configuration& conf, ossia::net::network_context_ptr ctx)
      : m_server{std::move(ctx)}
      , m_port{conf.port}
  {
    m_server.set_serve_http(false);
    m_server.set_open_handler([this](ws_connection_handle hdl) {
      ossia::lock_t lock{m_listeners_mutex};
      m_listeners.push_back(hdl.lock());
    });
    m_server.set_close_handler([this](ws_connection_handle hdl) {
      ossia::lock_t lock{m_listeners_mutex};
      ossia::remove_erase(m_listeners, hdl.lock());
    });
  }

  template <typename F>
  void listen(F onMessage)
  {
    m_server.set_message_handler(
        [handler = std::move(onMessage), receiving = m_receiving.watch()](
            const ws_connection_handle&, ws_opcode, const std::string& data) {
      auto lock = receive_guard::hold(receiving);
      if(lock)
        handler((const unsigned char*)data.data(), data.size());
      return server_reply{};
    });

    m_server.listen(m_port);
  }

  void stop_receiving() { m_receiving.stop(); }

  template <typename F>
  void with_receive_lock(F&& f)
  {
    m_receiving.with_lock(std::forward<F>(f));
  }

  void write(const char* data, std::size_t sz)
  {
    std::string_view dat{data, sz};
    // The listener list is mutated by the open/close handlers on the io
    // thread; this runs on the producer thread, so guard the iteration.
    ossia::lock_t lock{m_listeners_mutex};
    for(auto& listener : m_listeners)
      m_server.send_binary_message(listener, dat);
  }

  ~websocket_simple_server_beast() { m_server.stop(); }

  void close() { m_server.stop(); }

  websocket_server_beast m_server;
  ossia::mutex_t m_listeners_mutex;
  std::vector<std::shared_ptr<void>> m_listeners TS_GUARDED_BY(m_listeners_mutex);
  int m_port{};
  receive_guard m_receiving;
};

}
