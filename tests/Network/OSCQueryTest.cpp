// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "TestUtils.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/context.hpp>
#include <ossia/network/oscquery/detail/json_parser.hpp>
#include <ossia/network/oscquery/detail/json_writer.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/network/http/http_client.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>

#include <spdlog/sinks/ostream_sink.h>

#include "include_catch.hpp"

#include <iostream>
#include <sstream>

using namespace ossia;
using namespace ossia::net;
TEST_CASE("test_oscquery", "test_oscquery")
{
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1234, 5678};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};
  TestDeviceRef d{serv};
  auto& dev = d.device;

  auto& n = find_or_create_node(serv, "/main");
  auto a = n.create_parameter(ossia::val_type::FLOAT);

  a->push_value(6.5);

  n.set(access_mode_attribute{}, access_mode::GET);
  n.set(bounding_mode_attribute{}, bounding_mode::FOLD);
  n.set(domain_attribute{}, make_domain(-10., 10.));
  n.set(default_value_attribute{}, ossia::value(0.));
  n.set(tags_attribute{}, tags{"fancy", "wow", "1234"});
  n.set(refresh_rate_attribute{}, 100);
  n.set(value_step_size_attribute{}, 0.5);
  n.set(repetition_filter_attribute{}, repetition_filter::ON);
  n.set(critical_attribute{}, true);
  n.set(unit_attribute{}, meter_per_second_u{});
  n.set(priority_attribute{}, 50);
  n.set(description_attribute{}, "Such a fancy node?! Incredible! すごい!!");
  n.set(app_name_attribute{}, "AppName");
  n.set(app_version_attribute{}, "1.0.0");
  n.set(app_creator_attribute{}, "Lelouch vi Brittania");

  // Node -> json
  auto str = ossia::oscquery::json_writer::query_namespace(dev);
  std::cerr << str.GetString() << std::endl;

  // Clear the device
  dev.clear_children();

  // Parse json
  rapidjson::Document doc;
  doc.Parse(str.GetString());

  // Json -> node
  ossia::oscquery::json_parser::parse_namespace(dev, doc);

  {
    auto node = find_node(dev, "/main");
    REQUIRE(node);
    auto& n = *node;

    REQUIRE((bool)get_access_mode(n));
    REQUIRE(*get_access_mode(n) == access_mode::GET);

    REQUIRE((bool)get_bounding_mode(n));
    REQUIRE(*get_bounding_mode(n) == bounding_mode::FOLD);

    REQUIRE((bool)get_domain(n));
    REQUIRE(get_domain(n) == make_domain(-10., 10.));

    REQUIRE((bool)get_default_value(n));
    REQUIRE(*get_default_value(n) == ossia::value(0));

    tags the_tags{"fancy", "wow", "1234"};
    REQUIRE((bool)get_tags(n));
    REQUIRE(*get_tags(n) == the_tags);

    REQUIRE((bool)get_refresh_rate(n));
    REQUIRE(*get_refresh_rate(n) == 100);

    REQUIRE((bool)get_value_step_size(n));
    REQUIRE(*get_value_step_size(n) == 0.5);

    REQUIRE(get_repetition_filter(n));
    REQUIRE(get_repetition_filter(n) == repetition_filter::ON);

    REQUIRE(get_critical(n));

    REQUIRE((bool)get_unit(n));
    REQUIRE(get_unit(n) == ossia::unit_t(meter_per_second_u{}));

    REQUIRE((bool)get_priority(n));
    REQUIRE(*get_priority(n) == 50.f);

    REQUIRE((bool)get_description(n));
    REQUIRE(
        *get_description(n) == std::string("Such a fancy node?! Incredible! すごい!!"));

    REQUIRE((bool)get_app_name(n));
    REQUIRE(*get_app_name(n) == std::string("AppName"));

    REQUIRE((bool)get_app_version(n));
    REQUIRE(*get_app_version(n) == std::string("1.0.0"));

    REQUIRE((bool)get_app_creator(n));
    REQUIRE(*get_app_creator(n) == std::string("Lelouch vi Brittania"));
  }
}

TEST_CASE("test_oscquery_unit_1", "test_oscquery_unit_1")
{
  generic_device serv{"A"};

  ossia::create_parameter(serv, "/main", "color.hsv");

  // Node -> json
  auto str = ossia::oscquery::json_writer::query_namespace(serv);
  std::cerr << str.GetString() << std::endl;

  // Clear the device
  serv.clear_children();

  // Parse json
  rapidjson::Document doc;
  doc.Parse(str.GetString());

  // Json -> node
  ossia::oscquery::json_parser::parse_namespace(serv, doc);

  {
    auto node = find_node(serv, "/main");
    REQUIRE(node);
    auto& n = *node;

    REQUIRE((bool)get_unit(n));
    REQUIRE(get_unit(n) == ossia::unit_t(hsv_u{}));
  }
}

TEST_CASE("test_oscquery_unit_2", "test_oscquery_unit_2")
{
  generic_device serv{"A"};

  ossia::create_parameter(serv, "/main", "centimeter");

  // Node -> json
  auto str = ossia::oscquery::json_writer::query_namespace(serv);
  std::cerr << str.GetString() << std::endl;

  // Clear the device
  serv.clear_children();

  // Parse json
  rapidjson::Document doc;
  doc.Parse(str.GetString());

  // Json -> node
  ossia::oscquery::json_parser::parse_namespace(serv, doc);

  {
    auto node = find_node(serv, "/main");
    REQUIRE(node);
    auto& n = *node;

    REQUIRE((bool)get_unit(n));
    REQUIRE(get_unit(n) == ossia::unit_t(centimeter_u{}));
  }
}

