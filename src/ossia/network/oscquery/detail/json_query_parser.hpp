#pragma once
#include <ossia/network/oscquery/detail/json_parser.hpp>
#include <ossia/network/oscquery/detail/json_writer.hpp>
#include <ossia/network/oscquery/detail/outbound_visitor.hpp>
#include <ossia/network/oscquery/oscquery_client.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
namespace ossia::oscquery
{

/**
 * @brief OSCQuery JSON query-answering logic.
 *
 * Used by the server to answer client requests.
 */
struct json_query_answerer
{
  template <typename Protocol>
  auto operator()(
      Protocol& proto, const typename Protocol::connection_handler& hdl,
      const rapidjson::Document& doc)
  {
    auto& dev = proto.get_device();
    auto& root = proto.get_device().get_root_node();

    // [ { "/addr/val" : 123 } ] or { "/addr/val": 123 }
    if(doc.IsArray())
    {
      const auto& arr = doc.GetArray();
      for(const auto& e : arr)
      {
        json_parser::parse_parameter_value(root, e, dev, proto.get_apply_access());
      }
    }
    else
    {
      switch(json_parser::message_type(doc))
      {
        case message_type::StartOscStreaming:
          handle_start_streaming(proto, hdl, doc);
          break;
        case message_type::Listen:
          handle_listen(proto, hdl, doc);
          break;
        case message_type::Ignore:
          handle_ignore(proto, hdl, doc);
          break;
        default:
          json_parser::parse_parameter_value(root, doc, dev, proto.get_apply_access());
          break;
      }
    }
    return rapidjson::StringBuffer{};
  }

  template <typename Protocol>
  static json_writer::string_t handle_start_streaming(
      Protocol& proto, const oscquery_server_protocol::connection_handler& hdl,
      const rapidjson::Document& doc)
  {
    auto m = doc.FindMember("DATA");
    if(m == doc.MemberEnd())
      return {};
    if(!m->value.IsObject())
      return {};
    auto obj = m->value.GetObject();
    auto remote_server_port_it = obj.FindMember(detail::local_server_port().data());
    auto remote_sender_port_it = obj.FindMember(detail::local_sender_port().data());

    if(remote_server_port_it == obj.MemberEnd())
      return {};
    if(!remote_server_port_it->value.IsInt())
      return {};

    int remote_server = remote_server_port_it->value.GetInt();
    int remote_sender = 0;
    // Not a UDP port: cut to 16 bits, 66770 would be 1234
    if(remote_server < 1 || remote_server > 65535)
      return {};

    if(remote_sender_port_it != obj.MemberEnd())
    {
      if(remote_sender_port_it->value.IsInt())
      {
        remote_sender = remote_sender_port_it->value.GetInt();
        if(remote_sender < 1 || remote_sender > 65535)
          remote_sender = 0;
      }
    }

    return open_osc_sender(proto, hdl, remote_server, remote_sender);
  }

  static std::string stream_ping_payload(uint32_t n)
  {
    return "START_OSC_STREAMING " + std::to_string(n);
  }

  //! The pong of a stream that starts is waited for this long; then what
  //! waits for it goes over the WebSocket, and a later pong starts again
  static constexpr std::chrono::milliseconds stream_pong_timeout{1000};

  //! With the clients locked
  template <typename Protocol, typename Client>
  static void start_stream(Protocol& proto, Client& clt)
  {
    clt.osc_ready = false;
    clt.ws_since_ping = false;
    clt.stream_ping++;
    clt.pending.prepare();
    if(!proto.m_websocketServer->ping(
           clt.connection, stream_ping_payload(clt.stream_ping), stream_pong_timeout))
    {
      clt.osc_ready = true;
      send_pending_over_osc(clt);
    }
  }

  //! With the clients locked
  template <typename Client>
  static void send_pending_over_osc(Client& clt)
  {
    clt.pending.drain([&](const char* data, std::size_t sz) { clt.write_osc(data, sz); });
    clt.pending.release();
  }

