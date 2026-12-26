// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "oscquery_mirror_asio.hpp"

#include <ossia/network/base/device.hpp>
#include <ossia/network/common/node_visitor.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/exceptions.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/osc/detail/osc.hpp>
#include <ossia/network/osc/detail/osc_1_1_extended_policy.hpp>
#include <ossia/network/osc/detail/osc_protocol_common.hpp>
#include <ossia/network/osc/detail/osc_receive.hpp>
#include <ossia/network/osc/detail/receiver.hpp>
#include <ossia/network/osc/detail/sender.hpp>
#include <ossia/network/oscquery/detail/json_parser.hpp>
#include <ossia/network/oscquery/detail/json_writer.hpp>
#include <ossia/network/oscquery/detail/osc_writer.hpp>
#include <ossia/network/oscquery/detail/oscquery_protocol_common.hpp>
#include <ossia/network/oscquery/detail/outbound_visitor.hpp>
#include <ossia/network/oscquery/detail/value_to_json.hpp>
#include <ossia/network/sockets/udp_socket.hpp>
#include <ossia/network/sockets/websocket_factory.hpp>
#include <ossia/protocols/oscquery/http_requests.hpp>

#include <algorithm>
#include <iterator>

namespace ossia::oscquery_asio
{
struct oscquery_mirror_asio_protocol::osc_sender_impl : ossia::net::udp_send_socket
{
  using udp_send_socket::udp_send_socket;
};
struct oscquery_mirror_asio_protocol::osc_receiver_impl
    : ossia::net::udp_guarded_receiver
{
  using udp_guarded_receiver::udp_guarded_receiver;
};

oscquery_mirror_asio_protocol::oscquery_mirror_asio_protocol(
    ossia::net::network_context_ptr ctx, std::string host, uint16_t local_osc_port)
    : protocol_base{flags{SupportsMultiplex}}
    , m_ctx{ctx}
    , m_queryHost{std::move(host)}
    , m_httpHost{m_queryHost}
    , m_requested_osc_port{local_osc_port}
    , m_http{std::make_unique<http_async_client_context>()}
    , m_id{*this, uintptr_t(this)}
{
  m_async_state = std::shared_ptr<oscquery_shared_async_state>(
      new oscquery_shared_async_state{*this});
  const auto [host_name, port] = ossia::url_to_host_and_port(m_queryHost);
  m_httpHost = host_name;
  m_queryPort = port;

  m_protocol_to_use = any_protocol;
  if(boost::istarts_with(m_queryHost, "http://"))
    m_protocol_to_use = http;
  else if(boost::istarts_with(m_queryHost, "ws://"))
    m_protocol_to_use = websockets;
  else if(
      boost::istarts_with(m_queryHost, "https://")
      || boost::istarts_with(m_queryHost, "wss://"))
  {
    m_protocol_to_use = unsupported;
    m_async_state->gate.close();
    logger().error(
        "OSCQuery mirror: {} needs TLS, which this client does not implement",
        m_queryHost);
  }
}

void oscquery_mirror_asio_protocol::stop()
{
  const bool in_callback = ossia::net::running_value_callbacks();
  retired r;
  {
    const ws_client_ref held{*this};
    ossia::net::websocket_client_interface* client{};
    {
      ossia::lock_t lock{m_lifecycleMutex};
      if(!in_callback)
        m_stopped = true;
      m_osc_port = 0;
      m_hasWS = false;
      m_oscSender.store(nullptr);
      if(auto receiver = std::exchange(m_oscServer, nullptr))
        r.receivers.push_back(std::move(receiver));
      end_async_run(m_async_state);
      r.runs.push_back(m_async_state);
      m_http->worker.reset();
      if(m_websocketClient)
      {
        if(in_callback)
          m_websocketClient->stop_without_waiting();
        else
          client = m_websocketClient.get();
      }
    }

    if(client)
      client->stop();
  }
  release(std::move(r));
}

void oscquery_mirror_asio_protocol::release(retired r)
{
  auto append = [](retired& to, retired& from) {
    std::ranges::move(from.runs, std::back_inserter(to.runs));
    std::ranges::move(from.receivers, std::back_inserter(to.receivers));
    std::ranges::move(from.clients, std::back_inserter(to.clients));
    from = {};
  };

  {
    ossia::lock_t lock{m_lifecycleMutex};
    append(r, m_parked);
  }

  if(ossia::net::running_value_callbacks())
  {
    std::erase_if(r.runs, [](auto& run) { return async_run_idle(run); });
    std::erase_if(
        r.receivers, [](auto& rcv) { return rcv->close_without_waiting(); });
    std::erase_if(r.clients, [&](auto& c) {
      if(!c->stop_without_waiting())
        return false;
      ossia::lock_t lock{m_lifecycleMutex};
      m_spentClients.push_back(std::move(c));
      return true;
    });

    {
      ossia::lock_t lock{m_lifecycleMutex};
      append(m_parked, r);
    }
    free_spent_clients();
    return;
  }

  for(auto& receiver : r.receivers)
    receiver->close();
  r.receivers.clear();
  std::erase_if(r.clients, [&](auto& c) {
    if(!c->stop_without_waiting())
    {
      c->stop();
      if(!c->stop_without_waiting())
        return false;
    }
    ossia::lock_t lock{m_lifecycleMutex};
    m_spentClients.push_back(std::move(c));
    return true;
  });
  for(auto& run : r.runs)
    wait_async_run(run, m_ctx->context);
  std::erase_if(r.runs, [](auto& run) { return async_run_idle(run); });

  if(!r.clients.empty() || !r.runs.empty())
  {
    ossia::lock_t lock{m_lifecycleMutex};
    append(m_parked, r);
  }
  free_spent_clients();
}

void oscquery_mirror_asio_protocol::free_spent_clients()
{
  std::vector<std::unique_ptr<ossia::net::websocket_client_interface>> spent;
  {
    ossia::lock_t lock{m_lifecycleMutex};
    if(m_spentClients.empty() || m_wsUsers.load(std::memory_order_seq_cst) != 0)
      return;
    spent.swap(m_spentClients);
  }
}

std::size_t oscquery_mirror_asio_protocol::spent_clients() const noexcept
{
  ossia::lock_t lock{m_lifecycleMutex};
  return m_spentClients.size();
}

std::shared_ptr<oscquery_mirror_asio_protocol::async_state>
oscquery_mirror_asio_protocol::current_run() const
{
  ossia::lock_t lock{m_lifecycleMutex};
  return m_async_state;
}

void oscquery_mirror_asio_protocol::http_send_message(const std::string& str)
{
  if(m_protocol_to_use == unsupported)
    return;
  auto hrq = std::make_shared<http_async_request>(
      http_async_answer{current_run()}, http_async_error{}, m_ctx->context, m_httpHost,
      str);
  hrq->resolve(m_httpHost, m_queryPort);
}

void oscquery_mirror_asio_protocol::http_send_message(const rapidjson::StringBuffer& str)
{
  http_send_message(std::string(str.GetString(), str.GetSize()));
}

void oscquery_mirror_asio_protocol::ws_send_message(const std::string& str)
{
  if(!m_hasWS)
    return;
  ossia::lock_t lock{m_lifecycleMutex};
  if(m_websocketClient)
    m_websocketClient->send_message(str);
}

void oscquery_mirror_asio_protocol::ws_send_message(const rapidjson::StringBuffer& str)
{
  if(!m_hasWS)
    return;
  ossia::lock_t lock{m_lifecycleMutex};
  if(m_websocketClient)
    m_websocketClient->send_message(str);
}

void oscquery_mirror_asio_protocol::on_ws_connected()
{
  m_hasWS = true;
  if(auto run = current_run())
    request_osc_streaming(*run);
  on_connection_open();
}

void oscquery_mirror_asio_protocol::on_ws_closed()
{
  m_hasWS = false;
  on_connection_closed();
}

void oscquery_mirror_asio_protocol::on_ws_failed()
{
  m_hasWS = false;
  on_connection_failure();
}

oscquery_mirror_asio_protocol::~oscquery_mirror_asio_protocol()
{
  stop();
}

bool oscquery_mirror_asio_protocol::pull(net::parameter_base& address)
{
  request(address);
  return false;
}

std::future<void> oscquery_mirror_asio_protocol::pull_async(net::parameter_base& address)
{
  request(address);
  return {};
}

void oscquery_mirror_asio_protocol::request(net::parameter_base& address)
{
  if(m_protocol_to_use == unsupported)
    return;
  auto text = address.get_node().osc_address();
  auto answer = http_async_value_answer{current_run(), text};
  text += ossia::oscquery::detail::query_value();

  auto hrq = std::make_shared<http_async_value_request>(
      std::move(answer), http_async_error{}, m_ctx->context, m_httpHost, text);
  hrq->resolve(m_httpHost, m_queryPort);
}

using proto = ossia::oscquery::oscquery_protocol_client<ossia::net::osc_extended_policy>;
bool oscquery_mirror_asio_protocol::push(
    const net::parameter_base& addr, const ossia::value& v)
{
  if(!m_feedback)
    return false;

  if(addr.get_access() == ossia::access_mode::GET)
    return false;

  return proto::push(*this, addr, v);
}

bool oscquery_mirror_asio_protocol::echo_incoming_message(
    const ossia::net::message_origin_identifier& id,
    const ossia::net::parameter_base& addr, const value& val)
{
  if(!m_feedback)
    return false;

  if(&id.protocol == this && id.identifier == m_id.identifier)
    return true;

  return proto::push(*this, addr, val);
}

bool oscquery_mirror_asio_protocol::push_raw(const net::full_parameter_data& addr)
{
  if(!m_feedback)
    return false;

  if(addr.get_access() == ossia::access_mode::GET)
    return false;

  return proto::push(*this, addr, addr.value());
}

bool oscquery_mirror_asio_protocol::push_bundle(
    const std::vector<const ossia::net::parameter_base*>& addresses)
{
  if(!m_feedback)
    return false;

  return proto::push_bundle(*this, addresses);
}

bool oscquery_mirror_asio_protocol::push_raw_bundle(
    const std::vector<ossia::net::full_parameter_data>& addresses)
{
  if(!m_feedback)
    return false;

  return proto::push_bundle(*this, addresses);
}

bool oscquery_mirror_asio_protocol::observe(net::parameter_base& address, bool enable)
{
  if(enable)
  {
    auto str = address.get_node().osc_address();

    if(m_hasWS)
      ws_send_message(ossia::oscquery::json_writer::listen(str));

    m_listening.insert(std::make_pair(std::move(str), &address));
  }
  else
  {
    const auto& str = address.get_node().osc_address();

    if(m_hasWS)
      ws_send_message(ossia::oscquery::json_writer::ignore(str));

    m_listening.erase(str);
  }
  return true;
}

bool oscquery_mirror_asio_protocol::observe_quietly(
    net::parameter_base& address, bool enable)
{
  if(enable)
    m_listening.insert(std::make_pair(address.get_node().osc_address(), &address));
  else
    m_listening.erase(address.get_node().osc_address());

  return true;
}

bool oscquery_mirror_asio_protocol::update(net::node_base& b)
{
  if(m_protocol_to_use == unsupported)
    return false;
  using namespace std::literals;
  auto status = wait_for_future(update_async(b), 3s, m_ctx->context);
  return status == std::future_status::ready;
}

std::future<void> oscquery_mirror_asio_protocol::update_async(net::node_base& b)
{
  m_namespacePromise = std::promise<void>{};
  auto fut = m_namespacePromise.get_future();
  http_send_message(b.osc_address());
  return fut;
}

void oscquery_mirror_asio_protocol::on_nodeRenamed(
    const net::node_base& n, std::string oldname)
try
{
  // Normally, the only reason this function could be called
  // is because of a path_renamed oscquery message
  {
    // Local listening
    auto old_addr = n.osc_address();
    auto it = old_addr.find_last_of('/');
    old_addr.resize(it + 1);
    old_addr += oldname;
    m_listening.rename(old_addr, n.osc_address());
  }
}

catch(const std::exception& e)
{
  logger().error("oscquery_mirror_asio_protocol::on_nodeRenamed: {}", e.what());
}
catch(...)
{
  logger().error("oscquery_mirror_asio_protocol::on_nodeRenamed: error.");
}

void oscquery_mirror_asio_protocol::set_device(net::device_base& dev)
{
  if(m_device)
  {
    auto& old = *m_device;
    old.on_node_renamed.disconnect<&oscquery_mirror_asio_protocol::on_nodeRenamed>(this);

    ossia::net::visit_parameters(
        old.get_root_node(),
        [&](ossia::net::node_base& n, ossia::net::parameter_base& p) {
      if(p.callback_count() > 0)
        observe(p, false);
        });
  }

  m_device = &dev;

  init();

  m_device->on_node_renamed.connect<&oscquery_mirror_asio_protocol::on_nodeRenamed>(
      this);
  ossia::net::visit_parameters(
      dev.get_root_node(), [&](ossia::net::node_base& n, ossia::net::parameter_base& p) {
        if(p.callback_count() > 0)
          observe(p, true);
      });
}

void oscquery_mirror_asio_protocol::request_remove_node(net::node_base& self)
{
  if(auto parent = self.get_parent())
  {
    http_send_message(fmt::format(
        "{}?{}={}", parent->osc_address(), ossia::oscquery::detail::remove_node(),
        self.get_name()));
  }
}

void oscquery_mirror_asio_protocol::request_rename_node(
    net::node_base& node, const std::string& new_name)
{
  http_send_message(fmt::format(
      "{}?{}={}", node.osc_address(), ossia::oscquery::detail::rename_node(), new_name));
}

ossia::oscquery::host_info oscquery_mirror_asio_protocol::get_host_info() const noexcept
{
  ossia::lock_t lock{m_hostInfoMutex};
  return m_host_info;
}

void oscquery_mirror_asio_protocol::connect()
{
  if(m_protocol_to_use == unsupported)
  {
    on_connection_failure();
    return;
  }

  retired r;
  {
    ossia::lock_t lock{m_lifecycleMutex};
    if(m_stopped && ossia::net::running_value_callbacks())
      return;
    m_stopped = false;
    m_hasWS = false;
    m_oscSender.store(nullptr);

    end_async_run(m_async_state);
    r.runs.push_back(m_async_state);
    m_async_state = std::shared_ptr<oscquery_shared_async_state>(
        new oscquery_shared_async_state{*this});
    m_wsClient.store(nullptr, std::memory_order_seq_cst);
    if(m_websocketClient)
      r.clients.push_back(std::move(m_websocketClient));

    start_http();
    start_websockets(m_async_state);
    start_osc();
  }
  release(std::move(r));

  // We need both as some servers only accept one and some servers only accept the other
  http_send_message("/?HOST_INFO");
  http_send_message("/?HOST_INFO=1");
}

void oscquery_mirror_asio_protocol::process_raw_osc_data(
    const char* data, std::size_t sz)
{
  auto on_message = [this](auto&& msg) { this->on_osc_message(msg); };
  ossia::net::osc_packet_processor<decltype(on_message)>{on_message}(data, sz);
}

void oscquery_mirror_asio_protocol::start_http()
{
  m_http->worker = std::make_shared<
      boost::asio::executor_work_guard<boost::asio::io_context::executor_type>>(
      m_ctx->context.get_executor());
}

void oscquery_mirror_asio_protocol::start_websockets(
    const std::shared_ptr<async_state>& run_state)
{
  if(m_protocol_to_use == http)
    return;

  m_websocketClient = ossia::net::make_websocket_client(
      m_ctx->context, [this, run = run_state](
                          const ossia::net::ws_connection_handle& hdl,
                          ossia::net::ws_opcode op, std::string& msg) {
    switch(op)
    {
      case ossia::net::ws_opcode::text:
        this->on_text_message(*run, msg);
        break;
      case ossia::net::ws_opcode::binary:
        this->on_binary_ws_message(hdl, msg);
        break;
      default:
        break;
    }
  });

  m_websocketClient->on_open.connect<&oscquery_mirror_asio_protocol::on_ws_connected>(
      *this);
  m_websocketClient->on_close.connect<&oscquery_mirror_asio_protocol::on_ws_closed>(
      *this);
  m_websocketClient->on_fail.connect<&oscquery_mirror_asio_protocol::on_ws_failed>(
      *this);

  try
  {
    m_websocketClient->connect(m_queryHost);
    m_wsClient.store(m_websocketClient.get(), std::memory_order_seq_cst);
  }
  catch(...)
  {
    // Websocket does not connect, http requests will be used instead

    m_websocketClient.reset();
    //     m_websocketClient->on_open.disconnect(this->on_connection_open);
    //     m_websocketClient->on_close.disconnect(this->on_connection_closed);
    //     m_websocketClient->on_fail.disconnect(this->on_connection_failure);
  }
}

void oscquery_mirror_asio_protocol::start_osc()
{
  if(m_oscServer)
    return;

  auto socket = std::make_shared<osc_receiver_impl>(
      ossia::net::inbound_socket_configuration{"::", m_requested_osc_port},
      this->m_ctx->context);
  socket->open();
  m_osc_port = socket->local_port();
  socket->receive(
      [this](const char* data, std::size_t sz) { process_raw_osc_data(data, sz); });
  m_oscServer = std::move(socket);
}

void oscquery_mirror_asio_protocol::set_feedback(bool b)
{

  m_feedback = b;
}

void oscquery_mirror_asio_protocol::init()
{
  connect();
}

void oscquery_mirror_asio_protocol::request_add_node(
    net::node_base& parent, const net::parameter_data& dat)
{
  // TODO the other attributes
  http_send_message(fmt::format(
      "{}?{}={}", parent.osc_address(), ossia::oscquery::detail::add_node(), dat.name));
}

void oscquery_mirror_asio_protocol::on_osc_message(const oscpack::ReceivedMessage& m)
{
#if defined(OSSIA_BENCHMARK)
  auto t1 = std::chrono::high_resolution_clock::now();
#endif

  ossia::net::on_input_message<true>(
      m.AddressPattern(), ossia::net::osc_message_applier{m_id, m}, m_listening,
      *m_device, m_logger);

#if defined(OSSIA_BENCHMARK)
  auto t2 = std::chrono::high_resolution_clock::now();
  ossia::logger().info(
      "on_OSCMessage : Time taken: {}",
      std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count());
#endif
}

bool oscquery_mirror_asio_protocol::on_binary_ws_message(
    oscquery_mirror_asio_protocol::connection_handler hdl, const std::string& message)
{
  process_raw_osc_data(message.data(), message.size());

  return {};
}

void oscquery_mirror_asio_protocol::on_host_info(
    async_state& run, ossia::oscquery::host_info info)
{
  using host_info = ossia::oscquery::host_info;
  if(run.host_info_received.exchange(true))
    return;

  const bool has_osc = info.osc_ip || info.osc_port;
  const bool udp
      = info.osc_transport == host_info::UDP || (!info.osc_transport && has_osc);
  if(udp)
  {
    if(!info.osc_ip)
      info.osc_ip = m_queryHost;
    if(!info.osc_port)
      info.osc_port = std::stoi(m_queryPort);
  }

  if(udp)
  {
    // A host name, as in ws://localhost:5678, is resolved on the network
    // context: the UDP sender needs an address
    auto host = asio_to_ip(*info.osc_ip);
    boost::system::error_code ec;
    const auto address = boost::asio::ip::make_address(host, ec);
    if(ec)
    {
      resolve_osc_host(run, std::move(info), std::move(host));
      return;
    }
    // The legacy OSCQuery server receives OSC on IPv4 only, the asio one on
    // both: the IPv6 loopback and a mapped address go to their IPv4 form
    if(address.is_v6())
    {
      const auto v6 = address.to_v6();
      if(v6.is_loopback())
        host = "127.0.0.1";
      else if(v6.is_v4_mapped())
        host = boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, v6).to_string();
    }
    install_host_info(run, std::move(info), std::move(host));
  }
  else
  {
    install_host_info(run, std::move(info), {});
  }
}

