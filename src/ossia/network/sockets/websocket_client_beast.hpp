#pragma once
#include <ossia/detail/logger.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/sockets/websocket_client_interface.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/strand.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>

namespace ossia::net
{

/// Beast-based WebSocket client implementing websocket_client_interface.
///
/// The connection lives in a session shared with its pending asio operations,
/// which all run on one strand. on_open, on_close, on_fail and the message
/// handler are not called once stop() or the destructor has returned, nor
/// once stop_without_waiting() returned true; after it returned false, only a
/// handler already running may still finish.
/// stop() is final: a stopped client does not connect again.
class OSSIA_EXPORT websocket_client_beast final : public websocket_client_interface
{
public:
  static constexpr std::size_t default_read_message_max = 32'000'000;
  static constexpr std::chrono::milliseconds default_connect_timeout{30'000};
  static constexpr std::chrono::milliseconds default_close_timeout{1'000};
  static constexpr std::chrono::milliseconds default_ping_interval{5'000};
  static constexpr std::chrono::milliseconds default_idle_timeout{15'000};
  static constexpr std::chrono::milliseconds min_ping_interval{10};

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
  bool stop_without_waiting() override;
  bool connected() const override;

  void send_message(const std::string& request) override;
  void send_message(const rapidjson::StringBuffer& request) override;
  void send_binary_message(std::string_view request) override;

  /// Bound on resolving, connecting and the opening handshake. Before connect().
  void set_connect_timeout(std::chrono::milliseconds t) noexcept;

  /// The client pings the server at this interval. Above 0 and below the idle
  /// timeout, or half the idle timeout is used; at least min_ping_interval.
  /// Before connect().
  void set_ping_interval(std::chrono::milliseconds t) noexcept;

  /// With nothing at all from the server for this long, any frame or part of
  /// one counting, the connection closes. 0: never, and no pings. Before
  /// connect().
  void set_idle_timeout(std::chrono::milliseconds t) noexcept;

  /// Largest message accepted from the server. Before connect().
  void set_read_message_max(std::size_t bytes) noexcept;

  /// Try the host's IPv4 addresses first. Before connect().
  void set_prefer_ipv4(bool) noexcept;

  struct session;

private:
  std::unique_ptr<boost::asio::io_context> m_owned_context;
  boost::asio::io_context& m_context;
  std::shared_ptr<session> m_session;
};

}
