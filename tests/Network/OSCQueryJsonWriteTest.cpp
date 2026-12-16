// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// A client writes a value as JSON over the WebSocket, {"/f": 1}. It must go
// the way of an OSC message of that client: applied, not sent back to the
// client that wrote it, and sent to the other clients only when the device
// echoes.
#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/network/value/value_conversion.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "include_catch.hpp"
#include "OSCQueryHttpTestUtils.hpp"

#include <chrono>
#include <functional>
#include <string>
#include <thread>

using namespace ossia;
using namespace ossia::net;
using namespace std::chrono_literals;

namespace
{
bool wait_for(const std::function<bool()>& f, std::chrono::milliseconds d = 2000ms)
{
  for(auto end = std::chrono::steady_clock::now() + d;
      std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(10ms))
    if(f())
      return true;
  return f();
}

// An asio server and the thread of its context, stopped even when a check
// gives up
struct asio_server
{
  asio_server(uint16_t osc_port, uint16_t ws_port)
      : proto{new ossia::oscquery_asio::oscquery_server_protocol{ctx, osc_port, ws_port}}
      , dev{std::make_unique<generic_device>(
            std::unique_ptr<protocol_base>(proto), "json_write_asio")}
      , thread{[c = ctx] { c->run(); }}
  {
  }
  ~asio_server()
  {
    ctx->context.stop();
    thread.join();
    dev.reset();
  }

  std::shared_ptr<network_context> ctx = std::make_shared<network_context>();
  ossia::oscquery_asio::oscquery_server_protocol* proto{};
  std::unique_ptr<generic_device> dev;
  std::thread thread;
};

float value_of(parameter_base& p)
{
  return ossia::convert<float>(p.value());
}

// Twenty values written as JSON by one client, with another client
// connected; /ro is read-only and the server applies the access modes
template <typename Server>
void json_writes(generic_device& dev, Server& server, int ws_port, bool echo)
{
  INFO("echo " << echo);
  server.set_apply_access(true);
  dev.set_echo(echo);
  auto f = dev.create_child("f")->create_parameter(val_type::FLOAT);
  auto ro = dev.create_child("ro")->create_parameter(val_type::FLOAT);
  ro->set_access(access_mode::GET);
  ro->push_value(2.5f);

  ossia_test::raw_ws_client writer{ws_port}, other{ws_port};
  REQUIRE(writer.connected());
  REQUIRE(other.connected());
  writer.send(R"({"COMMAND":"LISTEN","DATA":"/f"})");
  other.send(R"({"COMMAND":"LISTEN","DATA":"/f"})");
  std::this_thread::sleep_for(300ms);
  const int back_before = writer.count("/f");
  const int other_before = other.count("/f");

  for(int i = 1; i <= 20; i++)
  {
    writer.send("{\"/f\":" + std::to_string(i) + "}");
    std::this_thread::sleep_for(20ms);
  }
  writer.send(R"({"/ro":99})");
  REQUIRE(wait_for([&] { return value_of(*f) == 20.f; }));
  std::this_thread::sleep_for(500ms);

  const int back = writer.count("/f") - back_before;
  const int forwarded = other.count("/f") - other_before;
  INFO("20 writes: " << back << " came back to the writer, " << forwarded
                     << " reached the other client");
  CHECK(back == 0);
  CHECK(forwarded == (echo ? 20 : 0));
  CHECK(value_of(*ro) == 2.5f);
}
}

TEST_CASE("test_oscquery_json_write_not_sent_back", "[oscquery][json-write]")
{
  const bool echo = GENERATE(false, true);
  SECTION("websocketpp server")
  {
    const int ws_port = echo ? 5811 : 5810;
    auto proto = new ossia::oscquery::oscquery_server_protocol{
        uint16_t(ws_port - 4000), uint16_t(ws_port)};
    generic_device dev{std::unique_ptr<protocol_base>(proto), "json_write"};
    json_writes(dev, *proto, ws_port, echo);
  }
  SECTION("asio server")
  {
    const int ws_port = echo ? 5813 : 5812;
    asio_server s{uint16_t(ws_port - 4000), uint16_t(ws_port)};
    json_writes(*s.dev, *s.proto, ws_port, echo);
  }
}
