#pragma once

#include <ossia/detail/config.hpp>

#include <ossia/network/sockets/websocket_common.hpp>
#include <ossia/network/sockets/websocket_reply.hpp>

#include <rapidjson/fwd.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace ossia::net
{

/// Callback: (handle, opcode, payload) → reply
using ws_server_message_handler = std::function<
    server_reply(const ws_connection_handle&, ws_opcode, const std::string&)>;

using ws_open_handler = std::function<void(ws_connection_handle)>;
using ws_close_handler = std::function<void(ws_connection_handle)>;
//! The payload of a ping; answered is false once its time to be answered has
//! passed
using ws_pong_handler
    = std::function<void(const ws_connection_handle&, std::string_view, bool answered)>;

/// Abstract interface for a WebSocket + HTTP server.
///
/// Both plain beast and Socket.IO server implementations
/// derive from this interface.
class OSSIA_EXPORT websocket_server_interface
{
public:
  using connection_handler = ws_connection_handle;

  virtual ~websocket_server_interface();

  //! Throws if the port cannot be listened on
  virtual void listen(uint16_t port) = 0;
  //! The port listened on, once listen() returned; 0 if unknown
  virtual uint16_t local_port() const noexcept;
  virtual void run() = 0;
  //! Once it returns no handler runs on another thread and every connection is
  //! being closed
  virtual void stop() = 0;
  //! Every connection is being closed and no handler starts, but one may still
  //! run on another thread: wait_idle() waits for it
  virtual void stop_without_waiting() { stop(); }
  virtual void wait_idle() { }
  virtual void close(ws_connection_handle hdl) = 0;

  virtual void set_open_handler(ws_open_handler) = 0;
  virtual void set_close_handler(ws_close_handler) = 0;
  //! Called with the payload of each pong a client sends, and once for a ping
  //! not answered in time
  virtual void set_pong_handler(ws_pong_handler);

  //! Sends a ping behind what was sent to that connection before; false if
  //! it is not sent. The payload is at most 125 bytes. Without a pong carrying
  //! it within answer_within, the pong handler is called with answered false;
  //! a later ping of the connection replaces that deadline.
  virtual bool ping(
      const ws_connection_handle& hdl, std::string_view payload,
      std::chrono::milliseconds answer_within);

  /// The message handler is called for both WebSocket messages and HTTP requests.
  /// For HTTP requests, the opcode is ws_opcode::text and the payload is the URI.
  /// The returned server_reply is sent back to the client.
  virtual void set_message_handler(ws_server_message_handler) = 0;

  /// Get the remote IP address of a client (e.g. "192.168.1.10"), IPv4
  /// clients of a dual-stack socket included.
  virtual std::string get_remote_ip(const ws_connection_handle& hdl) = 0;

  /// Get the remote endpoint string (e.g. "192.168.1.10:54321", "[::1]:54321").
  /// Also valid in the close handler.
  virtual std::string get_remote_endpoint(const ws_connection_handle& hdl) = 0;

  /// Get the local IP address as seen by a connected client.
  virtual std::string get_local_ip(const ws_connection_handle& hdl) = 0;

  virtual void send_message(ws_connection_handle hdl, const std::string& message) = 0;
  virtual void
  send_message(ws_connection_handle hdl, const server_reply& message) = 0;
  virtual void
  send_message(ws_connection_handle hdl, const rapidjson::StringBuffer& message) = 0;
  virtual void
  send_binary_message(ws_connection_handle hdl, std::string_view message) = 0;
};

}
