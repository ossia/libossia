// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include "oscquery_mirror.hpp"

#include <ossia/detail/thread.hpp>
#include <ossia/network/base/device.hpp>
#include <ossia/network/common/node_visitor.hpp>
#include <ossia/network/exceptions.hpp>
#include <ossia/network/http/http_client.hpp>
#include <ossia/network/osc/detail/osc.hpp>
#include <ossia/network/osc/detail/osc_receive.hpp>
#include <ossia/network/osc/detail/receiver.hpp>
#include <ossia/network/osc/detail/sender.hpp>
#include <ossia/network/oscquery/detail/json_parser.hpp>
#include <ossia/network/oscquery/detail/json_writer.hpp>
#include <ossia/network/oscquery/detail/osc_writer.hpp>
#include <ossia/network/oscquery/detail/outbound_visitor.hpp>
#include <ossia/network/oscquery/detail/value_to_json.hpp>
#include <ossia/network/resolve.hpp>
#include <ossia/network/sockets/websocket_client_beast.hpp>

#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/erase.hpp>
#include <boost/asio/ip/address.hpp>
namespace ossia::oscquery
{
struct http_answer
{
  static constexpr auto reserve_expect = 65536 * 8;
  oscquery_mirror_protocol& self;

  template <typename T, typename S>
  void operator()(T& req, const S& str)
  {
    self.on_WSMessage({}, str);
  }
};

struct http_error
{
  template <typename T>
  void operator()(T& req)
  {
    req.close();
  }
};

using http_request = ossia::net::http_get_request<http_answer, http_error>;

struct http_client_context
{
  ossia::thread thread;
  boost::asio::io_context context;
  std::shared_ptr<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>> worker;
};
/*
auto wait_for(std::future<void>& fut, std::chrono::milliseconds dur)
{
  using clk = std::chrono::high_resolution_clock;
  std::future_status status = std::future_status::deferred;
  while(dur.count() > 0 || !(status == std::future_status::ready))
  {
    auto start = clk::now();
    auto next = start;
    for(int n = 0; n < 1000; n++)
    {
      next = std::chrono::system_clock::now();
    }
    dur -= std::chrono::duration_cast<std::chrono::milliseconds>(next - start);
    status = fut.wait_for(std::chrono::milliseconds(dur / 8));
    start = std::chrono::system_clock::now();
    dur -= std::chrono::duration_cast<std::chrono::milliseconds>(start - next);
  }
  return status;
}
*/

oscquery_mirror_protocol::oscquery_mirror_protocol(
    std::string host, uint16_t local_osc_port)
    : protocol_base{flags{SupportsMultiplex}}
    , m_queryHost{std::move(host)}
    , m_httpHost{m_queryHost}
    , m_osc_port{local_osc_port}
    , m_http{std::make_unique<http_client_context>()}
    , m_id{*this, {}}
{
  if(boost::istarts_with(m_queryHost, "https://")
     || boost::istarts_with(m_queryHost, "wss://"))
    throw ossia::connection_error{
        "oscquery_mirror_protocol: " + m_queryHost
        + " needs TLS, which this client does not implement"};

  const auto [host_name, port] = ossia::url_to_host_and_port(m_queryHost);
  m_httpHost = host_name;
  m_queryPort = port;
}

void oscquery_mirror_protocol::stop()
{
  cleanup_connections();
}

void oscquery_mirror_protocol::cleanup_connections()
{
  try
  {
    if(m_oscServer)
      m_oscServer->stop();
  }
  catch(...)
  {
    logger().error("Error when stopping osc server");
  }

  if(query_connected())
  {
    try
    {
      query_stop();
    }
    catch(...)
    {
      logger().error("Error when stopping WS server");
    }
  }

  if(m_wsThread.joinable())
  {
    try
    {
      query_stop();
      m_wsThread.join();
    }
    catch(std::exception& e)
    {
      logger().error("Error when stopping WS thread: {}", e.what());
    }
    catch(...)
    {
      logger().error("Error when stopping WS thread");
    }
  }

  try
  {
    m_http->context.stop();
    m_http->worker.reset();
    if(m_http->thread.joinable())
      m_http->thread.join();
  }
  catch(...)
  {
    logger().error("Error when stopping HTTP thread");
  }
}

void oscquery_mirror_protocol::http_send_message(const std::string& str)
{
  auto hrq = std::make_shared<http_request>(
      http_answer{*this}, http_error{}, m_http->context, m_httpHost, str);
  hrq->resolve(m_httpHost, m_queryPort);
}

void oscquery_mirror_protocol::http_send_message(const rapidjson::StringBuffer& str)
{
  auto hrq = std::make_shared<http_request>(
      http_answer{*this}, http_error{}, m_http->context, m_httpHost, str.GetString());
  hrq->resolve(m_httpHost, m_queryPort);
}

void oscquery_mirror_protocol::ws_send_message(const std::string& str)
{
  if(m_hasWS)
    m_websocketClient->send_message(str);
}

void oscquery_mirror_protocol::ws_send_message(const rapidjson::StringBuffer& str)
{
  if(m_hasWS)
    m_websocketClient->send_message(str);
}

void oscquery_mirror_protocol::ws_send_binary_message(const std::string& str)
{
  if(m_hasWS)
    m_websocketClient->send_binary_message(str);
}

template <typename Addr>
void oscquery_mirror_protocol::ws_send_osc_message(const Addr& addr, const value& val)
{
  thread_local std::string buffer;
  osc_writer::to_message(buffer, addr, val);
  ws_send_binary_message(buffer);
}

bool oscquery_mirror_protocol::query_connected()
{
  if(m_hasWS)
    return m_websocketClient->connected();
  return true;
}

void oscquery_mirror_protocol::query_stop()
{
  if(m_hasWS)
  {
    m_hasWS = false;
    m_websocketClient->stop();
  }
}

oscquery_mirror_protocol::~oscquery_mirror_protocol()
{
  stop();
}

bool oscquery_mirror_protocol::pull(net::parameter_base& address)
{
#if defined(OSSIA_BENCHMARK)
  auto t1 = std::chrono::high_resolution_clock::now();
#endif
  auto fut = pull_async(address);
  auto status = fut.wait_for(std::chrono::milliseconds(3000));

#if defined(OSSIA_BENCHMARK)
  auto t2 = std::chrono::high_resolution_clock::now();
  ossia::logger().info(
      "Time taken: {}",
      std::chrono::duration_cast<std::chrono::microseconds>(t2 - t1).count());
#endif
  return status == std::future_status::ready;
}

std::future<void> oscquery_mirror_protocol::pull_async(net::parameter_base& address)
{
  std::promise<void> promise;
  auto fut = promise.get_future();
  auto text = address.get_node().osc_address();
  m_getWSPromises.enqueue(get_ws_promise{std::move(promise), text});
  /*
  m_getOSCPromises.insert(
        std::make_pair(
          address.get_node().osc_address(),
          get_promise{std::move(promise), &address}));
  */
  text += detail::query_value();
  http_send_message(text);
  return fut;
}

void oscquery_mirror_protocol::request(net::parameter_base& address)
{
  auto text = address.get_node().osc_address();
  text += detail::query_value();
  http_send_message(text);
}

void oscquery_mirror_protocol::set_feedback(bool b)
{
  m_feedback = b;
}

bool oscquery_mirror_protocol::push(
    const net::parameter_base& addr, const ossia::value& v)
{
  if(!m_feedback)
    return false;

  if(addr.get_access() == ossia::access_mode::GET)
    return false;

  auto val = bound_value(addr, v);
  if(val.valid())
  {
    // Push to server
    auto critical = addr.get_critical();
    const auto& osc_addr = addr.get_node().osc_address();
    auto* osc = m_oscSender.load();
    bool sent = false;
    if((!critical || !m_hasWS) && osc)
    {
      if(m_logger.outbound_logger)
      {
        m_logger.outbound_logger->info("Out: {} {}", osc_addr, val);
      }
      ossia::oscquery::osc_writer::send_message(addr, val, osc->socket());
      sent = true;
    }
    else if(m_hasWS)
    {
      if(m_logger.outbound_logger)
      {
        m_logger.outbound_logger->info("Out: {} {}", osc_addr, val);
      }
      ws_send_osc_message(addr, val);
      sent = true;
    }

    if(sent && m_logger.outbound_listened_logger)
      m_logger.outbound_listened_logger->info("Out: {0}", osc_addr, val);
    return sent;
  }
  return false;
}

bool oscquery_mirror_protocol::echo_incoming_message(
    const ossia::net::message_origin_identifier& id,
    const ossia::net::parameter_base& addr, const value& val)
{
  if(!m_feedback)
    return false;

  if(&id.protocol == this && id.identifier == (uintptr_t)this->m_websocketClient.get())
    return true;

  auto critical = addr.get_critical();
  auto* osc = m_oscSender.load();
  if((!critical || !m_hasWS) && osc)
  {
    if(m_logger.outbound_logger)
    {
      m_logger.outbound_logger->info("Out: {} {}", addr.get_node().osc_address(), val);
    }
    ossia::oscquery::osc_writer::send_message(addr, val, osc->socket());
    return true;
  }
  else if(m_hasWS)
  {
    if(m_logger.outbound_logger)
    {
      m_logger.outbound_logger->info("Out: {} {}", addr.get_node().osc_address(), val);
    }
    ws_send_osc_message(addr, val);
    return true;
  }
  return false;
}

bool oscquery_mirror_protocol::push_raw(const net::full_parameter_data& addr)
{
  if(!m_feedback)
    return false;

  if(addr.get_access() == ossia::access_mode::GET)
    return false;

  auto val = bound_value(addr, addr.value());
  if(val.valid())
  {
    // Push to server
    auto critical = addr.get_critical();
    auto* osc = m_oscSender.load();
    if((!critical || !m_hasWS) && osc)
    {
      if(m_logger.outbound_logger)
      {
        m_logger.outbound_logger->info("Out: {} {}", addr.address, val);
      }
      ossia::oscquery::osc_writer::send_message(addr, val, osc->socket());
      return true;
    }
    else if(m_hasWS)
    {
      if(m_logger.outbound_logger)
      {
        m_logger.outbound_logger->info("Out: {} {}", addr.address, val);
      }
      ws_send_osc_message(addr, val);
      return true;
    }
    return false;
  }
  return false;
}

bool oscquery_mirror_protocol::push_bundle(
    const std::vector<const ossia::net::parameter_base*>& addresses)
{
  /* TODO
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

  m_websocketClient->send_binary_message(b.finish());
  */
  return false;
}

bool oscquery_mirror_protocol::push_raw_bundle(
    const std::vector<ossia::net::full_parameter_data>& addresses)
{
  /* TODO
  json_bundle_builder b;
  for(const auto& addr : addresses)
  {
    ossia::value val = net::filter_value(addr);
    if (val.valid())
    {
      b.add_message(addr, val);
    }
  }

  m_websocketClient->send_message(b.finish());
  */
  return false;
}

bool oscquery_mirror_protocol::observe(net::parameter_base& address, bool enable)
{
  if(enable)
  {
    auto str = address.get_node().osc_address();

    if(m_hasWS)
      ws_send_message(json_writer::listen(str));

    m_listening.insert(std::make_pair(std::move(str), &address));
  }
  else
  {
    const auto& str = address.get_node().osc_address();

    if(m_hasWS)
      ws_send_message(json_writer::ignore(str));

    m_listening.erase(str);
  }
  return true;
}

bool oscquery_mirror_protocol::observe_quietly(net::parameter_base& address, bool enable)
{
  if(enable)
    m_listening.insert(std::make_pair(address.get_node().osc_address(), &address));
  else
    m_listening.erase(address.get_node().osc_address());

  return true;
}

bool oscquery_mirror_protocol::update(net::node_base& b)
{
  auto fut = update_async(b);
  auto status = fut.wait_for(std::chrono::seconds(3));
  return status == std::future_status::ready;
}

std::future<void> oscquery_mirror_protocol::update_async(net::node_base& b)
{
  m_namespacePromise = std::promise<void>{};
  auto fut = m_namespacePromise.get_future();
  http_send_message(b.osc_address());
  return fut;
}

void oscquery_mirror_protocol::on_nodeRenamed(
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
  logger().error("oscquery_mirror_protocol::on_nodeRenamed: {}", e.what());
}
catch(...)
{
  logger().error("oscquery_mirror_protocol::on_nodeRenamed: error.");
}

void oscquery_mirror_protocol::set_device(net::device_base& dev)
{
  if(m_device)
  {
    auto& old = *m_device;
    old.on_node_renamed.disconnect<&oscquery_mirror_protocol::on_nodeRenamed>(this);

    ossia::net::visit_parameters(
        old.get_root_node(),
        [&](ossia::net::node_base& n, ossia::net::parameter_base& p) {
      if(p.callback_count() > 0)
        observe(p, false);
        });
  }

  m_device = &dev;

  init();

  m_device->on_node_renamed.connect<&oscquery_mirror_protocol::on_nodeRenamed>(this);
  ossia::net::visit_parameters(
      dev.get_root_node(), [&](ossia::net::node_base& n, ossia::net::parameter_base& p) {
        if(p.callback_count() > 0)
          observe(p, true);
      });
}

void oscquery_mirror_protocol::run_commands()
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

void oscquery_mirror_protocol::set_command_callback(std::function<void()> cb)
{
  m_commandCallback = std::move(cb);
}

void oscquery_mirror_protocol::request_remove_node(net::node_base& self)
{
  if(auto parent = self.get_parent())
  {
    std::string req;
    req.reserve(64);
    req = parent->osc_address();
    req += '?';
    req += detail::remove_node();
    req += '=';
    req += self.get_name();

    http_send_message(std::move(req));
  }
}

void oscquery_mirror_protocol::request_rename_node(
    net::node_base& node, const std::string& new_name)
{
  std::string req;
  req.reserve(64);
  req = node.osc_address();
  req += '?';
  req += detail::rename_node();
  req += '=';
  req += new_name;

  http_send_message(std::move(req));
}

host_info oscquery_mirror_protocol::get_host_info() const noexcept
{
  ossia::lock_t lock{m_host_info_mutex};
  return m_host_info;
}

void oscquery_mirror_protocol::connect()
{
  init();
}

void oscquery_mirror_protocol::init()
{
  m_oscServer = std::make_unique<osc::receiver>(
      m_osc_port,
      [this](const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName& ip) {
    this->on_OSCMessage(m, ip);
      });

  auto ws = std::make_unique<ossia::net::websocket_client_beast>(
      ossia::net::ws_client_message_handler{[this](
          const ossia::net::ws_connection_handle& hdl, ossia::net::ws_opcode op,
          std::string& msg) {
    switch(op)
    {
      case ossia::net::ws_opcode::text:
        this->on_WSMessage(hdl, msg);
        break;
      case ossia::net::ws_opcode::binary:
        this->on_BinaryWSMessage(hdl, msg);
        break;
      default:
        break;
    }
  }});
  ws->set_prefer_ipv4(true);
  m_websocketClient = std::move(ws);
  m_id.identifier = (uintptr_t)m_websocketClient.get();

  m_websocketClient->on_close.connect<&oscquery_mirror_protocol::on_ws_disconnected>(
      *this);
  m_websocketClient->on_fail.connect<&oscquery_mirror_protocol::on_ws_disconnected>(
      *this);

  m_websocketClient->on_open.connect(this->on_connection_open);
  m_websocketClient->on_close.connect(this->on_connection_closed);
  m_websocketClient->on_fail.connect(this->on_connection_failure);

  start_http();

  m_hasWS = true;
  std::atomic_bool started{false};
  m_wsThread = ossia::thread([this, &started] {
    ossia::set_thread_name("ossia oscq ws");
    try
    {
      started = true;
      m_websocketClient->connect_and_run(m_queryHost);
    }
    catch(...)
    {
      // Websocket does not connect, so let's try http requests
      // m_websocketClient.reset(); // TODO unsafe non-atomic access
    }
    m_hasWS = false;

    // m_websocketClient.reset(); TODO
  });

  while(!started)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  int n = 0;
  while(!query_connected())
  {
    n++;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if(n > 1500)
    {
      cleanup_connections();
      throw ossia::connection_error{
          "oscquery_mirror_protocol::oscquery_mirror_protocol: "
          "Could not connect to "
          + m_queryHost};
    }
  }

  http_send_message("/?HOST_INFO=1");
  m_oscServer->run();
}

void oscquery_mirror_protocol::start_http()
{
  m_http->worker = std::make_shared<boost::asio::executor_work_guard<boost::asio::io_context::executor_type>>(m_http->context.get_executor());
  m_http->thread = ossia::thread([this] {
    ossia::set_thread_name("ossia oscq http");
    m_http->context.run();
  });
}

void oscquery_mirror_protocol::request_add_node(
    net::node_base& parent, const net::parameter_data& dat)
{
  std::string req;
  req.reserve(64);
  req += parent.osc_address();
  req += '?';
  req += detail::add_node();
  req += '=';
  req += dat.name;

  // TODO the other attributes
  http_send_message(std::move(req));
}

void oscquery_mirror_protocol::on_OSCMessage(
    const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName& ip)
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

std::string to_ip(std::string_view uri)
{
  std::string host{ossia::url_to_host_and_port(uri).host};
  boost::system::error_code ec;
  if(auto addr = boost::asio::ip::make_address(host, ec); !ec && addr.is_v6())
  {
    if(addr.to_v6().is_loopback())
      return "127.0.0.1";
    if(addr.to_v6().is_v4_mapped())
      return boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, addr.to_v6())
          .to_string();
  }
  return host;
}

