#pragma once
#include <ossia/network/oscquery/detail/attributes.hpp>
#include <ossia/network/oscquery/detail/json_reader_detail.hpp>
#include <ossia/network/oscquery/host_info.hpp>

#include <memory>

namespace ossia::oscquery
{
//! Functions to parse replies to OSCQuery json requests
struct OSSIA_EXPORT json_parser
{
  static std::shared_ptr<rapidjson::Document> parse(const std::string& message);
  static std::shared_ptr<rapidjson::Document> parse(const char* data, std::size_t N);

  static int get_port(const rapidjson::Value& obj);

  static ossia::oscquery::message_type message_type(const rapidjson::Value& obj);

  static host_info parse_host_info(const rapidjson::Value& obj);
  static void parse_namespace(ossia::net::node_base& root, const rapidjson::Value& obj);
  static void parse_value(ossia::net::parameter_base& addr, const rapidjson::Value& obj);
  static void parse_parameter_value(
      ossia::net::node_base& root, const rapidjson::Value& obj,
      ossia::net::device_base& dev);
  //! With apply_access, a value for a read-only parameter is ignored
  static void parse_parameter_value(
      ossia::net::node_base& root, const rapidjson::Value& obj,
      ossia::net::device_base& dev, bool apply_access);
  //! What obj gives for the type of addr; its current value where obj does
  //! not have that type
  static ossia::value
  value_for(const ossia::net::parameter_base& addr, const rapidjson::Value& obj);
  //! The value obj holds, whatever its type
  static ossia::value read_any_value(const rapidjson::Value& obj);
  static void parse_path_added(
      ossia::net::node_base& map, const std::string& full_path,
      const rapidjson::Value& obj);
  static void parse_path_removed(
      ossia::net::node_base& map, const rapidjson::Value& obj,
      bool zombie_on_removed = true);
  static void
  parse_path_renamed(ossia::net::node_base& map, const rapidjson::Value& obj);
  static void
  parse_path_changed(ossia::net::node_base& map, const rapidjson::Value& mess);
  static void parse_attributes_changed(
      ossia::net::node_base& map, const rapidjson::Value& obj,
      ossia::net::parameter_base*& request_value);
};
}