TEST_CASE("test_oscquery_unit_3", "test_oscquery_unit_3")
{
  generic_device serv{"A"};

  ossia::create_parameter(serv, "/main", "blob");

  // Node -> json
  auto str = ossia::oscquery::json_writer::query_namespace(serv);
  std::cerr << str.GetString() << std::endl;

  // Clear the device
  serv.clear_children();

  // Parse json
  rapidjson::Document doc;
  doc.Parse(str.GetString());

  // Json -> node
  ossia::oscquery::json_parser::parse_namespace(serv, doc);

  {
    auto node = find_node(serv, "/main");
    REQUIRE(node);
    auto& n = *node;

    REQUIRE((bool)get_extended_type(n));
    REQUIRE(get_extended_type(n) == ossia::generic_buffer_type());
  }
}

TEST_CASE("test_json_impulse", "test_json_impulse")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  auto json = oscquery::json_writer{}.query_namespace(dev.impulse_addr->get_node());
  {
    rapidjson::Document doc;
    doc.Parse(json.GetString());
    REQUIRE(doc.IsObject());
    REQUIRE(doc.HasMember("TYPE"));
    REQUIRE(doc.HasMember("VALUE"));
    REQUIRE(doc["TYPE"].IsString());
    REQUIRE(doc["TYPE"].GetString() == "I"s);

    if(doc["VALUE"].IsArray())
    {
      REQUIRE(doc["VALUE"].GetArray().Size() == 1);
      REQUIRE(doc["VALUE"][0].IsNull());
    }
    else
    {
      REQUIRE(doc["VALUE"].IsNull());
    }
  }
}

TEST_CASE("test_json_bool", "test_json_bool")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  {
    dev.bool_addr->push_value(false);
    auto json = oscquery::json_writer{}.query_namespace(dev.bool_addr->get_node());
    std::cerr << json.GetString();
    {
      rapidjson::Document doc;
      doc.Parse(json.GetString());
      REQUIRE(doc.IsObject());
      REQUIRE(doc.HasMember("TYPE"));
      REQUIRE(doc.HasMember("VALUE"));
      REQUIRE(doc["TYPE"].IsString());
      REQUIRE(doc["TYPE"].GetString() == "F"s);

      if(doc["VALUE"].IsArray())
      {
        REQUIRE(doc["VALUE"].GetArray().Size() == 1);
        REQUIRE(doc["VALUE"][0].IsBool());
        REQUIRE(doc["VALUE"][0].GetBool() == false);
      }
      else
      {
        REQUIRE(doc["VALUE"].IsBool());
        REQUIRE(doc["VALUE"].GetBool() == false);
      }
    }
  }
  {
    dev.bool_addr->push_value(true);
    auto json = oscquery::json_writer{}.query_namespace(dev.bool_addr->get_node());
    std::cerr << json.GetString();
    {
      rapidjson::Document doc;
      doc.Parse(json.GetString());
      REQUIRE(doc.IsObject());
      REQUIRE(doc.HasMember("TYPE"));
      REQUIRE(doc.HasMember("VALUE"));
      REQUIRE(doc["TYPE"].IsString());
      REQUIRE(doc["TYPE"].GetString() == "T"s);

      if(doc["VALUE"].IsArray())
      {
        REQUIRE(doc["VALUE"].GetArray().Size() == 1);
        REQUIRE(doc["VALUE"][0].IsBool());
        REQUIRE(doc["VALUE"][0].GetBool() == true);
      }
      else
      {
        REQUIRE(doc["VALUE"].IsBool());
        REQUIRE(doc["VALUE"].GetBool() == true);
      }
    }
  }
}

TEST_CASE("test_json_int", "test_json_int")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  dev.int_addr->push_value(1234);
  auto json = oscquery::json_writer{}.query_namespace(dev.int_addr->get_node());
  std::cerr << json.GetString();
  {
    rapidjson::Document doc;
    doc.Parse(json.GetString());
    REQUIRE(doc.IsObject());
    REQUIRE(doc.HasMember("TYPE"));
    REQUIRE(doc.HasMember("VALUE"));
    REQUIRE(doc["TYPE"].IsString());
    REQUIRE(doc["TYPE"].GetString() == "i"s);

    if(doc["VALUE"].IsArray())
    {
      REQUIRE(doc["VALUE"].GetArray().Size() == 1);
      REQUIRE(doc["VALUE"][0].IsInt());
      REQUIRE(doc["VALUE"][0].GetInt() == 1234);
    }
    else
    {
      REQUIRE(doc["VALUE"].IsInt());
      REQUIRE(doc["VALUE"].GetInt() == 1234);
    }
  }
}

TEST_CASE("test_json_float", "test_json_float")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  dev.float_addr->push_value(1234.f);
  auto json = oscquery::json_writer{}.query_namespace(dev.float_addr->get_node());
  std::cerr << json.GetString();
  {
    rapidjson::Document doc;
    doc.Parse(json.GetString());
    REQUIRE(doc.IsObject());
    REQUIRE(doc.HasMember("TYPE"));
    REQUIRE(doc.HasMember("VALUE"));
    REQUIRE(doc["TYPE"].IsString());
    REQUIRE(doc["TYPE"].GetString() == "f"s);

    if(doc["VALUE"].IsArray())
    {
      REQUIRE(doc["VALUE"].GetArray().Size() == 1);
      REQUIRE(doc["VALUE"][0].IsFloat());
      REQUIRE(doc["VALUE"][0].GetFloat() == 1234.f);
    }
    else
    {
      REQUIRE(doc["VALUE"].IsFloat());
      REQUIRE(doc["VALUE"].GetFloat() == 1234.f);
    }
  }
}

