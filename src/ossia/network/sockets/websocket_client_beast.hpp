#pragma once
#include <ossia/detail/logger.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/sockets/websocket_client_interface.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <string>
#include <utility>

namespace ossia::net
{

/// Beast-based WebSocket client implementing websocket_client_interface.
class OSSIA_EXPORT websocket_client_beast final : public websocket_client_interface
{
public:
  websocket_client_beast(boost::asio::io_context& ctx);

  /// Construct with a message handler callback.
  websocket_client_beast(
      boost::asio::io_context& ctx, ws_client_message_handler handler);

  /// Construct with own io_context and a message handler callback.
  /// The io_context is run internally by connect_and_run().
  explicit websocket_client_beast(ws_client_message_handler handler);

  ~websocket_client_beast() override;

  void connect(const std::string& uri) override;
  void connect_and_run(const std::string& uri) override;
  void stop() override;
  bool connected() const override;

  void send_message(const std::string& request) override;
  void send_message(const rapidjson::StringBuffer& request) override;
  void send_binary_message(std::string_view request) override;

  //! A server that goes without closing (its machine off, its cable out) is
  //! seen by its silence: the client pings it every ping interval, and
  //! closes the connection once nothing at all has come from it for the idle
  //! timeout. Any frame counts, not only the pong: a server at rest answers
  //! the pings, a busy one sends its values, and both are kept however long
  //! it lasts. Set them before connect().
  static constexpr std::chrono::milliseconds default_ping_interval{5000};
  static constexpr std::chrono::milliseconds default_idle_timeout{15000};
  void set_ping_interval(std::chrono::milliseconds t) noexcept { m_ping_interval = t; }
  void set_idle_timeout(std::chrono::milliseconds t) noexcept { m_idle_timeout = t; }

private:
  void do_resolve(const std::string& host, const std::string& port, const std::string& path);
  void on_resolve(
      boost::beast::error_code ec,
      boost::asio::ip::tcp::resolver::results_type results,
      std::string path);
  void on_connect(
      boost::beast::error_code ec,
      boost::asio::ip::tcp::resolver::results_type::endpoint_type ep,
      std::string path);
  void on_handshake(boost::beast::error_code ec);
  void do_read();
  void on_read(boost::beast::error_code ec, std::size_t bytes);

  // The pings and the silence of the server, on the stream strand
  void arm_keepalive();
  void on_keepalive(boost::beast::error_code ec);

  // Marshal a send onto the stream strand and serialize writes.
  void enqueue_write(bool text, std::string data);
  void do_write();
  void on_write(boost::beast::error_code ec, std::size_t bytes);

  std::unique_ptr<boost::asio::io_context> m_owned_context;
  boost::asio::io_context& m_context;
  boost::asio::ip::tcp::resolver m_resolver;
  std::unique_ptr<boost::beast::websocket::stream<boost::beast::tcp_stream>> m_ws;
  boost::beast::flat_buffer m_buffer;

  ws_client_message_handler m_on_message;
  std::string m_host;
  std::mutex m_mutex;
  std::atomic_bool m_open{false};
  std::atomic_bool m_connected{false};

  // Outbound queue, only touched on the stream strand. {is_text, payload}.
  std::deque<std::pair<bool, std::string>> m_write_queue;

  std::chrono::milliseconds m_ping_interval{default_ping_interval};
  std::chrono::milliseconds m_idle_timeout{default_idle_timeout};
  // Only touched on the stream strand, but for its cancellation in stop(),
  // made where the socket is closed. Declared after the stream: destroyed
  // before it.
  std::unique_ptr<boost::asio::steady_timer> m_keepalive;
  std::chrono::steady_clock::time_point m_last_received{}, m_next_ping{};
  bool m_ping_in_flight{};
};

}
