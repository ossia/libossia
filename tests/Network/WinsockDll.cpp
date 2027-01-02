// The DLL of WinsockDllTest: libossia inside, as a plug-in has it. One
// OSCQuery server, asio or classic, opened and closed by the host.
#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/common/complex_type.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/local/local.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "WinsockTools.hpp"

#include <cstdio>
#include <memory>
#include <thread>

namespace
{
struct plugin
{
  ossia::net::network_context_ptr ctx = ossia::net::create_network_context();
  std::unique_ptr<ossia::net::generic_device> dev;
  int port{};
  std::thread net;

  explicit plugin(bool classic)
  {
    if(classic)
    {
      port = winsock_tools::some_port();
      auto p = std::make_unique<ossia::oscquery::oscquery_server_protocol>(
          uint16_t(port), uint16_t(port));
      p->disable_zeroconf();
      dev = std::make_unique<ossia::net::generic_device>(std::move(p), "plugin");
      add_value();
    }
    else
    {
      auto mp = std::make_unique<ossia::net::multiplex_protocol>();
      auto* multiplex = mp.get();
      dev = std::make_unique<ossia::net::generic_device>(std::move(mp), "plugin");
      add_value();
      auto s = std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(
          ctx, 0, 0);
      auto* server = s.get();
      multiplex->expose_to(std::move(s));
      port = server->get_ws_port();
    }
    net = std::thread{[this] { ctx->run(); }};
  }
  void add_value()
  {
    ossia::try_setup_parameter(
        "float", ossia::net::create_node(dev->get_root_node(), "/p"))
        ->push_value(0.5f);
  }
  ~plugin()
  {
    ossia::net::stop_network_context(*ctx);
    net.join();
  }
};
plugin* instance{};
}

// The port of the server, 0 when it could not be opened
extern "C" __declspec(dllexport) int plugin_open(int classic)
{
  try
  {
    instance = new plugin{classic != 0};
    return instance->port;
  }
  catch(const std::exception& e)
  {
    std::printf("plugin: %s\n", e.what());
    return 0;
  }
}

extern "C" __declspec(dllexport) void plugin_close()
{
  delete instance;
  instance = nullptr;
}