TEST_CASE("test_json_string", "test_json_string")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  dev.string_addr->push_value("hello world");
  auto json = oscquery::json_writer{}.query_namespace(dev.string_addr->get_node());
  std::cerr << json.GetString();
  {
    rapidjson::Document doc;
    doc.Parse(json.GetString());
    REQUIRE(doc.IsObject());
    REQUIRE(doc.HasMember("TYPE"));
    REQUIRE(doc.HasMember("VALUE"));
    REQUIRE(doc["TYPE"].IsString());
    REQUIRE(doc["TYPE"].GetString() == "s"s);

    if(doc["VALUE"].IsArray())
    {
      REQUIRE(doc["VALUE"].GetArray().Size() == 1);
      REQUIRE(doc["VALUE"][0].IsString());
      REQUIRE(doc["VALUE"][0].GetString() == "hello world"s);
    }
    else
    {
      REQUIRE(doc["VALUE"].IsString());
      REQUIRE(doc["VALUE"].GetString() == "hello world"s);
    }
  }
}

TEST_CASE("test_json_vec2f", "test_json_vec2f")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  dev.vec2f_addr->push_value(ossia::make_vec(123, 456));
  auto json = oscquery::json_writer{}.query_namespace(dev.vec2f_addr->get_node());
  std::cerr << json.GetString();
  {
    rapidjson::Document doc;
    doc.Parse(json.GetString());
    REQUIRE(doc.IsObject());
    REQUIRE(doc.HasMember("TYPE"));
    REQUIRE(doc.HasMember("VALUE"));
    REQUIRE(doc["TYPE"].IsString());
    REQUIRE(doc["TYPE"].GetString() == "ff"s);

    REQUIRE(doc["VALUE"].IsArray());
    REQUIRE(doc["VALUE"].GetArray().Size() == 2);
    REQUIRE(doc["VALUE"][0].IsFloat());
    REQUIRE(doc["VALUE"][0].GetFloat() == 123.f);
    REQUIRE(doc["VALUE"][1].IsFloat());
    REQUIRE(doc["VALUE"][1].GetFloat() == 456.f);
  }
}

TEST_CASE("test_json_vec3f", "test_json_vec3f")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  dev.vec3f_addr->push_value(ossia::make_vec(123, 456, 789));
  auto json = oscquery::json_writer{}.query_namespace(dev.vec3f_addr->get_node());
  std::cerr << json.GetString();
  {
    rapidjson::Document doc;
    doc.Parse(json.GetString());
    REQUIRE(doc.IsObject());
    REQUIRE(doc.HasMember("TYPE"));
    REQUIRE(doc.HasMember("VALUE"));
    REQUIRE(doc["TYPE"].IsString());
    REQUIRE(doc["TYPE"].GetString() == "fff"s);

    REQUIRE(doc["VALUE"].IsArray());
    REQUIRE(doc["VALUE"].GetArray().Size() == 3);
    REQUIRE(doc["VALUE"][0].IsFloat());
    REQUIRE(doc["VALUE"][0].GetFloat() == 123.f);
    REQUIRE(doc["VALUE"][1].IsFloat());
    REQUIRE(doc["VALUE"][1].GetFloat() == 456.f);
    REQUIRE(doc["VALUE"][2].IsFloat());
    REQUIRE(doc["VALUE"][2].GetFloat() == 789.f);
  }
}

TEST_CASE("test_json_vec4f", "test_json_vec4f")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  dev.vec4f_addr->push_value(ossia::make_vec(123, 456, 789, 10));
  auto json = oscquery::json_writer{}.query_namespace(dev.vec4f_addr->get_node());
  std::cerr << json.GetString();
  {
    rapidjson::Document doc;
    doc.Parse(json.GetString());
    REQUIRE(doc.IsObject());
    REQUIRE(doc.HasMember("TYPE"));
    REQUIRE(doc.HasMember("VALUE"));
    REQUIRE(doc["TYPE"].IsString());
    REQUIRE(doc["TYPE"].GetString() == "ffff"s);

    REQUIRE(doc["VALUE"].IsArray());
    REQUIRE(doc["VALUE"].GetArray().Size() == 4);
    REQUIRE(doc["VALUE"][0].IsFloat());
    REQUIRE(doc["VALUE"][0].GetFloat() == 123.f);
    REQUIRE(doc["VALUE"][1].IsFloat());
    REQUIRE(doc["VALUE"][1].GetFloat() == 456.f);
    REQUIRE(doc["VALUE"][2].IsFloat());
    REQUIRE(doc["VALUE"][2].GetFloat() == 789.f);
    REQUIRE(doc["VALUE"][3].IsFloat());
    REQUIRE(doc["VALUE"][3].GetFloat() == 10.f);
  }
}

