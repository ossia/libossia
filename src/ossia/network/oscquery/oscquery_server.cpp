// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include "oscquery_server.hpp"

#include <ossia/detail/algorithms.hpp>
#include <ossia/network/context_functions.hpp>
#include <ossia/detail/mutex.hpp>
#include <ossia/detail/string_map.hpp>
#include <ossia/detail/thread.hpp>
#include <ossia/network/base/osc_address.hpp>
#include <ossia/network/common/network_logger.hpp>
#include <ossia/network/common/node_visitor.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_node.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/osc/detail/osc.hpp>
#include <ossia/network/osc/detail/osc_receive.hpp>
#include <ossia/network/osc/detail/receiver.hpp>
#include <ossia/network/osc/detail/sender.hpp>
#include <ossia/network/oscquery/detail/get_query_parser.hpp>
#include <ossia/network/oscquery/detail/json_query_parser.hpp>
#include <ossia/network/oscquery/detail/json_writer.hpp>
#include <ossia/network/oscquery/detail/osc_writer.hpp>
#include <ossia/network/oscquery/detail/outbound_visitor.hpp>
#include <ossia/network/oscquery/detail/query_parser.hpp>
#include <ossia/network/sockets/websocket_server_beast.hpp>

#include <boost/asio/ip/address.hpp>
namespace ossia
{
namespace oscquery
{

// Whether the address a client connected from is this IPv4 address of a datagram
static bool same_address(const std::string& client_ip, unsigned long address)
{
  boost::system::error_code ec;
  auto ip = boost::asio::ip::make_address(client_ip, ec);
  if(ec)
    return false;
  if(ip.is_v6() && ip.to_v6().is_v4_mapped())
    ip = boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, ip.to_v6());
  return ip.is_v4() && ip.to_v4().to_uint() == address;
}

static uintptr_t
client_identifier(const clients& clts, const oscpack::IpEndpointName& ip)
{
  for(const auto& client_p : clts)
  {
    auto& c = *client_p;
    if(c.remote_sender_port == ip.port && same_address(c.client_ip, ip.address))
    {
      return (uintptr_t)c.connection.lock().get();
    }
  }
  return {};
}

static bool
is_same(const oscquery_client& clt, const ossia::net::message_origin_identifier& id)
{
  return (uintptr_t)clt.connection.lock().get() == id.identifier;
}

oscquery_server_protocol::oscquery_server_protocol(uint16_t osc_port, uint16_t ws_port)
    : protocol_base{flags{SupportsMultiplex}}
    , m_oscServer{std::make_unique<osc::receiver>(
          osc_port,
          [this](const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName& ip) {
  this->on_OSCMessage(m, ip);
          })}
, m_websocketServer{std::make_unique<ossia::net::websocket_server_beast>(ossia::net::create_network_context())}
, m_oscPort{(uint16_t)m_oscServer->port()}
, m_wsPort{ws_port}
{
  m_clients.reserve(2);
  m_websocketServer->set_open_handler(
      [&](ossia::net::ws_connection_handle hdl) { on_connectionOpen(hdl); });
  m_websocketServer->set_close_handler(
      [&](ossia::net::ws_connection_handle hdl) { on_connectionClosed(hdl); });
  m_websocketServer->set_pong_handler(
      [this](
          const ossia::net::ws_connection_handle& hdl, std::string_view payload,
          bool answered) {
    ossia::oscquery::json_query_answerer::on_pong(*this, hdl, payload, answered);
  });
  m_websocketServer->set_message_handler(
      [&](const ossia::net::ws_connection_handle& hdl, ossia::net::ws_opcode op,
          const std::string& str) {
    switch(op)
    {
      case ossia::net::ws_opcode::text: {
        auto res = on_WSrequest(hdl, str);

        if(!res.data.empty() && res.type != ossia::net::server_reply::data_type::binary
           && m_logger.outbound_logger)
          m_logger.outbound_logger->info("OSCQuery WS Out: {}", res.data);

        return res;
      }
      case ossia::net::ws_opcode::binary: {
        return on_BinaryWSrequest(hdl, str);
      }
      default:
        return ossia::net::server_reply{};
    }
  });
}

oscquery_server_protocol::~oscquery_server_protocol()
{
  if(m_device)
  {
    auto& dev = *m_device;
    dev.on_node_created.disconnect<&oscquery_server_protocol::on_nodeCreated>(this);
    dev.on_node_removing.disconnect<&oscquery_server_protocol::on_nodeRemoved>(this);
    dev.on_parameter_created.disconnect<&oscquery_server_protocol::on_parameterChanged>(
        this);
    dev.on_parameter_removing.disconnect<&oscquery_server_protocol::on_parameterChanged>(
        this);
    dev.on_attribute_modified.disconnect<&oscquery_server_protocol::on_attributeChanged>(
        this);
    dev.on_node_renamed.disconnect<&oscquery_server_protocol::on_nodeRenamed>(this);
  }
  stop();
}

bool oscquery_server_protocol::pull(net::parameter_base&)
{
  //! The server cannot pull because it can have multiple clients.
  return false;
}

std::future<void> oscquery_server_protocol::pull_async(net::parameter_base&)
{
  // Do nothing
  return {};
}

void oscquery_server_protocol::request(net::parameter_base&)
{
  // Do nothing
}

namespace
{
//! With the clients locked: the value waits for the stream of a client that
//! starts it, if it can
template <typename Addr>
bool queue_for_stream(
    oscquery_client& client, const Addr& addr, const ossia::value& val) noexcept
{
  if(!client.starts_stream())
    return false;
  const auto n = osc_writer::write_message(client.pending.next_slot(), addr, val);
  if(n == 0)
    return false;
  return client.pending.commit(n);
}
}

template <typename T>
bool oscquery_server_protocol::push_impl(const T& addr, const ossia::value& v)
{
  auto val = bound_value(addr, v);
  if(val.valid())
  {
    record_sent(ossia::net::osc_address(addr), val);
    // Push to all clients
    auto critical = addr.get_critical();
    std::string ws_message;
    if(!critical)
    {
      lock_t lock(m_clientsMutex);
      for(auto& client_p : m_clients)
      {
        auto& client = *client_p;
        if(client.streams())
        {
          if(m_logger.outbound_logger)
          {
            m_logger.outbound_logger->info(
                "Out: {} {}", ossia::net::osc_address(addr), val);
          }
          ossia::oscquery::osc_writer::send_message(addr, val, client.sender->socket());
        }
        else
        {
          if(m_logger.outbound_logger)
          {
            m_logger.outbound_logger->info(
                "Out: {} {}", ossia::net::osc_address(addr), val);
          }
          if(!queue_for_stream(client, addr, val))
          {
            json_query_answerer::pending_to_websocket(*this, client);
            client.ws_since_ping = true;
            if(ws_message.empty())
              ws_message = osc_writer::to_message(addr, val);
            m_websocketServer->send_binary_message(client.connection, ws_message);
          }
        }
      }
    }
    else
    {
      lock_t lock(m_clientsMutex);
      for(auto& client_p : m_clients)
      {
        auto& client = *client_p;
        if(m_logger.outbound_logger)
        {
          m_logger.outbound_logger->info(
              "Out: {} {}", ossia::net::osc_address(addr), val);
        }
        // A value of the same parameter that waits must not come after it
        json_query_answerer::pending_to_websocket(*this, client);
        if(ws_message.empty())
          ws_message = osc_writer::to_message(addr, val);
        m_websocketServer->send_binary_message(client.connection, ws_message);
      }
    }

    return true;
  }
  return false;
}

bool oscquery_server_protocol::push(
    const net::parameter_base& addr, const ossia::value& v)
{
  return push_impl(addr, v);
}

bool oscquery_server_protocol::push_raw(const net::full_parameter_data& addr)
{
  return push_impl(addr, addr.value());
}

bool oscquery_server_protocol::push_bundle(
    const std::vector<const ossia::net::parameter_base*>& addresses)
{
  // TODO
  /*
  json_bundle_builder b;
  for(auto a : addresses)
  {
    const ossia::net::parameter_base& addr = *a;
    ossia::value val = net::filter_value(addr);
    if (val.valid())
    {
      b.add_message(addr, val);
    }
  }

  const auto str = b.finish();

  {
    lock_t lock(m_clientsMutex);
    for (auto& client : m_clients)
    {
      m_websocketServer->send_message(client.connection, str);
    }
  }
  */
  return true;
}

bool oscquery_server_protocol::push_raw_bundle(
    const std::vector<ossia::net::full_parameter_data>& addresses)
{
  // TODO
  /*
  json_bundle_builder b;
  for(const auto& addr : addresses)
  {
    ossia::value val = net::filter_value(addr);
    if (val.valid())
    {
      b.add_message(addr, val);
    }
  }

  const auto str = b.finish();

  {
    lock_t lock(m_clientsMutex);
    for (auto& client : m_clients)
    {
      m_websocketServer->send_message(client.connection, str);
    }
  }
  */
  return true;
}

bool oscquery_server_protocol::echo_incoming_message(
    const net::message_origin_identifier& id, const net::parameter_base& addr,
    const ossia::value& val)
{
  bool not_this_protocol = &id.protocol != this;
  record_sent(addr.get_node().osc_address(), val, not_this_protocol ? 0 : id.identifier);
  // we know that the value is valid
  // Push to all clients except ours
  auto critical = addr.get_critical();
  if(!critical)
  {
    lock_t lock(m_clientsMutex);
    // No need to echo if we just have one client, the most common case
    for(auto& client_p : m_clients)
    {
      auto& client = *client_p;
      if(not_this_protocol || !is_same(client, id))
      {
        if(client.streams())
        {
          if(m_logger.outbound_logger)
          {
            m_logger.outbound_logger->info(
                "Out: {} {}", addr.get_node().osc_address(), val);
          }
          ossia::oscquery::osc_writer::send_message(addr, val, client.sender->socket());
        }
        else
        {
          if(m_logger.outbound_logger)
          {
            m_logger.outbound_logger->info(
                "Out: {} {}", addr.get_node().osc_address(), val);
          }
          if(!queue_for_stream(client, addr, val))
          {
            json_query_answerer::pending_to_websocket(*this, client);
            client.ws_since_ping = true;
            m_websocketServer->send_binary_message(
                client.connection, osc_writer::to_message(addr, val));
          }
        }
      }
    }
  }
  else
  {
    lock_t lock(m_clientsMutex);
    for(auto& client_p : m_clients)
    {
      auto& client = *client_p;
      if(not_this_protocol || !is_same(client, id))
      {

        if(m_logger.outbound_logger)
        {
          m_logger.outbound_logger->info(
              "Out: {} {}", addr.get_node().osc_address(), val);
        }
        json_query_answerer::pending_to_websocket(*this, client);
        m_websocketServer->send_binary_message(
            client.connection, osc_writer::to_message(addr, val));
      }
    }
  }

  return true;
}

bool oscquery_server_protocol::observe(net::parameter_base& address, bool enable)
{
  if(enable)
  {
    m_listening.insert(std::make_pair(address.get_node().osc_address(), &address));
  }
  else
  {
    m_listening.erase(address.get_node().osc_address());
  }

  return true;
}

bool oscquery_server_protocol::observe_quietly(net::parameter_base& addr, bool b)
{
  return observe(addr, b);
}

bool oscquery_server_protocol::update(net::node_base&)
{
  return false;
}

void oscquery_server_protocol::run_commands()
{
  bool ok = false;
  std::function<void()> cmd;
  do
  {
    ok = m_functionQueue.try_dequeue(cmd);
    if(ok && cmd)
      cmd();
  } while(ok);
}

void oscquery_server_protocol::set_device(net::device_base& dev)
{
  if(m_device)
  {
    auto& old = *m_device;
    old.on_node_created.disconnect<&oscquery_server_protocol::on_nodeCreated>(this);
    old.on_node_removing.disconnect<&oscquery_server_protocol::on_nodeRemoved>(this);
    old.on_parameter_created.disconnect<&oscquery_server_protocol::on_parameterChanged>(
        this);
    old.on_parameter_removing.disconnect<&oscquery_server_protocol::on_parameterChanged>(
        this);
    old.on_attribute_modified.disconnect<&oscquery_server_protocol::on_attributeChanged>(
        this);
    old.on_node_renamed.disconnect<&oscquery_server_protocol::on_nodeRenamed>(this);

    ossia::net::visit_parameters(
        old.get_root_node(),
        [&](ossia::net::node_base& n, ossia::net::parameter_base& p) {
      if(p.callback_count() > 0)
        observe(p, false);
        });
  }
  m_device = &dev;

  dev.on_node_created.connect<&oscquery_server_protocol::on_nodeCreated>(this);
  dev.on_node_removing.connect<&oscquery_server_protocol::on_nodeRemoved>(this);
  dev.on_parameter_created.connect<&oscquery_server_protocol::on_parameterChanged>(this);
  dev.on_parameter_removing.connect<&oscquery_server_protocol::on_parameterChanged>(
      this);
  dev.on_attribute_modified.connect<&oscquery_server_protocol::on_attributeChanged>(
      this);
  dev.on_node_renamed.connect<&oscquery_server_protocol::on_nodeRenamed>(this);

  ossia::net::visit_parameters(
      dev.get_root_node(), [&](ossia::net::node_base& n, ossia::net::parameter_base& p) {
        if(p.callback_count() > 0)
          observe(p, true);
      });

  // A server given another device listens, and runs, already
  if(!m_wsListens)
  {
    m_websocketServer->listen(m_wsPort);
    m_wsListens = true;
    if(auto port = m_websocketServer->local_port())
      m_wsPort = port;

    m_serverThread = ossia::thread{[&] {
      ossia::set_thread_name("ossia oscq srv");
      try
      {
        m_websocketServer->run();
      }
      catch(const std::exception& e)
      {
        ossia::logger().error("Error in websocket processing: {}", e.what());
      }
      catch(...)
      {
        ossia::logger().error("Error in websocket processing");
      }
    }};
    m_oscServer->run();
  }

  update_zeroconf();
}

void oscquery_server_protocol::stop()
{
  try
  {
    m_oscServer->stop();
  }
  catch(...)
  {
    logger().error("Error when stopping osc server");
  }

  try
  {
    // Closes every connection; no callback of ours runs afterwards
    m_websocketServer->stop();
  }
  catch(...)
  {
    logger().error("Error when stopping WS server");
  }

  {
    lock_t lock(m_clientsMutex);
    m_clients.clear();
  }

  if(m_serverThread.joinable())
    m_serverThread.join();
}

oscquery_client* oscquery_server_protocol::find_client(const connection_handler& hdl)
{
  lock_t lock(m_clientsMutex);

  auto it = ossia::find_if(m_clients, [&](auto& clt) { return *clt == hdl; });
  if(it != m_clients.end())
    return it->get();
  return nullptr;
}

using map_setter_fun = void (*)(
    const std::pair<const std::string, std::string>& str, ossia::net::parameter_data&);
template <typename Attr>
static auto make_setter_pair(Attr)
{
  return std::make_pair(
      detail::metadata<Attr>::key(),
      [](const std::pair<const std::string, std::string>& str,
         ossia::net::parameter_data& addr) {
    query_parser::parse(Attr{}, str.second, addr);
      });
}

using query_reader_map_type = string_view_map<map_setter_fun>;

static auto& querySetterMap()
{
  static const query_reader_map_type map{[] {
    query_reader_map_type attr_impl;
    using namespace ossia::net;

    // Remaining metadata
    ossia::for_each_tagged(detail::all_attributes{}, [&](auto attr) {
      using type = typename decltype(attr)::type;
      attr_impl.insert(make_setter_pair(type{}));
    });

    return attr_impl;
  }()};

  return map;
}

void oscquery_server_protocol::add_node(
    std::string_view parent_path, const string_map<std::string>& parameters)
{
  // /foo/bar/baz?ADD_NODE=tutu&VALUE="[hi]"
  net::parameter_data address;
  auto& map = querySetterMap();

  const auto& name_it = parameters.find(detail::add_node());
  if(name_it != parameters.end())
  {
    address.name = name_it->second;
  }

  for(const auto& e : parameters)
  {
    auto it = map.find(e.first);
    if(it != map.end())
    {
      it->second(e, address);
    }
    else
    {
      // TODO add as an extended attribute.
    }
  }

  m_functionQueue.enqueue(
      [this, parent_path_str = std::string(parent_path), addr = std::move(address)] {
    m_device->on_add_node_requested(parent_path_str, addr);
  });
}

void oscquery_server_protocol::remove_node(
    std::string_view path, const std::string& node)
{
  m_functionQueue.enqueue([this, path_str = std::string(path), node_cp = node] {
    m_device->on_remove_node_requested(path_str, node_cp);
  });
}

void oscquery_server_protocol::rename_node(
    std::string_view path, const std::string& new_name)
{
  m_functionQueue.enqueue([this, path_str = std::string(path), name = new_name] {
    m_device->on_rename_node_requested(path_str, name);
  });
}

void oscquery_server_protocol::on_OSCMessage(
    const oscpack::ReceivedMessage& m, oscpack::IpEndpointName ip)
{
  auto ident = [&] {
    std::lock_guard lck{m_clientsMutex};
    return client_identifier(m_clients, ip);
  }();
  on_osc_message_from(m, ident);
}

void oscquery_server_protocol::on_osc_message_from(
    const oscpack::ReceivedMessage& m, uintptr_t origin)
try
{
  auto id = ossia::net::message_origin_identifier{*this, origin};
  // Read before the value is applied: forwarding it to the other clients
  // replaces what was sent
  auto sent = origin ? sent_within_window(m.AddressPattern(), origin) : std::nullopt;
  ossia::net::on_input_message<true>(
      m.AddressPattern(), ossia::net::osc_client_message_applier{{id, m}, m_applyAccess},
      m_listening, *m_device, m_logger);
  if(sent)
    answer_crossing(m.AddressPattern(), origin, *sent);
}
catch(const std::exception& e)
{
  logger().error("oscquery_server_protocol::on_OSCMessage: {}", e.what());
}
catch(...)
{
  logger().error("oscquery_server_protocol::on_OSCMessage: error.");
}

void oscquery_server_protocol::record_sent(
    std::string address, const ossia::value& v, uintptr_t skipped)
{
  if(crossing_window().count() <= 0)
    return;
  std::lock_guard lock{m_sentMutex};
  m_sent.insert_or_assign(
      std::move(address), sent_value{std::chrono::steady_clock::now(), v, skipped});
}

std::optional<ossia::value>
oscquery_server_protocol::sent_within_window(std::string_view address, uintptr_t origin)
{
  const auto window = crossing_window();
  if(window.count() <= 0)
    return std::nullopt;
  std::lock_guard lock{m_sentMutex};
  auto it = m_sent.find(std::string(address));
  if(it == m_sent.end() || it->second.skipped == origin
     || std::chrono::steady_clock::now() - it->second.time > window)
    return std::nullopt;
  return it->second.value;
}

void oscquery_server_protocol::answer_crossing(
    std::string_view address, uintptr_t origin, const ossia::value& sent)
{
  auto* node = ossia::net::find_node(m_device->get_root_node(), address);
  auto* param = node ? node->get_parameter() : nullptr;
  if(!param)
    return;
  // The client's value differs from what it was sent: it applied the
  // server's value after its own, and keeps it unless it gets the final one
  const auto value = param->value();
  if(value == sent)
    return;

  lock_t lock(m_clientsMutex);
  for(auto& client_p : m_clients)
  {
    auto& client = *client_p;
    if((uintptr_t)client.connection.lock().get() != origin)
      continue;
    if(m_logger.outbound_logger)
      m_logger.outbound_logger->info("Out: {} {}", address, value);
    const bool critical = param->get_critical();
    if(client.streams() && !critical)
    {
      ossia::oscquery::osc_writer::send_message(*param, value, client.sender->socket());
    }
    // While its stream starts, the value the client's write crossed may still
    // wait in the queue: the answer goes behind it, as any other value
    else if(critical || !queue_for_stream(client, *param, value))
    {
      json_query_answerer::pending_to_websocket(*this, client);
      if(!critical)
        client.ws_since_ping = true;
      m_websocketServer->send_binary_message(
          client.connection, osc_writer::to_message(*param, value));
    }
    break;
  }
}

void oscquery_server_protocol::on_connectionOpen(const connection_handler& hdl)
try
{
  auto ip = m_websocketServer->get_remote_ip(hdl);
  if(ip.substr(0, 7) == "::ffff:")
    ip = ip.substr(7);

  {
    lock_t lock(m_clientsMutex);
    m_clients.emplace_back(std::make_unique<oscquery_client>(hdl));
    m_clients.back()->client_ip = std::move(ip);
  }

  onClientConnected(m_websocketServer->get_remote_endpoint(hdl));
}
catch(const std::exception& e)
{
  logger().error("oscquery_server_protocol::on_connectionOpen: {}", e.what());
}
catch(...)
{
  logger().error("oscquery_server_protocol::on_connectionOpen: error.");
}

void oscquery_server_protocol::on_connectionClosed(const connection_handler& hdl)
{
  {
    lock_t lock(m_clientsMutex);
    auto it = ossia::find_if(m_clients, [&](auto& clt) { return *clt == hdl; });
    if(it != m_clients.end())
    {
      m_clients.erase(it);
    }
  }

  onClientDisconnected(m_websocketServer->get_remote_endpoint(hdl));
}

void oscquery_server_protocol::on_nodeCreated(const net::node_base& n)
try
{
  const auto mess = json_writer::path_added(n);

  lock_t lock(m_clientsMutex);
  for(auto& client : m_clients)
  {
    m_websocketServer->send_message(client->connection, mess);
  }
}
catch(const std::exception& e)
{
  logger().error("oscquery_server_protocol::on_nodeCreated: {}", e.what());
}
catch(...)
{
  logger().error("oscquery_server_protocol::on_nodeCreated: error.");
}

void oscquery_server_protocol::on_nodeRemoved(const net::node_base& n)
try
{
  const auto mess = json_writer::path_removed(n.osc_address());

  lock_t lock(m_clientsMutex);
  for(auto& client : m_clients)
  {
    m_websocketServer->send_message(client->connection, mess);
  }
}
catch(const std::exception& e)
{
  logger().error("oscquery_server_protocol::on_nodeRemoved: {}", e.what());
}
catch(...)
{
  logger().error("oscquery_server_protocol::on_nodeRemoved: error.");
}

void oscquery_server_protocol::on_parameterChanged(const ossia::net::parameter_base& p)
{
  on_attributeChanged(p.get_node(), ossia::net::text_value_type());
}

void oscquery_server_protocol::on_attributeChanged(
    const net::node_base& n, std::string_view attr)
try
{
  const auto mess = json_writer::attributes_changed(n, attr);
  lock_t lock(m_clientsMutex);
  for(auto& client : m_clients)
  {
    m_websocketServer->send_message(client->connection, mess);
  }
}
catch(const std::exception& e)
{
  logger().error("oscquery_server_protocol::on_attributeChanged: {}", e.what());
}
catch(...)
{
  logger().error("oscquery_server_protocol::on_attributeChanged: error.");
}

void oscquery_server_protocol::on_nodeRenamed(
    const net::node_base& n, std::string oldname)
try
{
  auto old_addr = n.osc_address();
  auto it = old_addr.find_last_of('/');
  old_addr.resize(it + 1);
  old_addr += oldname;
  {
    // Local listening
    m_listening.rename(old_addr, n.osc_address());
  }

  {
    // Remote listening
    lock_t lock(m_clientsMutex);
    for(auto& client_p : m_clients)
    {
      auto& client = *client_p;
      std::lock_guard lck{client.listeningMutex};
      auto it = client.listening.find(old_addr);
      if(it != client.listening.end())
      {
        auto v = it->second;
        client.listening.erase(it);
        client.listening.insert({n.osc_address(), v});
      }
    }
  }
  const auto mess = json_writer::path_renamed(old_addr, n.osc_address());
  lock_t lock(m_clientsMutex);
  for(auto& client : m_clients)
  {
    m_websocketServer->send_message(client->connection, mess);
  }
}
catch(const std::exception& e)
{
  logger().error("oscquery_server_protocol::on_nodeRenamed: {}", e.what());
}
catch(...)
{
  logger().error("oscquery_server_protocol::on_nodeRenamed: error.");
}

void oscquery_server_protocol::disable_zeroconf()
{
  m_disableZeroconf = true;
  m_zeroconfServerWS = {};
  m_zeroconfServerOSC = {};
}

void oscquery_server_protocol::set_zeroconf_servers(
    net::zeroconf_server oscquery_server, net::zeroconf_server osc_server)
{
  m_zeroconfServerWS = std::move(oscquery_server);
  m_zeroconfServerOSC = std::move(osc_server);
}

void oscquery_server_protocol::update_zeroconf()
{
  if(m_disableZeroconf)
    return;

  try
  {
    m_zeroconfServerWS = net::make_zeroconf_server(
        get_device().get_name(), "_oscjson._tcp", "", m_wsPort, 0);
  }
  catch(const std::exception& e)
  {
    logger().error("oscquery_server_protocol::update_zeroconf: {}", e.what());
  }
  catch(...)
  {
    logger().error("oscquery_server_protocol::update_zeroconf: error.");
  }

  try
  {
    m_zeroconfServerOSC = net::make_zeroconf_server(
        get_device().get_name(), "_osc._udp", "", m_oscPort, 0);
  }
  catch(const std::exception& e)
  {
    logger().error("oscquery_server_protocol::update_zeroconf: {}", e.what());
  }
  catch(...)
  {
    logger().error("oscquery_server_protocol::update_zeroconf: error.");
  }
}

ossia::net::server_reply oscquery_server_protocol::on_WSrequest(
    const connection_handler& hdl, const std::string& message)
{
  if(m_logger.inbound_logger)
    m_logger.inbound_logger->info("WS In: {}", message);

  if(message.empty())
  {
    return {};
  }
  else if(message[0] == '/')
  {
    return ossia::oscquery::query_parser::parse_http_request(
        message, get_query_answerer{}(*this, hdl));
  }
  else
  {
    rapidjson::Document doc;
    doc.Parse(message); // TODO ParseInsitu

    if(!doc.HasParseError())
    {
      auto s = json_query_answerer{}(*this, hdl, doc);
      return std::string{};
    }
  }
  // Exceptions are catched in the caller.

  return {};
}

ossia::net::server_reply oscquery_server_protocol::on_BinaryWSrequest(
    const oscquery_server_protocol::connection_handler& hdl, const std::string& message)
{
  // The connection identifies the client, as for its other messages: a value
  // the device echoes does not go back to it
  const uintptr_t origin = find_client(hdl) ? (uintptr_t)hdl.lock().get() : 0;
  auto handler
      = [this, origin](const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName&) {
    this->on_osc_message_from(m, origin);
  };
  osc::listener<decltype(handler)> h{handler};
  h.ProcessPacket(message.data(), message.size(), {});

  return {};
}
}

oscquery_device::oscquery_device(uint16_t osc_port, uint16_t ws_port, std::string name)
    : device{std::make_unique<oscquery::oscquery_server_protocol>(osc_port, ws_port), name}
    , protocol{static_cast<oscquery::oscquery_server_protocol&>(device.get_protocol())}
{
}

oscquery_device::~oscquery_device() = default;
}
