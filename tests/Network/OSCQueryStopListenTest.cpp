// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// A LISTEN, by the LISTEN command or by ?LISTEN=TRUE, has found its client
// when the server is stopped from another thread, as a host that runs the
// network context on a thread of its own does. stop() frees the clients under
// their lock: the client found must not be freed before the LISTEN uses it.
#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_node.hpp>
#include <ossia/network/local/local.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "include_catch.hpp"
#include "OSCQueryHttpTestUtils.hpp"

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;

namespace
{
// A node whose parameter, once armed, is read on the network thread between
// the lookup of the client of a LISTEN and its use. It holds the LISTEN there
// until the server has freed its clients, or for 500 ms. If they were freed,
// it throws: the LISTEN stops before it uses the freed client.
struct gate_node final : ossia::net::generic_node_base
{
  using generic_node_base::generic_node_base;
  ~gate_node() override { about_to_be_deleted(*this); }

  ossia::net::parameter_base* get_parameter() const override
  {
    if(!armed.exchange(false))
      return nullptr;
    entered = true;
    const auto until = std::chrono::steady_clock::now() + 500ms;
    while(clients->load() > 0 && std::chrono::steady_clock::now() < until)
      std::this_thread::sleep_for(1ms);
    if(clients->load() == 0)
    {
      freed = true;
      throw std::runtime_error("the client of this LISTEN is freed");
    }
    return nullptr;
  }
  ossia::net::parameter_base* create_parameter(ossia::val_type) override
  {
    return nullptr;
  }
  bool remove_parameter() override { return false; }
  std::unique_ptr<ossia::net::node_base> make_child(const std::string&) override
  {
    return {};
  }
  void removing_child(ossia::net::node_base&) override { }

  // The count of the clients of the server, which stop() sets to 0 once it
  // has freed them
  const std::atomic_int* clients{};
  mutable std::atomic_bool armed{false};
  mutable std::atomic_bool entered{false};
  mutable std::atomic_bool freed{false};
};

struct counted_server : ossia::oscquery_asio::oscquery_server_protocol
{
  using oscquery_server_protocol::oscquery_server_protocol;
  const std::atomic_int& client_count() const noexcept { return m_clientCount; }
};
}

TEST_CASE(
    "test_oscquery_stop_while_a_listen_holds_its_client",
    "[oscquery][stop]")
{
  const bool command = GENERATE(true, false);
  INFO((command ? "the LISTEN command" : "?LISTEN=TRUE"));
  auto ctx = std::make_shared<ossia::net::network_context>();
  ossia::net::generic_device dev{
      std::make_unique<ossia::net::multiplex_protocol>(), "stop_listen"};
  auto& root = dev.get_root_node();
  auto* gate = static_cast<gate_node*>(
      root.add_child(std::make_unique<gate_node>("gate", dev, root)));
  REQUIRE(gate);
  auto& multiplex = static_cast<ossia::net::multiplex_protocol&>(dev.get_protocol());
  auto server = std::make_unique<counted_server>(ctx, 1790, 5790);
  auto* exposed = server.get();
  gate->clients = &exposed->client_count();
  multiplex.expose_to(std::move(server));
  std::thread net{[ctx] { ctx->run(); }};

  bool connected = false;
  bool entered = false;
  {
    ossia_test::raw_ws_client c{5790};
    connected = c.connected();
    for(int i = 0; connected && i < 2000 && gate->clients->load() < 1; i++)
      std::this_thread::sleep_for(1ms);
    if(connected && gate->clients->load() == 1)
    {
      gate->armed = true;
      if(command)
        c.send(R"({"COMMAND":"LISTEN","DATA":"/gate"})");
      else
        c.send("/gate?LISTEN=TRUE");
      for(int i = 0; i < 2000 && !gate->entered; i++)
        std::this_thread::sleep_for(1ms);
      entered = gate->entered;
    }
    gate->armed = false;
    // Stopped while the LISTEN waits at the gate. Only stopped: the server is
    // destroyed once its network thread has ended, as this test is about
    // stop() and its clients, not about the destruction of a running server.
    exposed->stop();
  }
  ctx->context.stop();
  net.join();
  multiplex.stop_expose_to(*exposed);

  REQUIRE(connected);
  REQUIRE(entered);
  CHECK_FALSE(gate->freed);
}