TEST_CASE("test_json_list", "test_json_list")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  dev.tuple_addr->push_value(std::vector<ossia::value>{
      1.234, "foobar", std::vector<ossia::value>{45, 43}, std::vector<ossia::value>{}});
  auto json = oscquery::json_writer{}.query_namespace(dev.tuple_addr->get_node());
  std::cerr << json.GetString();
  {
    rapidjson::Document doc;
    doc.Parse(json.GetString());
    REQUIRE(doc.IsObject());
    REQUIRE(doc.HasMember("TYPE"));
    REQUIRE(doc.HasMember("VALUE"));
    REQUIRE(doc["TYPE"].IsString());
    REQUIRE(doc["TYPE"].GetString() == "fs[ii][]"s);

    REQUIRE(doc["VALUE"].IsArray());
    REQUIRE(doc["VALUE"].GetArray().Size() == 4);
    REQUIRE(doc["VALUE"][0].IsFloat());
    REQUIRE(doc["VALUE"][0].GetFloat() == 1.234f);
    REQUIRE(doc["VALUE"][1].IsString());
    REQUIRE(doc["VALUE"][1].GetString() == "foobar"s);
    REQUIRE(doc["VALUE"][2].IsArray());
    REQUIRE(doc["VALUE"][2].GetArray().Size() == (unsigned int)2);
    REQUIRE(doc["VALUE"][2][0].GetInt() == 45);
    REQUIRE(doc["VALUE"][2][1].GetInt() == 43);
    REQUIRE(doc["VALUE"][3].IsArray());
    REQUIRE(doc["VALUE"][3].GetArray().Size() == (unsigned int)0);
  }
}
TEST_CASE("test_json_rgba8", "test_json_rgba8")
{
  /*
      using namespace std::literals;
      generic_device serv{"foo"};
      TestDeviceRef dev{serv};

      dev.vec4f_addr->push_value(ossia::rgba8_u{});
      dev.vec4f_addr->push_value(ossia::make_vec(123, 456, 789, 10));
      auto json = oscquery::json_writer{}.query_namespace(dev.int_addr->get_node());
      std::cerr << json.GetString();
      {
        rapidjson::Document doc;
        doc.Parse(json.GetString());
        REQUIRE(doc.IsObject());
        REQUIRE(doc.HasMember("TYPE"));
        REQUIRE(doc.HasMember("VALUE"));
        REQUIRE(doc["TYPE"].IsString());
        REQUIRE(doc["TYPE"].GetString() == "ffff"s);

        REQUIRE(doc["VALUE"].IsArray());
        REQUIRE(doc["VALUE"].GetArray().Size() == 4);
        REQUIRE(doc["VALUE"][0].IsFloat());
        REQUIRE(doc["VALUE"][0].GetFloat() == 123.f);
        REQUIRE(doc["VALUE"][1].IsFloat());
        REQUIRE(doc["VALUE"][1].GetFloat() == 456.f);
        REQUIRE(doc["VALUE"][2].IsFloat());
        REQUIRE(doc["VALUE"][2].GetFloat() == 789.f);
        REQUIRE(doc["VALUE"][3].IsFloat());
        REQUIRE(doc["VALUE"][3].GetFloat() == 10.f);
      }
      */
}

TEST_CASE("test_json_unit_float", "test_json_unit_float")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  dev.float_addr->set_unit(ossia::midigain_u{});
  dev.float_addr->push_value(100);
  auto json = oscquery::json_writer{}.query_namespace(dev.float_addr->get_node());
  std::cerr << json.GetString();
  {
    rapidjson::Document doc;
    doc.Parse(json.GetString());
    REQUIRE(doc.IsObject());
    REQUIRE(doc.HasMember("TYPE"));
    REQUIRE(doc.HasMember("VALUE"));
    REQUIRE(doc["TYPE"].IsString());
    REQUIRE(doc["TYPE"].GetString() == "f"s);

    if(doc["VALUE"].IsArray())
    {
      REQUIRE(doc["VALUE"].GetArray().Size() == 1);
      REQUIRE(doc["VALUE"][0].IsFloat());
      REQUIRE(doc["VALUE"][0].GetFloat() == 100.f);
    }
    else
    {
      REQUIRE(doc["VALUE"].IsFloat());
      REQUIRE(doc["VALUE"].GetFloat() == 100.f);
    }

    REQUIRE(doc.HasMember("UNIT"));
    REQUIRE(doc["UNIT"].IsArray());
    REQUIRE(doc["UNIT"].GetArray()[0].GetString() == "gain.midigain"s);
  }
}

TEST_CASE("test_json_unit_vec3", "test_json_unit_vec3")
{
  using namespace std::literals;
  generic_device serv{"foo"};
  TestDeviceRef dev{serv};

  dev.vec3f_addr->set_unit(ossia::cartesian_3d_u{});
  dev.vec3f_addr->push_value(ossia::make_vec(1., 2., 3.));
  auto json = oscquery::json_writer{}.query_namespace(dev.vec3f_addr->get_node());
  std::cerr << json.GetString();
  {
    rapidjson::Document doc;
    doc.Parse(json.GetString());
    REQUIRE(doc.IsObject());
    REQUIRE(doc.HasMember("TYPE"));
    REQUIRE(doc.HasMember("VALUE"));
    REQUIRE(doc["TYPE"].IsString());
    REQUIRE(doc["TYPE"].GetString() == "fff"s);

    REQUIRE(doc["VALUE"].IsArray());
    REQUIRE(doc["VALUE"].GetArray().Size() == 3);
    REQUIRE(doc["VALUE"][0].IsFloat());
    REQUIRE(doc["VALUE"][0].GetFloat() == 1.f);
    REQUIRE(doc["VALUE"][1].IsFloat());
    REQUIRE(doc["VALUE"][1].GetFloat() == 2.f);
    REQUIRE(doc["VALUE"][2].IsFloat());
    REQUIRE(doc["VALUE"][2].GetFloat() == 3.f);

    REQUIRE(doc.HasMember("EXTENDED_TYPE"));
    REQUIRE(doc["EXTENDED_TYPE"].IsArray());
    REQUIRE(doc["EXTENDED_TYPE"].GetArray()[0] == "position.cartesian.x"s);
    REQUIRE(doc["EXTENDED_TYPE"].GetArray()[1] == "position.cartesian.y"s);
    REQUIRE(doc["EXTENDED_TYPE"].GetArray()[2] == "position.cartesian.z"s);
  }
}
TEST_CASE("test_oscquery_http", "test_oscquery_http")
{
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1234, 5678};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};
  TestDeviceRef dev{serv};
  (void)dev;
  ossia::net::parameter_base* a{};
  {
    auto& n = find_or_create_node(serv, "/main");
    a = n.create_parameter(ossia::val_type::FLOAT);

    a->push_value(6);

    n.set(access_mode_attribute{}, access_mode::GET);
    n.set(bounding_mode_attribute{}, bounding_mode::FOLD);
    n.set(domain_attribute{}, make_domain(-10., 10.));
    n.set(default_value_attribute{}, ossia::value(0.));
    n.set(tags_attribute{}, tags{"fancy", "wow", "1234"});
    n.set(refresh_rate_attribute{}, 100);
    n.set(value_step_size_attribute{}, 0.5);
    n.set(repetition_filter_attribute{}, repetition_filter::ON);
    n.set(critical_attribute{}, false);
    n.set(unit_attribute{}, meter_per_second_u{});
    n.set(priority_attribute{}, 50);
    n.set(description_attribute{}, "Such a fancy node?! Incredible! すごい!!");
    n.set(extended_type_attribute{}, "custom");
    n.set(app_name_attribute{}, "AppName");
    n.set(app_version_attribute{}, "1.0.0");
    n.set(app_creator_attribute{}, "Lelouch vi Brittania");
  }

  // HTTP client
  auto http_proto
      = new ossia::oscquery::oscquery_mirror_protocol("http://127.0.0.1:5678", 10000);
  auto http_clt
      = new generic_device{std::unique_ptr<ossia::net::protocol_base>(http_proto), "B"};

  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  http_proto->update(http_clt->get_root_node());

  {
    net::full_parameter_data d;
    d.address = "/float";
    d.set_value(123.f);
    http_proto->push_raw(d);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  // WS client
  auto ws_proto
      = new ossia::oscquery::oscquery_mirror_protocol("ws://127.0.0.1:5678", 10001);
  auto ws_clt
      = new generic_device{std::unique_ptr<ossia::net::protocol_base>(ws_proto), "B"};

  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  ws_proto->update(ws_clt->get_root_node());

  double d{7.8};
  a->push_value(d);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  auto node = find_node(ws_clt->get_root_node(), "/main");
  REQUIRE(node);
  auto param = node->get_parameter();
  REQUIRE(param);
  auto b = param->value();
  ossia::value expected_value{d};

  net::full_parameter_data d2;
  d2.address = "/int";
  d2.set_value(546);
  ws_proto->push_raw(d2);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  delete ws_clt;

  // should use QCOMPARE after device cleaning to avoid hang
  REQUIRE(b == expected_value);
}

