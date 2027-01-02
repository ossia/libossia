// Windows. libossia starts Winsock itself: this program never calls WSAStartup,
// and leaves out include_catch.hpp, which does. One use of libossia per run,
// named by the argument:
//
// - before it, Winsock is not started: libossia did nothing when it was loaded
// - after it, Winsock is started, and what was asked for works
#include <ossia/context.hpp>
#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/common/complex_type.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/local/local.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/network/resolve.hpp>
#include <ossia/network/sockets/websocket_client_beast.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "WinsockTools.hpp"

#include <boost/asio/ip/tcp.hpp>

#include <cstdio>
#include <string>
#include <thread>

namespace
{
void add_value(ossia::net::node_base& root)
{
  ossia::try_setup_parameter("float", ossia::net::create_node(root, "/p"))
      ->push_value(0.5f);
}

// Its UDP side is oscpack, which starts Winsock too: it never failed here. It
// does not say the ports the system chooses, and none can be asked for before
// Winsock is started.
bool classic_server()
{
  const auto port = winsock_tools::some_port();
  auto p = std::make_unique<ossia::oscquery::oscquery_server_protocol>(port, port);
  p->disable_zeroconf();
  ossia::net::generic_device dev{std::move(p), "winsock"};
  add_value(dev.get_root_node());
  return winsock_tools::answers(port);
}

bool asio_server()
{
  auto ctx = ossia::net::create_network_context();
  auto mp = std::make_unique<ossia::net::multiplex_protocol>();
  auto* multiplex = mp.get();
  ossia::net::generic_device dev{std::move(mp), "winsock"};
  add_value(dev.get_root_node());
  auto s = std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(
      ctx, 0, 0);
  auto* server = s.get();
  multiplex->expose_to(std::move(s));
  std::thread net{[&] { ctx->run(); }};
  const bool ok = winsock_tools::answers(uint16_t(server->get_ws_port()));
  ossia::net::stop_network_context(*ctx);
  net.join();
  return ok;
}

bool resolve()
{
  return bool(ossia::resolve_sync_v4<boost::asio::ip::tcp>("localhost", "80"));
}

// Nobody listens on the port 1: the attempt fails, on a socket
bool websocket_client()
{
  ossia::net::websocket_client_beast client{ossia::net::ws_client_message_handler{}};
  client.connect_and_run("ws://127.0.0.1:1");
  return true;
}

bool mirror()
{
  try
  {
    ossia::oscquery::oscquery_mirror_protocol p{"ws://127.0.0.1:1"};
  }
  catch(const std::exception& e)
  {
    std::printf("mirror: %s\n", e.what());
  }
  return true;
}

bool context()
{
  ossia::context c;
  return true;
}
}

int main(int argc, char** argv)
{
  const std::string what = argc > 1 ? argv[1] : "";
  if(winsock_tools::started())
  {
    std::printf("%s: Winsock started before the first use of libossia\n", what.c_str());
    return 1;
  }

  bool ok = false;
  try
  {
    ok = what == "classic"     ? classic_server()
         : what == "asio"      ? asio_server()
         : what == "resolve"   ? resolve()
         : what == "websocket" ? websocket_client()
         : what == "mirror"    ? mirror()
         : what == "context"   ? context()
                               : false;
  }
  catch(const std::exception& e)
  {
    std::printf("%s: %s\n", what.c_str(), e.what());
  }
  const bool started = winsock_tools::started();
  std::printf("%s: %s, Winsock %s\n", what.c_str(), ok ? "works" : "FAILS",
              started ? "started" : "NOT STARTED");
  return ok && started ? 0 : 1;
}
