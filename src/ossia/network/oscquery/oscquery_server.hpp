#pragma once
#include <ossia/detail/lockfree_queue.hpp>
#include <ossia/detail/thread.hpp>
#include <ossia/detail/mutex.hpp>
#include <ossia/network/base/listening.hpp>
#include <ossia/network/base/protocol.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/sockets/websocket_reply.hpp>
#include <ossia/network/zeroconf/zeroconf.hpp>

#include <ossia/detail/hash_map.hpp>

#include <nano_signal_slot.hpp>

#include <atomic>
namespace osc
{
template <typename T>
class sender;
class receiver;
}
namespace oscpack
{
class ReceivedMessage;
class IpEndpointName;
}
namespace ossia
{
namespace net
{
class websocket_server_interface;
}
namespace oscquery
{
struct oscquery_client;
using clients = std::vector<std::unique_ptr<oscquery_client>>;
//! Implementation of an oscquery server.
class OSSIA_EXPORT oscquery_server_protocol final : public ossia::net::protocol_base
{
  friend class query_answerer;
  friend class get_query_answerer;
  friend struct json_query_answerer;

public:
  using connection_handler = std::weak_ptr<void>;
  oscquery_server_protocol(uint16_t osc_port = 1234, uint16_t ws_port = 5678);
  ~oscquery_server_protocol() override;

  bool pull(net::parameter_base&) override;
  std::future<void> pull_async(net::parameter_base&) override;
  void request(net::parameter_base&) override;
  bool push(const net::parameter_base&, const ossia::value& v) override;
  bool push_raw(const ossia::net::full_parameter_data& parameter_base) override;
  bool push_bundle(const std::vector<const ossia::net::parameter_base*>&) override;
  bool push_raw_bundle(const std::vector<ossia::net::full_parameter_data>&) override;
  bool echo_incoming_message(
      const ossia::net::message_origin_identifier&, const ossia::net::parameter_base&,
      const ossia::value& v) override;
  bool observe(net::parameter_base&, bool) override;
  bool observe_quietly(net::parameter_base&, bool) override;
  bool update(net::node_base& b) override;
  void run_commands();
  void set_device(net::device_base& dev) override;
  void stop() override;
  ossia::net::device_base& get_device() const { return *m_device; }

  int get_osc_port() const { return m_oscPort; }

  int get_ws_port() const { return m_wsPort; }

  template <typename F>
  void for_each_client(F&& f) const
      noexcept(noexcept(f(std::declval<const oscquery_client&>())))
  {
    ossia::lock_t lck{m_clientsMutex};
    for(auto& clt : m_clients)
    {
      f(*clt);
    }
  }

  Nano::Signal<void(const std::string&)> onClientConnected;
  Nano::Signal<void(const std::string&)> onClientDisconnected;

  /**
   * @brief Whether the server applies the ACCESS of its parameters to what
   * clients do, as the OSCQuery proposal says.
   *
   * With this on, what a client writes to a read-only parameter (by OSC, over
   * UDP or WebSocket, or by JSON) is ignored, and the VALUE of a write-only
   * parameter is not served to an attribute query. For a host whose
   * parameters have an access mode its clients must keep to (a server
   * exposing measurements that clients must not overwrite). Off by default:
   * clients write and read every parameter, as before.
   */
  void set_apply_access(bool b) noexcept { m_applyAccess = b; }
  bool get_apply_access() const noexcept { return m_applyAccess; }

  /**
   * @brief Whether a client gets only the values of the addresses it sent
   * LISTEN for, as the OSCQuery proposal says.
   *
   * With this on, the server sends a client the values (its own changes and
   * the echoes of other clients' writes) of the addresses that client
   * sent LISTEN for, and stops at IGNORE; a client that never sent LISTEN
   * gets no value. For a host with a large tree whose clients each follow a
   * few of its parameters. Off by default: every client gets every value, as
   * before.
   */
  void set_listen_filter(bool b) noexcept { m_listenFilter = b; }
  bool get_listen_filter() const noexcept { return m_listenFilter; }

  void disable_zeroconf();
  void set_zeroconf_servers(
      net::zeroconf_server oscquery_server, net::zeroconf_server osc_server);

private:
  // List of connected clients
  oscquery_client* find_client(const connection_handler& hdl);

  void add_node(std::string_view path, const string_map<std::string>& parameters);
  void remove_node(std::string_view path, const std::string& node);
  void rename_node(std::string_view node, const std::string& new_name);

  // OSC callback
  void on_OSCMessage(const oscpack::ReceivedMessage& m, oscpack::IpEndpointName ip);

  // Websocket callbacks
  void on_connectionOpen(const connection_handler& hdl);
  void on_connectionClosed(const connection_handler& hdl);

  // Local device callback
  void on_nodeCreated(const ossia::net::node_base&);
  void on_nodeRemoved(const ossia::net::node_base&);
  void on_parameterChanged(const ossia::net::parameter_base&);
  void on_attributeChanged(const ossia::net::node_base&, std::string_view attr);
  void on_nodeRenamed(const ossia::net::node_base& n, std::string oldname);

  template <typename T>
  bool push_impl(const T& addr, const ossia::value& v);

  void update_zeroconf();
  // Exceptions here will be catched by the server
  // which will set appropriate error codes.
  ossia::net::server_reply
  on_WSrequest(const connection_handler& hdl, const std::string& message);
  ossia::net::server_reply
  on_BinaryWSrequest(const connection_handler& hdl, const std::string& message);

  std::unique_ptr<osc::receiver> m_oscServer;
  std::unique_ptr<ossia::net::websocket_server_interface> m_websocketServer;

  net::zeroconf_server m_zeroconfServerWS;
  net::zeroconf_server m_zeroconfServerOSC;

  // Listening status of the local software
  net::listened_parameters m_listening;

  // The clients connected to this server
  clients m_clients TS_GUARDED_BY(m_clientsMutex);

  ossia::net::device_base* m_device{};

  // Where the websocket server lives
  ossia::thread m_serverThread;

  // To lock m_clients
  mutable mutex_t m_clientsMutex;

  // The local ports
  uint16_t m_oscPort{};
  uint16_t m_wsPort{};
  bool m_wsListens{};

  bool m_echo{};
  bool m_disableZeroconf{};
  std::atomic_bool m_applyAccess{};
  std::atomic_bool m_listenFilter{};

  // TODO could we make an intermediate base class for oscquery_{server,mirror}
  // that hold that function queue and other shared members/methods ?

  // function queue to hold ws callback
  // and avoid tree to be modified on another thread
  ossia::spsc_queue<std::function<void()>> m_functionQueue;
};
}

class OSSIA_EXPORT oscquery_device
{
public:
  oscquery_device(
      uint16_t osc_port = 1234, uint16_t ws_port = 5678, std::string name = "oscquery");

  ~oscquery_device();

  ossia::net::generic_device device;
  ossia::oscquery::oscquery_server_protocol& protocol;
};
}