TEST_CASE("test_oscquery_critical_http", "test_oscquery_critical_http")
{
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1234, 5678};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};
  TestDeviceRef dev{serv};
  (void)dev;
  ossia::net::parameter_base* a{};
  {
    auto& n = find_or_create_node(serv, "/main");
    a = n.create_parameter(ossia::val_type::FLOAT);
    a->push_value(6);
    n.set(critical_attribute{}, true);
  }

  // HTTP client
  auto http_proto
      = new ossia::oscquery::oscquery_mirror_protocol("http://127.0.0.1:5678", 10000);
  std::unique_ptr<generic_device> http_clt{
      new generic_device{std::unique_ptr<ossia::net::protocol_base>(http_proto), "B"}};

  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  http_proto->update(http_clt->get_root_node());

  auto node = find_node(http_clt->get_root_node(), "/main");
  REQUIRE(node);
  auto param = node->get_parameter();
  REQUIRE(param);
  REQUIRE(param->value().get<float>() == 6.f);

  {
    net::full_parameter_data d;
    d.address = "/main";
    d.set_value(4.5f);
    http_proto->push_raw(
        d); //  no way to send raw OSC through http requests: this will god through the OSC port
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  REQUIRE(a->value().get<float>() == 4.5f);
}

TEST_CASE("test_oscquery_critical_ws", "test_oscquery_critical_ws")
{
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1234, 5678};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};
  TestDeviceRef dev{serv};
  (void)dev;
  ossia::net::parameter_base* a{};
  {
    auto& n = find_or_create_node(serv, "/main");
    a = n.create_parameter(ossia::val_type::FLOAT);
    a->push_value(6);
    n.set(critical_attribute{}, true);
  }

  // WS client
  auto ws_proto
      = new ossia::oscquery::oscquery_mirror_protocol("ws://127.0.0.1:5678", 10001);
  std::unique_ptr<generic_device> ws_clt{
      new generic_device{std::unique_ptr<ossia::net::protocol_base>(ws_proto), "B"}};

  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  ws_proto->update(ws_clt->get_root_node());
  auto node = find_node(ws_clt->get_root_node(), "/main");
  REQUIRE(node);
  auto param = node->get_parameter();
  REQUIRE(param);
  REQUIRE(param->value().get<float>() == 6.f);

  {
    param->push_value(4.5f); // This will god through the WS port
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  // should use QCOMPARE after device cleaning to avoid hang
  REQUIRE(a->value().get<float>() == 4.5f);
}

namespace
{
struct http_ignored
{
  static constexpr int reserve_expect = 65535;
  template <typename T, typename S>
  void operator()(T&, const S&)
  {
  }
};
struct http_error_ignored
{
  template <typename T>
  void operator()(T&)
  {
  }
};

// What the HTTP client logs for GET <path> on host:port
std::string http_client_log(const std::string& host, int port, const std::string& path)
{
  std::ostringstream log;
  auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(log);
  auto& sinks = ossia::logger().sinks();
  sinks.push_back(sink);
  boost::asio::io_context ctx;
  using request = ossia::net::http_get_request<http_ignored, http_error_ignored>;
  std::make_shared<request>(http_ignored{}, http_error_ignored{}, ctx, host, path)
      ->resolve(host, std::to_string(port));
  // Returns once the request has answered or failed; a refused connection
  // takes about 2 s on Windows, whose loopback retries
  ctx.run_for(std::chrono::seconds(30));
  sinks.pop_back();
  return log.str();
}
}