void oscquery_mirror_asio_protocol::resolve_osc_host(
    async_state& run, ossia::oscquery::host_info info, std::string host)
{
  auto current = current_run();
  if(current.get() != &run)
    return;
  const auto port = std::to_string(*info.osc_port);
  auto resolver = std::make_shared<boost::asio::ip::udp::resolver>(m_ctx->context);
  resolver->async_resolve(
      host, port,
      [resolver, weak = std::weak_ptr<async_state>{current}, info = std::move(info),
       host](
          const boost::system::error_code& ec,
          const boost::asio::ip::udp::resolver::results_type& results) mutable {
    auto state = weak.lock();
    if(!state)
      return;
    async_run_scope scope{*state};
    if(!scope)
      return;
    if(ec || results.empty())
    {
      ossia::logger().error(
          "OSCQuery mirror: cannot resolve {} for OSC: {}", host, ec.message());
      state->self.install_host_info(*state, std::move(info), {});
      return;
    }
    // The legacy OSCQuery server listens on IPv4 only: IPv4 first
    auto chosen = results.begin();
    for(auto it = results.begin(); it != results.end(); ++it)
    {
      if(it->endpoint().address().is_v4())
      {
        chosen = it;
        break;
      }
    }
    state->self.install_host_info(
        *state, std::move(info), chosen->endpoint().address().to_string());
  });
}