  //! With the clients locked; before a value goes over the WebSocket of a
  //! client whose stream starts: what waits goes before it, and the next pong
  //! starts again
  template <typename Protocol, typename Client>
  static void pending_to_websocket(Protocol& proto, Client& clt)
  {
    if(!clt.has_osc_sender() || clt.osc_ready)
      return;
    clt.pending.drain([&](const char* data, std::size_t sz) {
      proto.m_websocketServer->send_binary_message(
          clt.connection, std::string_view{data, sz});
    });
    clt.ws_since_ping = true;
  }

  template <typename Protocol>
  static void
  on_pong(Protocol& proto, const typename Protocol::connection_handler& hdl,
          std::string_view payload, bool answered)
  {
    std::lock_guard lock{proto.m_clientsMutex};
    for(auto& clt : proto.m_clients)
    {
      if(!(*clt == hdl))
        continue;
      if(!clt->has_osc_sender() || clt->osc_ready
         || payload != stream_ping_payload(clt->stream_ping))
        return;
      if(!answered)
        pending_to_websocket(proto, *clt);
      else if(clt->ws_since_ping)
        start_stream(proto, *clt);
      else
      {
        clt->osc_ready = true;
        send_pending_over_osc(*clt);
      }
      return;
    }
  }

  template <typename Protocol>
  static json_writer::string_t open_osc_sender(
      Protocol& proto, const typename Protocol::connection_handler& hdl, int port,
      int remotePort)
  {
    // The client's OSC sender is part of the m_clients set, which is guarded
    // by m_clientsMutex (push() reads client.sender under that lock). Set it up
    // while holding the same lock so we don't race the producer thread, and so
    // the client cannot be removed between lookup and use (find_client alone
    // releases the lock before returning a raw pointer).
    std::lock_guard lock{proto.m_clientsMutex};

    auto it = std::find_if(
        proto.m_clients.begin(), proto.m_clients.end(),
        [&](const auto& clt) { return *clt == hdl; });

    if(it == proto.m_clients.end())
    {
      // It's an http-connecting client - we can't open a streaming connection
      // to it
      throw bad_request_error{"Client not found"};
    }

    if(port != 0)
    {
      // Then we set-up the sender
      (*it)->open_osc_sender(proto, port);
      start_stream(proto, **it);
      if(remotePort != 0)
      {
        (*it)->remote_sender_port = remotePort;
      }
    }

    return {};
  }

  template <typename Protocol>
  static json_writer::string_t handle_listen(
      Protocol& proto, const typename Protocol::connection_handler& hdl,
      const rapidjson::Document& doc)
  {
    ossia::net::tree_reading reading{proto.get_device()};
    // First we find for a corresponding client
    auto clt = proto.find_client(hdl);

    if(!clt)
      throw bad_request_error{"Client not found"};

    auto m = doc.FindMember("DATA");
    if(m == doc.MemberEnd())
      return {};

    auto nodes = ossia::net::find_nodes(
        proto.get_device().get_root_node(), m->value.GetString());
    for(auto n : nodes)
    {
      clt->start_listen(n->osc_address(), n->get_parameter());
    }
    return {};
  }

  template <typename Protocol>
  static json_writer::string_t handle_ignore(
      Protocol& proto, const typename Protocol::connection_handler& hdl,
      const rapidjson::Document& doc)
  {
    ossia::net::tree_reading reading{proto.get_device()};
    // First we find for a corresponding client
    auto clt = proto.find_client(hdl);

    if(!clt)
      throw bad_request_error{"Client not found"};

    auto m = doc.FindMember("DATA");
    if(m == doc.MemberEnd())
      return {};

    auto nodes = ossia::net::find_nodes(
        proto.get_device().get_root_node(), m->value.GetString());
    for(auto n : nodes)
    {
      clt->stop_listen(n->osc_address());
    }
    return {};
  }
};
}