TEST_CASE(
    "test_oscquery_http_client_error_names", "test_oscquery_http_client_error_names")
{
  // An HTTP error says which host and which request it is about
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1246, 5696};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};

  auto status = http_client_log("127.0.0.1", 5696, "/nothing");
  INFO(status);
  REQUIRE(status.find("127.0.0.1:5696/nothing") != std::string::npos);
  REQUIRE(status.find("status code") != std::string::npos);

  // Nothing listens there: the connection is refused
  auto refused = http_client_log("127.0.0.1", 5697, "/?HOST_INFO");
  INFO(refused);
  REQUIRE(refused.find("127.0.0.1:5697/?HOST_INFO") != std::string::npos);
}

// The EXTENSIONS of HOST_INFO, as a mirror connected to a server reads them
static ossia::string_map<bool> host_info_extensions(int ws_port)
{
  auto proto = new ossia::oscquery::oscquery_mirror_protocol(
      "ws://127.0.0.1:" + std::to_string(ws_port), ws_port + 10000);
  generic_device clt{std::unique_ptr<ossia::net::protocol_base>(proto), "B"};
  for(int i = 0; i < 200 && proto->get_host_info().extensions.empty(); i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  return proto->get_host_info().extensions;
}

TEST_CASE(
    "test_oscquery_host_info_extended_type", "test_oscquery_host_info_extended_type")
{
  // The tree is served with EXTENDED_TYPE: HOST_INFO declares it
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1240, 5690};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};
  auto& n = find_or_create_node(serv, "/main");
  n.create_parameter(ossia::val_type::FLOAT);
  n.set(extended_type_attribute{}, "custom");

  auto ext = host_info_extensions(5690);
  REQUIRE(!ext.empty());
  auto it = ext.find("EXTENDED_TYPE");
  REQUIRE(it != ext.end());
  REQUIRE(it->second);
}

TEST_CASE("test_oscquery_host_info_echo", "test_oscquery_host_info_echo")
{
  // ECHO says what the device does: off by default
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1241, 5691};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};
  auto echo = [] {
    auto ext = host_info_extensions(5691);
    auto it = ext.find("ECHO");
    REQUIRE(it != ext.end());
    return it->second;
  };
  REQUIRE(!echo());
  serv.set_echo(true);
  REQUIRE(echo());
  serv.set_echo(false);
  REQUIRE(!echo());
}

TEST_CASE("test_oscquery_host_info_attributes", "test_oscquery_host_info_attributes")
{
  // Every attribute a node is served with is declared in EXTENSIONS
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1242, 5692};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};
  auto& n = find_or_create_node(serv, "/main");
  n.create_parameter(ossia::val_type::FLOAT);
  n.set(refresh_rate_attribute{}, 100);
  n.set(value_step_size_attribute{}, 0.5);
  n.set(priority_attribute{}, 50);
  n.set(repetition_filter_attribute{}, repetition_filter::ON);
  n.set(default_value_attribute{}, ossia::value(0.));
  n.set(app_name_attribute{}, "AppName");

  std::string json = oscquery::json_writer{}.query_namespace(n).GetString();
  rapidjson::Document node;
  node.Parse(json.c_str());
  REQUIRE(!node.HasParseError());

  auto ext = host_info_extensions(5692);
  REQUIRE(!ext.empty());
  for(auto it = node.MemberBegin(); it != node.MemberEnd(); ++it)
  {
    const std::string key = it->name.GetString();
    if(key == "FULL_PATH" || key == "CONTENTS")
      continue;
    INFO(key);
    auto e = ext.find(key);
    REQUIRE(e != ext.end());
    REQUIRE(e->second);
  }
}

TEST_CASE("test_oscquery_list_value", "test_oscquery_list_value")
{
  // Here we check that a nested list is not flatten when sent by OSC
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1234, 5678};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};
  TestDeviceRef dev{serv};
  (void)dev;
  ossia::net::parameter_base* a{};

  auto& n = find_or_create_node(serv, "/main");
  a = n.create_parameter(ossia::val_type::LIST);

  std::vector<ossia::value> val;
  val.push_back(0);
  val.push_back(4.5f);
  val.push_back(false);
  val.push_back(std::vector<ossia::value>{"reg", "fruh", "tot"});
  a->push_value(val);

  // WS client
  auto ws_proto
      = new ossia::oscquery::oscquery_mirror_protocol("ws://127.0.0.1:5678", 10001);
  std::unique_ptr<generic_device> ws_clt{
      new generic_device{std::unique_ptr<ossia::net::protocol_base>(ws_proto), "B"}};

  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  ws_proto->update(ws_clt->get_root_node());
  auto node = find_node(ws_clt->get_root_node(), "/main");
  REQUIRE(node);
  auto param = node->get_parameter();
  REQUIRE(param);
  REQUIRE(param->value().get<std::vector<ossia::value>>() == val);

  val.clear();
  val.push_back(4.5f);
  val.push_back(1);
  val.push_back(false);
  val.push_back(std::vector<ossia::value>{"reg", "fruh", "tot"});

  {
    param->push_value(val); // This will go through the WS port
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  // should use QCOMPARE after device cleaning to avoid hang
  REQUIRE(a->value().get<std::vector<ossia::value>>() == val);
}

