#pragma once
#include <ossia/network/base/message_origin_identifier.hpp>
#include <ossia/network/osc/detail/osc_receive.hpp>
#include <ossia/network/oscquery/detail/json_parser.hpp>
#include <ossia/network/oscquery/detail/json_writer.hpp>
#include <ossia/network/oscquery/detail/outbound_visitor.hpp>
#include <ossia/network/oscquery/oscquery_client.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
namespace ossia::oscquery
{

//! A value a client writes as JSON, {"/address": value}: applied as its OSC
//! messages are, with the client it comes from. With apply_access, a
//! read-only parameter is not written.
struct json_client_value_applier
{
  ossia::net::message_origin_identifier id;
  std::string_view address;
  const rapidjson::Value& value;
  bool apply_access{};

  bool writable(const ossia::net::parameter_base& param) const noexcept
  {
    return !apply_access || param.get_access() != ossia::access_mode::GET;
  }

  void on_listened_value(
      ossia::net::parameter_base& param, ossia::net::device_base& dev,
      ossia::net::network_logger&)
  {
    on_value(param, dev);
  }

  void on_value(ossia::net::parameter_base& param, ossia::net::device_base& dev)
  {
    if(writable(param))
      dev.apply_incoming_message(id, param, json_parser::value_for(param, value));
  }

  void on_value_quiet(ossia::net::parameter_base& param, ossia::net::device_base& dev)
  {
    if(writable(param))
      dev.apply_incoming_message_quiet(id, param, json_parser::value_for(param, value));
  }

  void on_unhandled(ossia::net::device_base& dev)
  {
    dev.on_unhandled_message(std::string(address), json_parser::read_any_value(value));
  }

  void log(ossia::net::network_logger&) { }
};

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
    // [ { "/addr/val" : 123 } ] or { "/addr/val": 123 }
    if(doc.IsArray())
    {
      const auto& arr = doc.GetArray();
      for(const auto& e : arr)
      {
        write_values(proto, hdl, e);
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
          write_values(proto, hdl, doc);
          break;
      }
    }
    return rapidjson::StringBuffer{};
  }

  // The values of an object, by address: each goes the way of an OSC message
  // of that client. It is not sent back to it, and it reaches the other
  // clients when the device echoes.
  template <typename Protocol>
  static void write_values(
      Protocol& proto, const typename Protocol::connection_handler& hdl,
      const rapidjson::Value& obj)
  {
    if(!obj.IsObject())
      return;
    const ossia::net::message_origin_identifier id{
        proto, (uintptr_t)hdl.lock().get()};
    for(auto it = obj.MemberBegin(), end = obj.MemberEnd(); it != end; ++it)
    {
      const auto address = get_string_view(it->name);
      if(address.empty() || address[0] != '/')
      {
        proto.get_device().on_unhandled_message(
            std::string(address), json_parser::read_any_value(it->value));
        continue;
      }
      ossia::net::on_input_message<true>(
          address,
          json_client_value_applier{id, address, it->value, proto.get_apply_access()},
          proto.m_listening, proto.get_device(), proto.m_logger);
    }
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