void oscquery_mirror_asio_protocol::install_host_info(
    async_state& run, ossia::oscquery::host_info info, std::string osc_address)
{
  {
    ossia::lock_t life{m_lifecycleMutex};
    if(run.gate.closed() || m_async_state.get() != &run)
      return;
    ossia::lock_t lock{m_hostInfoMutex};
    m_host_info = info;
    if(osc_address.empty())
      return;

    const ossia::net::outbound_socket_configuration conf{
        .host = osc_address, .port = uint16_t(*info.osc_port)};
    const boost::asio::ip::udp::endpoint target{
        boost::asio::ip::make_address(conf.host), conf.port};

    auto known = std::ranges::find_if(
        m_oscSenders, [&](const auto& s) { return s->m_endpoint == target; });
    osc_sender_impl* sender{};
    if(known != m_oscSenders.end())
    {
      sender = known->get();
    }
    else
    {
      auto fresh = std::make_unique<osc_sender_impl>(conf, this->m_ctx->context);
      fresh->connect();
      sender = fresh.get();
      m_oscSenders.push_back(std::move(fresh));
    }
    m_oscSender.store(sender);
  }

  if(info.extensions["OSC_STREAMING"] && m_osc_port != 0)
  {
    run.osc_streaming_wanted = true;
    request_osc_streaming(run);
  }
}