TEST_CASE("test_oscquery_dynamic_list_value", "test_oscquery_dynamic_list_value")
{
  std::vector<ossia::value> val{0.1, 0.2};

  // Here we check that a nested list is not flatten when sent by OSC
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1234, 5678};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};

  // WS client
  auto ws_proto
      = new ossia::oscquery::oscquery_mirror_protocol("ws://127.0.0.1:5678", 10001);
  std::unique_ptr<generic_device> ws_clt{
      new generic_device{std::unique_ptr<ossia::net::protocol_base>(ws_proto), "B"}};

  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  auto& n = find_or_create_node(serv, "/dynamic_list");
  ossia::net::parameter_base* a = n.create_parameter(ossia::val_type::LIST);

  a->add_callback([&](const ossia::value& v) { REQUIRE(v == val); });

  std::cerr << " *** updating client *** \n";
  ws_proto->update(ws_clt->get_root_node());
  auto node = find_node(ws_clt->get_root_node(), "/dynamic_list");
  REQUIRE(node);
  auto param = node->get_parameter();
  param->push_value(val);
  REQUIRE(param);
  REQUIRE(param->value().get<std::vector<ossia::value>>() == val);

  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  REQUIRE(a->value().get<std::vector<ossia::value>>() == val);

  val.clear();
  val.push_back(4.5f);
  val.push_back(2.f);

  {
    param->push_value(val); // This will go through the WS port
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(100));

  // should use QCOMPARE after device cleaning to avoid hang
  REQUIRE(a->value().get<std::vector<ossia::value>>() == val);
}

TEST_CASE("test_oscquery_list_to_vec", "test_oscquery_list_to_vec")
{
  // Here we check that the fullpath JSON is correctly parsed
  // and that all mirror parameter value are set correctly
  // with a call to ws_proto->update(...);

  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1234, 5678};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};

  {
    auto p = serv.create_child("list2")->create_parameter(val_type::LIST);
    ossia::net::set_extended_type(p->get_node(), ossia::float_array_type());
    p->push_value(std::vector<value>{1.1f, 2.2f});
  }
  {
    auto p = serv.create_child("list3")->create_parameter(val_type::LIST);
    ossia::net::set_extended_type(p->get_node(), ossia::float_array_type());
    p->push_value(std::vector<value>{1.1f, 2.2f, 3.3f});
  }
  {
    auto p = serv.create_child("list4")->create_parameter(val_type::LIST);
    ossia::net::set_extended_type(p->get_node(), ossia::float_array_type());
    p->push_value(std::vector<value>{1.1f, 2.2f, 3.3f, 4.4f});
  }

  // WS client
  auto ws_proto
      = new ossia::oscquery::oscquery_mirror_protocol("ws://127.0.0.1:5678", 10001);
  std::unique_ptr<generic_device> ws_clt{
      new generic_device{std::unique_ptr<ossia::net::protocol_base>(ws_proto), "B"}};

  ws_proto->update(ws_clt->get_root_node());

  // Wait a little bit for the server to send the namespace
  // and to network thread to process it
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  {
    auto n = find_node(ws_clt->get_root_node(), "/list2");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::VEC2F);
    auto v = p->value().get<vec2f>();
    REQUIRE(v == vec2f{1.1f, 2.2f});
  }
  {
    auto n = find_node(ws_clt->get_root_node(), "/list3");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::VEC3F);
    auto v = p->value().get<vec3f>();
    REQUIRE(v == vec3f{1.1f, 2.2f, 3.3f});
  }
  {
    auto n = find_node(ws_clt->get_root_node(), "/list4");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::VEC4F);
    auto v = p->value().get<vec4f>();
    REQUIRE(v == vec4f{1.1f, 2.2f, 3.3f, 4.4f});
  }
}

TEST_CASE("test_oscquery_sublist", "test_oscquery_sublist")
{
  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1234, 5678};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};

  {
    auto p = serv.create_child("list")->create_parameter(val_type::LIST);
    p->push_value(std::vector<value>{ossia::vec2f{1.1f, 2.2f}});
  }

  // WS client
  auto ws_proto
      = new ossia::oscquery::oscquery_mirror_protocol("ws://127.0.0.1:5678", 10001);
  std::unique_ptr<generic_device> ws_clt{
      new generic_device{std::unique_ptr<ossia::net::protocol_base>(ws_proto), "B"}};

  ws_proto->update(ws_clt->get_root_node());

  // Wait a little bit for the server to send the namespace
  // and to network thread to process it
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  {
    auto n = find_node(ws_clt->get_root_node(), "/list");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::LIST);
    auto v = p->value().get<std::vector<value>>();

    REQUIRE(v.size() == 1);
    REQUIRE(v[0].get_type() == val_type::VEC2F);
    REQUIRE(v[0].get<ossia::vec2f>() == vec2f{1.1f, 2.2f});
    ;
  }
}

TEST_CASE("test_oscquery_tuple", "test_oscquery_tuple")
{
  // Here we check that the fullpath JSON is correctly parsed
  // and that all mirror parameter value are set correctly
  // with a call to ws_proto->update(...);

  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1234, 5678};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};

  {
    auto p = serv.create_child("tuple")->create_parameter(val_type::LIST);
    p->push_value(
        std::vector<value>{"yes", true, std::vector<value>{2, 3}, 4.4f, 2, 'a'});
  }

  // WS client
  auto ws_proto
      = new ossia::oscquery::oscquery_mirror_protocol("ws://127.0.0.1:5678", 10001);
  std::unique_ptr<generic_device> ws_clt{
      new generic_device{std::unique_ptr<ossia::net::protocol_base>(ws_proto), "B"}};

  ws_proto->update(ws_clt->get_root_node());

  // Wait a little bit for the server to send the namespace
  // and to network thread to process it
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  {
    auto n = find_node(ws_clt->get_root_node(), "/tuple");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::LIST);
    auto v = p->value().get<std::vector<value>>();
    REQUIRE(
        v == std::vector<value>{"yes", true, std::vector<value>{2, 3}, 4.4f, 2, 'a'});
  }
}

