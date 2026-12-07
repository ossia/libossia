// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// A server given another device leaves the first one: a parameter made there
// is not told to its clients, and the server goes on serving the second.
#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/local/local.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "include_catch.hpp"
#include "OSCQueryHttpTestUtils.hpp"

#include <chrono>
#include <thread>

using namespace std::chrono_literals;

TEST_CASE("test_oscquery_server_given_another_device", "[oscquery]")
{
  auto ctx = std::make_shared<ossia::net::network_context>();
  // The second device first: it outlives the server, which the first one owns
  ossia::net::generic_device second{
      std::make_unique<ossia::net::multiplex_protocol>(), "second"};
  ossia::net::generic_device first{
      std::make_unique<ossia::net::multiplex_protocol>(), "first"};
  ossia::net::udp_server_configuration osc;
  osc.bind = "127.0.0.1";
  osc.port = 1796;
  auto server = std::make_unique<ossia::oscquery_asio::oscquery_server_protocol_base>(
      ctx, std::vector<ossia::net::osc_server_configuration>{osc}, 5796, false);
  auto* exposed = server.get();
  auto& multiplex = static_cast<ossia::net::multiplex_protocol&>(first.get_protocol());
  multiplex.expose_to(std::move(server));
  std::thread net{[ctx] { ctx->run(); }};
  exposed->set_device(second);
  std::this_thread::sleep_for(100ms);

  {
    ossia_test::raw_ws_client c{5796};
    REQUIRE(c.connected());
    std::this_thread::sleep_for(100ms);
    ossia::net::find_or_create_node(first.get_root_node(), "/on_first")
        .create_parameter(ossia::val_type::FLOAT);
    std::this_thread::sleep_for(300ms);
    ossia::net::find_or_create_node(second.get_root_node(), "/on_second")
        .create_parameter(ossia::val_type::FLOAT);
    std::this_thread::sleep_for(300ms);
    CHECK(c.count("/on_first") == 0);
    CHECK(c.count("/on_second") > 0);
  }

  // The thread of the context ends before the server goes: nothing of the
  // server runs on it once it is destroyed
  ctx->context.stop();
  net.join();
  multiplex.stop_expose_to(*exposed);
}

TEST_CASE("test_oscquery_server_given_another_device_no_asio", "[oscquery]")
{
  ossia::net::generic_device second{
      std::make_unique<ossia::net::multiplex_protocol>(), "second"};
  ossia::net::generic_device first{
      std::make_unique<ossia::net::multiplex_protocol>(), "first"};
  auto server = std::make_unique<ossia::oscquery::oscquery_server_protocol>(1797, 5797);
  auto* exposed = server.get();
  auto& multiplex = static_cast<ossia::net::multiplex_protocol&>(first.get_protocol());
  multiplex.expose_to(std::move(server));
  exposed->set_device(second);
  std::this_thread::sleep_for(100ms);

  {
    ossia_test::raw_ws_client c{5797};
    REQUIRE(c.connected());
    std::this_thread::sleep_for(100ms);
    ossia::net::find_or_create_node(first.get_root_node(), "/on_first")
        .create_parameter(ossia::val_type::FLOAT);
    std::this_thread::sleep_for(300ms);
    ossia::net::find_or_create_node(second.get_root_node(), "/on_second")
        .create_parameter(ossia::val_type::FLOAT);
    std::this_thread::sleep_for(300ms);
    CHECK(c.count("/on_first") == 0);
    CHECK(c.count("/on_second") > 0);
  }

  multiplex.stop_expose_to(*exposed);
}