bool oscquery_mirror_protocol::on_WSMessage(
    oscquery_mirror_protocol::connection_handler, const std::string& message)
{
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
          // TODO oscquery_mirror should actually take a host_info
          // as argument - or we should provide a factory function.
          // The ip of the OSC server on the server
          auto info = json_parser::parse_host_info(*data);
          if(!info.osc_ip)
            info.osc_ip = m_queryHost;
          if(!info.osc_port)
            info.osc_port = std::stoi(m_queryPort);
          {
            ossia::lock_t lock{m_host_info_mutex};
            m_host_info = info;
          }
          // From here on, the local copy: get_host_info() reads m_host_info
          // on other threads
          const auto osc_ip = to_ip(*info.osc_ip);
          boost::system::error_code v6_ec;
          const bool v6 = boost::asio::ip::make_address(osc_ip, v6_ec).is_v6() && !v6_ec;
          if(info.osc_transport == host_info::UDP && v6)
          {
            m_oscSender.store(nullptr);
            logger().warn(
                "OSCQuery mirror: {} is IPv6, which its UDP sender does not support: "
                "it sends no UDP",
                osc_ip);
          }
          else if(info.osc_transport == host_info::UDP)
          {
            const uint16_t port = *info.osc_port;
            auto known = std::ranges::find_if(m_oscSenders, [&](const auto& s) {
              return s.ip == osc_ip && s.port == port;
            });
            if(known == m_oscSenders.end())
            {
              m_oscSenders.push_back(
                  {osc_ip, port,
                   std::make_unique<osc::sender<oscquery::osc_outbound_visitor>>(
                       m_logger, osc_ip, port)});
              known = std::prev(m_oscSenders.end());
            }
            auto* sender = known->sender.get();
            m_oscSender.store(sender);

            // Send to the server the local receiver port
            if(auto it = info.extensions.find("OSC_STREAMING");
               it != info.extensions.end() && it->second)
            {
              ws_send_message(json_writer::start_osc_streaming(
                  m_oscServer->port(), sender->localPort()));
            }
          }
          else
          {
            // TODO
          }

          break;
        }
        case message_type::Namespace: {
          json_parser::parse_namespace(m_device->get_root_node(), *data);
          m_namespacePromise.set_value();
          break;
        }
        case message_type::Value: {
          // TODO instead just put full path in reply ?
          get_ws_promise p;
          if(m_getWSPromises.try_dequeue(p))
          {
            ossia::net::tree_reading reading{*m_device};
            auto node = ossia::net::find_node(m_device->get_root_node(), p.address);

            const rapidjson::Value* obj_value = data.get();
            if(obj_value->IsObject())
            {
              if(auto it = obj_value->FindMember("VALUE"); it != obj_value->MemberEnd())
              {
                obj_value = &it->value;
              }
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
                m_device->on_unhandled_message(p.address, detail::ReadValue(*obj_value));
              }
            }
            else
            {
              m_device->on_unhandled_message(
                  p.address, oscquery::detail::ReadValue(*obj_value));
            }

            p.promise.set_value();
          }

          else // if update from critical param
          {
            for(auto it = data->MemberBegin(), end = data->MemberEnd(); it != end; ++it)
            {
              auto path = get_string_view(it->name);
              if(!path.empty() && path[0] == '/')
              {
                ossia::net::tree_reading reading{*m_device};
                auto node = ossia::net::find_node(m_device->get_root_node(), path);
                if(node)
                {
                  auto addr = node->get_parameter();
                  if(addr)
                  {
                    auto val = addr->value();
                    json_parser::parse_value(*addr, it->value);
                    // val.apply(detail::json_to_value_unchecked{it->value});
                    m_device->on_message(*addr);
                    continue;
                  }
                }
              }

              m_device->on_unhandled_message(
                  std::string(path), detail::ReadValue(it->value));
            }
          }

          break;
        }

        case message_type::PathAdded: {
          auto dat_it = data->FindMember(detail::data());
          if(dat_it != data->MemberEnd())
          {
            auto& dat = dat_it->value;
            if(dat.IsString())
            {
              std::string full_path{dat.GetString(), dat.GetStringLength()};

              m_functionQueue.enqueue(
                  [this, f = std::move(full_path), doc = std::move(data)] {
                json_parser::parse_path_added(m_device->get_root_node(), f, *doc);
              });
            }
          }
          if(m_commandCallback)
            m_commandCallback();
          break;
        }

        case message_type::PathRenamed: {
          m_functionQueue.enqueue([this, doc = std::move(data)] {
            json_parser::parse_path_renamed(m_device->get_root_node(), *doc);
          });
          if(m_commandCallback)
            m_commandCallback();
          break;
        }

        case message_type::PathChanged: {
          m_functionQueue.enqueue([this, doc = std::move(data)] {
            json_parser::parse_path_changed(m_device->get_root_node(), *doc);
          });
          if(m_commandCallback)
            m_commandCallback();
          break;
        }

        case message_type::PathRemoved: {
          m_functionQueue.enqueue([this, doc = std::move(data)] {
            json_parser::parse_path_removed(
                m_device->get_root_node(), *doc, m_zombie_on_remove);
          });
          if(m_commandCallback)
            m_commandCallback();
          break;
        }

        case message_type::AttributesChanged: {
          m_functionQueue.enqueue([this, doc = std::move(data), message] {
            ossia::net::parameter_base* request_value = nullptr;
            json_parser::parse_attributes_changed(
                m_device->get_root_node(), *doc, request_value);
            // TODO investigate why those are called twice in
            // OSCQueryValueCallbackTest
            if(request_value)
            {
              pull_async(*request_value);
            }
          });
          if(m_commandCallback)
            m_commandCallback();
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

bool oscquery_mirror_protocol::on_BinaryWSMessage(
    oscquery_mirror_protocol::connection_handler hdl, const std::string& message)
{
  auto handler
      = [this](const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName& ip) {
    this->on_OSCMessage(m, ip);
  };
  osc::listener<decltype(handler)> h{handler};
  // TODO use proper ip / port
  h.ProcessPacket(message.data(), message.size(), {});

  return {};
}

void load_oscquery_device(net::device_base& dev, std::string json)
{
  rapidjson::Document doc;
  doc.Parse(json.c_str());
  if(!doc.HasParseError())
    json_parser::parse_namespace(dev.get_root_node(), doc);
}
}
