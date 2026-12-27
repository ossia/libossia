#pragma once
#include <ossia/network/sockets/websocket_client_interface.hpp>

#include <boost/asio/io_context.hpp>

#include <functional>
#include <memory>
#include <string>

namespace ossia::net
{

/// Socket.IO v5 client, over the WebSocket transport of Engine.IO v4, in the
/// default namespace.
///
/// send_message emits the event "message" with the text as its argument;
/// send_binary_message emits it with the bytes as a binary attachment. The
/// message handler gets the first argument of each "message" event: a string
/// as text, other JSON serialized as text, an attachment as binary. Of the
/// other events it gets the JSON array of the event, as text. An event that
/// asks for an acknowledgement is acknowledged without arguments.
///
/// on_open comes once the namespace is joined, on_fail when the connection
/// or the joining does not succeed, on_close when an open connection ends,
/// including when the server sends no ping for pingInterval + pingTimeout.
/// Like websocket_client_beast, no handler is called once stop() or the
/// destructor returned, and a client connects once. A handler may destroy
/// the client.
///
/// A binary packet has at most 256 attachments, of at most 32 MB together:
/// a server that sends more is disconnected.
class OSSIA_EXPORT socketio_client final : public websocket_client_interface
{
public:
  explicit socketio_client(boost::asio::io_context& ctx);
  socketio_client(boost::asio::io_context& ctx, ws_client_message_handler handler);
  ~socketio_client() override;

  /// ws://host:port, http://host:port, or with a path for a server that is
  /// not at /socket.io/
  void connect(const std::string& uri) override;
  void connect_and_run(const std::string& uri) override;
  void stop() override;
  bool stop_without_waiting() override;
  bool connected() const override;

  void send_message(const std::string& request) override;
  void send_message(const rapidjson::StringBuffer& request) override;
  void send_binary_message(std::string_view request) override;

  /// Emits event with the arguments of a JSON array, such as [1,"a"]. False
  /// when not connected, or when json_arguments is not an array.
  bool emit(std::string_view event, std::string_view json_arguments);

  /// The same, and on_reply gets the JSON array of the acknowledgement of the
  /// server. It is not called when the connection ends first, nor once stop()
  /// or the destructor returned.
  bool request(
      std::string_view event, std::string_view json_arguments,
      std::function<void(std::string&)> on_reply);

  static std::string engineio_uri(const std::string& uri);

  struct impl;

private:
  std::shared_ptr<impl> m_impl;
};

}