TEST_CASE("test_oscquery_value", "test_oscquery_value")
{
  // Here we check that the fullpath JSON is correctly parsed
  // and that all mirror parameter value are set correctly
  // with a call to ws_proto->update(...);

  auto serv_proto = new ossia::oscquery::oscquery_server_protocol{1234, 5678};
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};
  TestDeviceRef dev{serv};
  (void)dev;

  dev.bool_addr->push_value(true);
  dev.int_addr->push_value(-23);
  dev.float_addr->push_value(-1234.56789f);
  dev.string_addr->push_value("My sup€r $Ŧringø");
  dev.vec2f_addr->push_value(vec2f{1.1f, 2.2f});
  dev.vec3f_addr->push_value(vec3f{1.1f, 2.2f, 3.3f});
  dev.vec4f_addr->push_value(vec4f{1.1f, 2.2f, 3.3f, 4.4f});
  dev.tuple_addr->push_value(
      std::vector<value>{"yes", true, std::vector<value>{2, 3}, 4.4f, 2, 'a'});

  // WS client
  auto ws_proto
      = new ossia::oscquery::oscquery_mirror_protocol("ws://127.0.0.1:5678", 10001);
  std::unique_ptr<generic_device> ws_clt{
      new generic_device{std::unique_ptr<ossia::net::protocol_base>(ws_proto), "B"}};

  ws_proto->update(ws_clt->get_root_node());

  // Wait a little bit for the server to send the namespace
  // and to network thread to process it
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  {
    auto n = find_node(ws_clt->get_root_node(), "/bool");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::BOOL);
    auto v = p->value().get<bool>();
    REQUIRE(v);
  }
  {
    auto n = find_node(ws_clt->get_root_node(), "/int");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::INT);
    auto v = p->value().get<int>();
    REQUIRE(v == -23);
  }
  {
    auto n = find_node(ws_clt->get_root_node(), "/float");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::FLOAT);
    auto v = p->value().get<float>();
    REQUIRE(v == -1234.56789f);
  }
  {
    auto n = find_node(ws_clt->get_root_node(), "/string");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::STRING);
    auto v = p->value().get<std::string>();
    REQUIRE(v == "My sup€r $Ŧringø");
  }
  {
    auto n = find_node(ws_clt->get_root_node(), "/vec2f");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(
        p->get_value_type()
        == val_type::VEC2F); // Oscquery limitation : all vecnf become list
    auto v = p->value().get<vec2f>();
    REQUIRE(v == vec2f{1.1f, 2.2f});
  }
  {
    auto n = find_node(ws_clt->get_root_node(), "/vec3f");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::VEC3F);
    auto v = p->value().get<vec3f>();
    REQUIRE(v == vec3f{1.1f, 2.2f, 3.3f});
  }
  {
    auto n = find_node(ws_clt->get_root_node(), "/vec4f");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::VEC4F);
    auto v = p->value().get<vec4f>();
    REQUIRE(v == vec4f{1.1f, 2.2f, 3.3f, 4.4f});
  }
  {
    auto n = find_node(ws_clt->get_root_node(), "/tuple");
    REQUIRE(n);
    auto p = n->get_parameter();
    REQUIRE(p);
    REQUIRE(p->get_value_type() == val_type::LIST);
    auto v = p->value().get<std::vector<value>>();
    REQUIRE(
        v == std::vector<value>{"yes", true, std::vector<value>{2, 3}, 4.4f, 2, 'a'});
  }
}

#if defined(OSSIA_PROTOCOL_OSC)

#include <ossia/network/context.hpp>
#include <ossia/network/sockets/udp_socket.hpp>
#include <ossia/protocols/osc/osc_factory.hpp>
#include <ossia/protocols/osc/osc_generic_protocol.hpp>

TEST_CASE("test_oscquery_osc_to_ws", "test_oscquery_osc_to_ws")
{

  auto ctx = std::make_shared<ossia::net::network_context>();
  uint16_t shared = 1234;

  auto serv_proto = new ossia::oscquery::oscquery_server_protocol(shared, 5678);
  generic_device serv{std::unique_ptr<ossia::net::protocol_base>(serv_proto), "A"};
  serv.set_echo(true);

  TestDeviceRef dev{serv};

  (void)dev;
  ossia::net::parameter_base* server_param{};
  {
    auto& n = find_or_create_node(serv, "/main");
    n.set(critical_attribute{}, true);
    server_param = n.create_parameter(ossia::val_type::FLOAT);
    server_param->push_value(6);
  }

  // WS client
  auto ws_proto
      = new ossia::oscquery::oscquery_mirror_protocol("ws://127.0.0.1:5678", 10020);
  std::unique_ptr<generic_device> ws_clt{
      new generic_device{std::unique_ptr<ossia::net::protocol_base>(ws_proto), "B"}};

  ws_proto->update(ws_clt->get_root_node());

  auto ws_node = find_node(ws_clt->get_root_node(), "/main");
  REQUIRE(ws_node);
  auto ws_param = ws_node->get_parameter();
  REQUIRE(ws_param);
  REQUIRE(ws_param->value().get<float>() == 6.f);

  using conf = ossia::net::osc_protocol_configuration;

  auto osc = ossia::net::make_osc_protocol(
      ctx, {.mode = conf::HOST,
            .version = conf::OSC1_1,
            .transport = ossia::net::udp_configuration{
                {.local = std::nullopt,
                 .remote = ossia::net::outbound_socket_configuration{
                     .host = "127.0.0.1", .port = shared}}}});

  //server change goes to mirror
  server_param->push_value(2.0f);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  REQUIRE(ws_param->value().get<float>() == 2.0f);

  //osc change should go to server and mirror
  osc->push_raw({"/main", ossia::value{4.5f}});
  ctx->context.run_one();
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  REQUIRE(server_param->value().get<float>() == 4.5f);
  REQUIRE(ws_param->value().get<float>() == 4.5f);
}

// TODO test oscquery_server_asio & oscquery_mirror_asio
// #include <ossia/protocols/oscquery/oscquery_server_asio.hpp>
// #include <ossia/protocols/oscquery/oscquery_mirror_asio.hpp>

#endif
