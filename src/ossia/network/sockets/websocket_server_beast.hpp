#pragma once
#include <ossia/detail/logger.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/sockets/websocket_server_interface.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/strand.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>

namespace ossia::net
{
struct websocket_server_limits
{
  //! From the TCP connection to a complete HTTP request
  std::chrono::milliseconds http_request_timeout{5000};
  //! For the system to take each 64 KiB part of an HTTP reply. A client
  //! that reads slowly but steadily can still reach it while the system
  //! buffers of the connection drain
  std::chrono::milliseconds http_response_timeout{30000};
  //! WebSocket opening handshake
  std::chrono::milliseconds ws_handshake_timeout{5000};
  //! Without anything from the client, a pong included; a ping is sent after
  //! half of it. 0: never (see ws_ping_interval).
  std::chrono::milliseconds ws_idle_timeout{300000};
  //! Without an idle timeout, the server still pings each client at this
  //! interval, and disconnects nobody for not answering: routers and wireless
  //! links keep the connection, and TCP ends one whose peer is gone.
  //! 0: no pings.
  std::chrono::milliseconds ws_ping_interval{30000};
  //! For the peer to answer a close frame, or to close after an HTTP reply
  std::chrono::milliseconds close_timeout{1000};
  //! Largest incoming WebSocket message
  std::size_t read_message_max{32000000};
  //! Outgoing bytes of a client not yet written, message being written and
  //! handler replies included. A message that would go past it disconnects
  //! the client as too slow, unless nothing else is pending: a single
  //! message larger than this is sent.
  std::size_t write_queue_max{32 * 1024 * 1024};
};

namespace detail
{
struct beast_server_state;
struct beast_listener;
}

/// Beast-based WebSocket + HTTP server implementing websocket_server_interface.
///
/// After stop() returns, no handler runs, every connection is being closed
/// and nothing refers to this object: it can be destroyed while its context
/// keeps running.
class OSSIA_EXPORT websocket_server_beast final : public websocket_server_interface
{
public:
  explicit websocket_server_beast(ossia::net::network_context_ptr ctx);
  ~websocket_server_beast() override;

  //! Before listen()
  void set_limits(const websocket_server_limits& l);
  const websocket_server_limits& limits() const noexcept;

  //! Before listen(); when false, an HTTP request that is not a WebSocket
  //! upgrade gets 426 and does not reach the message handler
  void set_serve_http(bool b);

  //! Throws ossia::connection_error if the port cannot be listened on
  void listen(uint16_t port) override;
  uint16_t local_port() const noexcept override;
  void run() override;
  void stop() override;
  void stop_without_waiting() override;
  void wait_idle() override;
  void close(ws_connection_handle hdl) override;

  void set_open_handler(ws_open_handler h) override;
  void set_close_handler(ws_close_handler h) override;
  void set_pong_handler(ws_pong_handler h) override;
  bool ping(
      const ws_connection_handle& hdl, std::string_view payload,
      std::chrono::milliseconds answer_within) override;
  void set_message_handler(ws_server_message_handler h) override;

  std::string get_remote_ip(const ws_connection_handle& hdl) override;
  std::string get_remote_endpoint(const ws_connection_handle& hdl) override;
  std::string get_local_ip(const ws_connection_handle& hdl) override;

  void send_message(ws_connection_handle hdl, const std::string& message) override;
  void send_message(ws_connection_handle hdl, const server_reply& message) override;
  void
  send_message(ws_connection_handle hdl, const rapidjson::StringBuffer& message) override;
  void send_binary_message(ws_connection_handle hdl, std::string_view message) override;

private:
  void send(const ws_connection_handle& hdl, bool text, std::string_view message);

  ossia::net::network_context_ptr m_context;
  std::shared_ptr<detail::beast_server_state> m_state;
  std::shared_ptr<detail::beast_listener> m_listener;
};

}