void oscquery_mirror_asio_protocol::request_osc_streaming(async_state& run)
{
  const uint16_t local_server_port = m_osc_port;
  if(run.gate.closed() || !run.osc_streaming_wanted || !m_hasWS || local_server_port == 0)
    return;
  if(run.osc_streaming_requested.exchange(true))
    return;

  const uint16_t local_sender_port = rand();
  ws_send_message(
      ossia::oscquery::json_writer::start_osc_streaming(
          local_server_port, local_sender_port));
}

bool oscquery_mirror_asio_protocol::on_text_message(
    async_state& run, const std::string& message)
{
  using json_parser = ossia::oscquery::json_parser;
  using message_type = ossia::oscquery::message_type;
#if defined(OSSIA_BENCHMARK)
  auto t1 = std::chrono::high_resolution_clock::now();
#endif
  try
  {
    std::shared_ptr<rapidjson::Document> data = json_parser::parse(message);
    if(data->IsNull())
    {
      if(m_logger.inbound_logger)
        m_logger.inbound_logger->warn("Invalid WS message received: {}", message);
      return false;
    }
    if(data->IsArray())
    {
      // TODO
    }
    else
    {

      switch(json_parser::message_type(*data))
      {
        case message_type::HostInfo: {
          on_host_info(run, json_parser::parse_host_info(*data));
          break;
        }

        case message_type::Namespace: {
          json_parser::parse_namespace(m_device->get_root_node(), *data);
          m_namespacePromise.set_value();
          break;
        }

        case message_type::PathAdded: {
          auto dat_it = data->FindMember(ossia::oscquery::detail::data());
          if(dat_it != data->MemberEnd())
          {
            auto& dat = dat_it->value;
            if(dat.IsString())
            {
              std::string full_path{dat.GetString(), dat.GetStringLength()};
              json_parser::parse_path_added(m_device->get_root_node(), full_path, *data);
            }
          }
          break;
        }

        case message_type::PathRenamed: {
          json_parser::parse_path_renamed(m_device->get_root_node(), *data);
          break;
        }

        case message_type::PathChanged: {
          json_parser::parse_path_changed(m_device->get_root_node(), *data);
          break;
        }

        case message_type::PathRemoved: {
          json_parser::parse_path_removed(
              m_device->get_root_node(), *data, m_zombie_on_remove);
          break;
        }

        case message_type::AttributesChanged: {
          ossia::net::parameter_base* requested_param = nullptr;
          json_parser::parse_attributes_changed(
              m_device->get_root_node(), *data, requested_param);
          // TODO investigate why those are called twice in
          // OSCQueryValueCallbackTest
          if(requested_param)
          {
            request(*requested_param);
          }
          break;
        }
        default:
          break;
      }
    }
  }
  catch(std::exception& e)
  {
    if(m_logger.inbound_logger)
      m_logger.inbound_logger->warn("Error while parsing: {} ==> {}", e.what(), message);
    return false;
  }

  if(m_logger.inbound_logger)
    m_logger.inbound_logger->info("WS In: {}", message);
#if defined(OSSIA_BENCHMARK)
  auto t2 = std::chrono::high_resolution_clock::now();
  ossia::logger().info(
      "on_WSMessage : Time taken: {}",
      std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count());
#endif
  return true;
}

