#pragma once
#include <ossia/detail/mutex.hpp>
#include <ossia/detail/string_map.hpp>
#include <ossia/network/common/network_logger.hpp>
#include <ossia/network/osc/detail/sender.hpp>
#include <ossia/network/oscquery/detail/outbound_visitor.hpp>
#include <ossia/network/oscquery/detail/stream_queue.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/network/sockets/websocket_common.hpp>
#include <ossia/network/sockets/websocket_server_interface.hpp>

#include <boost/asio/ip/address.hpp>


namespace osc
{
template <typename T>
class sender;
}
namespace ossia
{
namespace net
{
class parameter_base;
}
namespace oscquery
{
struct oscquery_client
{
  ossia::net::ws_connection_handle connection;
  mutex_t listeningMutex;
  string_map<ossia::net::parameter_base*> listening TS_GUARDED_BY(listeningMutex);

  std::string client_ip;
  std::unique_ptr<osc::sender<oscquery::osc_outbound_visitor>> sender;
  int remote_sender_port{};

  //! Guarded by the server's m_clientsMutex. Values go over UDP once the
  //! client has answered the ping sent behind what its WebSocket held when it
  //! started streaming, with no value sent over the WebSocket since that ping.
  //! Until then they wait in `pending`, and go over UDP, in order, at the
  //! pong; when they cannot wait there, they go over the WebSocket and the
  //! next pong starts again.
  bool osc_ready{};
  bool ws_since_ping{};
  uint32_t stream_ping{};
  ossia::oscquery::stream_queue pending;

  //! The stream starts: values wait in `pending`
  bool starts_stream() const noexcept
  {
    return has_osc_sender() && !osc_ready && !ws_since_ping;
  }

  bool has_osc_sender() const noexcept { return bool(sender); }
  bool streams() const noexcept { return sender && osc_ready; }
  void write_osc(const char* data, std::size_t sz) { sender->socket().Send(data, sz); }

public:
  oscquery_client() = delete;
  oscquery_client(const oscquery_client& other) noexcept = delete;
  oscquery_client& operator=(const oscquery_client& other) noexcept = delete;
  oscquery_client(oscquery_client&& other) noexcept = delete;
  oscquery_client& operator=(oscquery_client&& other) noexcept = delete;

  explicit oscquery_client(ossia::net::ws_connection_handle h)
      : connection{std::move(h)}
  {
  }

  void start_listen(std::string path, ossia::net::parameter_base* addr)
  {
    if(addr)
    {
      std::lock_guard lck{listeningMutex};
      listening.insert(std::make_pair(std::move(path), addr));
    }
  }

  void stop_listen(const std::string& path)
  {
    std::lock_guard lck{listeningMutex};
    listening.erase(path);
  }

  bool operator==(const ossia::net::ws_connection_handle& h) const
  {
    return !connection.expired() && connection.lock() == h.lock();
  }

  void
  open_osc_sender(const ossia::oscquery::oscquery_server_protocol& proto, uint16_t port)
  {
    std::string host = client_ip;
    boost::system::error_code ec;
    if(auto addr = boost::asio::ip::make_address(client_ip, ec); !ec && addr.is_v6())
    {
      if(!addr.to_v6().is_loopback())
        return;
      host = "127.0.0.1";
    }
    sender = std::make_unique<osc::sender<oscquery::osc_outbound_visitor>>(
        proto.get_logger(), host, port);
  }
};
}
}
