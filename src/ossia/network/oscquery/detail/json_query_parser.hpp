#pragma once
#include <ossia/network/oscquery/detail/json_parser.hpp>
#include <ossia/network/oscquery/detail/json_writer.hpp>
#include <ossia/network/oscquery/detail/outbound_visitor.hpp>
#include <ossia/network/oscquery/oscquery_client.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>

#include <algorithm>
#include <mutex>
#include <vector>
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

  template <typename Protocol>
  static json_writer::string_t open_osc_sender(
      Protocol& proto, const typename Protocol::connection_handler& hdl, int port,
      int remotePort)
  {
    // First we find for a corresponding client
    auto clt = proto.find_client(hdl);

    if(!clt)
    {
      // It's an http-connecting client - we can't open a streaming connection
      // to it
      throw bad_request_error{"Client not found"};
    }

    if(port != 0)
    {
      // Then we set-up the sender
      clt->open_osc_sender(proto, port);
      if(remotePort != 0)
      {
        clt->remote_sender_port = remotePort;
      }
    }

    return {};
  }

  template <typename Protocol>
  static json_writer::string_t handle_listen(
      Protocol& proto, const typename Protocol::connection_handler& hdl,
      const rapidjson::Document& doc)
  {
    auto nodes = nodes_of(proto, doc);

    // Under the lock of the clients: stop() frees them under it, and the
    // client found lives until the LISTEN is applied
    std::lock_guard lock{proto.m_clientsMutex};
    auto it = std::find_if(
        proto.m_clients.begin(), proto.m_clients.end(),
        [&](const auto& clt) { return *clt == hdl; });
    if(it == proto.m_clients.end())
      throw bad_request_error{"Client not found"};

    for(auto n : nodes)
    {
      (*it)->start_listen(n->osc_address(), n->get_parameter());
    }
    return {};
  }

  template <typename Protocol>
  static json_writer::string_t handle_ignore(
      Protocol& proto, const typename Protocol::connection_handler& hdl,
      const rapidjson::Document& doc)
  {
    auto nodes = nodes_of(proto, doc);

    // Under the lock of the clients, as handle_listen
    std::lock_guard lock{proto.m_clientsMutex};
    auto it = std::find_if(
        proto.m_clients.begin(), proto.m_clients.end(),
        [&](const auto& clt) { return *clt == hdl; });
    if(it == proto.m_clients.end())
      throw bad_request_error{"Client not found"};

    for(auto n : nodes)
    {
      (*it)->stop_listen(n->osc_address());
    }
    return {};
  }

  // The nodes a LISTEN or an IGNORE names in DATA. Found before the lock of
  // the clients is taken: the search walks the tree under its own locks.
  template <typename Protocol>
  static std::vector<ossia::net::node_base*>
  nodes_of(Protocol& proto, const rapidjson::Document& doc)
  {
    auto m = doc.FindMember("DATA");
    if(m == doc.MemberEnd())
      return {};
    return ossia::net::find_nodes(
        proto.get_device().get_root_node(), m->value.GetString());
  }
};
}