bool oscquery_mirror_asio_protocol::on_value_http_message(
    const std::string& address, const std::string& message)
{
  using json_parser = ossia::oscquery::json_parser;
  using message_type = ossia::oscquery::message_type;
  using host_info = ossia::oscquery::host_info;
  try
  {
    std::shared_ptr<rapidjson::Document> data = json_parser::parse(message);
    if(!data->IsObject())
    {
      if(m_logger.inbound_logger)
        m_logger.inbound_logger->warn("Invalid HTTP reply received: {}", message);
      return false;
    }

    auto node = ossia::net::find_node(m_device->get_root_node(), address);

    const rapidjson::Value* obj_value = data.get();
    if(auto it = obj_value->FindMember("VALUE"); it != obj_value->MemberEnd())
    {
      obj_value = &it->value;
    }

    if(node)
    {
      auto addr = node->get_parameter();
      if(addr)
      {
        json_parser::parse_value(*addr, *obj_value);
        m_device->on_message(*addr);
      }
      else
      {
        m_device->on_unhandled_message(address, oscquery::detail::ReadValue(*obj_value));
      }
    }
    else
    {
      m_device->on_unhandled_message(address, oscquery::detail::ReadValue(*obj_value));
    }

    return true;
  }
  catch(...)
  {
    return false;
  }
}
}
