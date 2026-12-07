// A device renamed while an OSCQuery server exposes it: its address is still
// "/", nothing was renamed for its clients, and it is announced over mDNS
// under its new name.
#include <ossia/detail/config.hpp>

#include <ossia/detail/algorithms.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/network/zeroconf/zeroconf.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "include_catch.hpp"
#include "OSCQueryHttpTestUtils.hpp"

#include <chrono>
#include <memory>
#include <string>
#include <thread>

using namespace std::chrono_literals;

namespace
{
// Either OSCQuery server, exposing a device with a float parameter /f
struct exposed_device
{
  exposed_device(bool asio, const std::string& name, uint16_t osc, uint16_t ws)
  {
    if(asio)
    {
      ctx = std::make_shared<ossia::net::network_context>();
      device = std::make_unique<ossia::net::generic_device>(
          std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(ctx, osc, ws),
          name);
      net = std::thread{[c = ctx] { c->run(); }};
    }
    else
    {
      device = std::make_unique<ossia::net::generic_device>(
          std::make_unique<ossia::oscquery::oscquery_server_protocol>(osc, ws), name);
    }
    ossia::net::create_node(device->get_root_node(), "/f")
        .create_parameter(ossia::val_type::FLOAT);
  }

  ~exposed_device()
  {
    // The thread of the context ends before the server goes: nothing of the
    // server runs on it once it is destroyed
    if(ctx)
    {
      ctx->context.stop();
      net.join();
    }
    device.reset();
  }

  std::shared_ptr<ossia::net::network_context> ctx;
  std::unique_ptr<ossia::net::generic_device> device;
  std::thread net;
};

// Whether a device of that name is announced over mDNS (browses 5 s)
bool announced(const std::string& name)
{
  return ossia::any_of(ossia::net::list_oscquery_devices(), [&](const auto& d) {
    return d.name == name;
  });
}

std::string unique_name(const char* what)
{
  return std::string{"ossia_test_"} + what + "_"
         + std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count() % 1000000);
}
}

TEST_CASE("test_oscquery_device_renamed_no_path_renamed", "[oscquery]")
{
  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  exposed_device d{asio, "renamed_before", uint16_t(asio ? 1821 : 1820),
                   uint16_t(asio ? 5821 : 5820)};

  const std::string renamed = "\"COMMAND\":\"PATH_RENAMED\"";
  ossia_test::raw_ws_client c{asio ? 5821 : 5820};
  REQUIRE(c.connected());
  std::this_thread::sleep_for(200ms);

  // The device: its address is "/" before and after, no path was renamed
  d.device->set_name("renamed_after");
  std::this_thread::sleep_for(300ms);
  CHECK(c.count(renamed) == 0);

  // A node under it: its clients are told, from its old address to its new one
  d.device->get_root_node().find_child("f")->set_name("g");
  for(int i = 0; i < 100 && c.count(renamed) == 0; i++)
    std::this_thread::sleep_for(10ms);
  REQUIRE(c.count(renamed) == 1);
  for(auto& m : c.messages())
    if(m.find(renamed) != std::string::npos)
    {
      CHECK(m.find("\"/f\"") != std::string::npos);
      CHECK(m.find("\"/g\"") != std::string::npos);
    }
}

TEST_CASE("test_oscquery_device_renamed_announced_mdns", "[oscquery][mdns]")
{
  if(!ossia::net::zeroconf_supported())
    return;

  const bool asio = GENERATE(false, true);
  INFO((asio ? "asio server" : "server"));
  const auto before = unique_name(asio ? "asio_before" : "before");
  const auto after = unique_name(asio ? "asio_after" : "after");
  exposed_device d{asio, before, uint16_t(asio ? 1823 : 1822),
                   uint16_t(asio ? 5823 : 5822)};
  if(!announced(before))
    SKIP("this machine does not see its own mDNS announcements");

  d.device->set_name(after);
  std::this_thread::sleep_for(500ms);
  bool old_name = false, new_name = false;
  for(auto& dev : ossia::net::list_oscquery_devices())
  {
    old_name |= dev.name == before;
    new_name |= dev.name == after;
  }
  CHECK(new_name);
  CHECK(!old_name);
}
