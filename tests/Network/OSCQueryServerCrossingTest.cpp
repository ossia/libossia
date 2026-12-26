// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// ossia::oscquery::oscquery_server_protocol: which client a value comes
// from, and the answer to a write that crossed a value the server sent
#include <ossia/detail/config.hpp>

#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/network/value/value_conversion.hpp>

#include "include_catch.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

using namespace ossia;
using namespace ossia::net;
using namespace std::chrono_literals;

namespace
{
// Each setup takes its own ports, in 1820-1829, 5820-5829, 10820-10839
int next_port = 0;

template <typename F>
bool wait_for(F f, std::chrono::milliseconds timeout = 2000ms)
{
  const auto end = std::chrono::steady_clock::now() + timeout;
  while(std::chrono::steady_clock::now() < end)
  {
    if(f())
      return true;
    std::this_thread::sleep_for(5ms);
  }
  return f();
}

struct server
{
  const int index = next_port++ % 10;
  const uint16_t osc_port = 1820 + index;
  const uint16_t ws_port = 5820 + index;
  ossia::oscquery::oscquery_server_protocol* proto
      = new ossia::oscquery::oscquery_server_protocol(osc_port, ws_port);
  generic_device dev{std::unique_ptr<protocol_base>(proto), "crossing_server"};
  parameter_base& level
      = *create_node(dev.get_root_node(), "/level").create_parameter(val_type::FLOAT);

  server() { proto->disable_zeroconf(); }
  std::string url() const { return "ws://127.0.0.1:" + std::to_string(ws_port); }
};

struct mirror
{
  ossia::oscquery::oscquery_mirror_protocol* proto;
  generic_device dev;
  parameter_base* level{};
  std::mutex mutex;
  std::vector<float> received;

  // over_websocket: the client writes in binary frames on its WebSocket, as
  // it does for a critical parameter; else over UDP
  mirror(const server& s, int n, bool over_websocket)
      : proto{new ossia::oscquery::oscquery_mirror_protocol(
            s.url(), uint16_t(10820 + (s.index * 2 + n) % 20))}
      , dev{std::unique_ptr<protocol_base>(proto), "crossing_mirror"}
  {
    proto->update(dev.get_root_node());
    auto node = find_node(dev.get_root_node(), "/level");
    REQUIRE(node);
    level = node->get_parameter();
    REQUIRE(level);
    level->set_critical(over_websocket);
    // What the server sends: the mirror's own writes go through
    // push_value_quiet and call no callback
    level->add_callback([this](const ossia::value& v) {
      std::lock_guard lock{mutex};
      received.push_back(ossia::convert<float>(v));
    });
    std::this_thread::sleep_for(200ms);
  }

  std::vector<float> values()
  {
    std::lock_guard lock{mutex};
    return received;
  }
  bool has(float f)
  {
    auto v = values();
    return std::find(v.begin(), v.end(), f) != v.end();
  }
  float value() const { return ossia::convert<float>(level->value()); }
};

// The server and the client write the same address in the same instant,
// 20 times: how many times they end apart
int crossed_writes(server& s, mirror& m, mirror* other = nullptr)
{
  int divergences = 0;
  for(int i = 0; i < 20; i++)
  {
    std::atomic_bool go{false};
    std::thread client([&] {
      while(!go)
      {
      }
      m.level->push_value_quiet(200.f + i);
    });
    go = true;
    s.level.push_value(100.f + i);
    client.join();
    std::this_thread::sleep_for(300ms);
    const float at_server = ossia::convert<float>(s.level.value());
    if(at_server != m.value() || (other && at_server != other->value()))
    {
      divergences++;
      UNSCOPED_INFO(
          "trial " << i << ": server " << at_server << ", client " << m.value());
    }
  }
  return divergences;
}
}

TEST_CASE("test_oscquery_server_websocket_sender", "[oscquery]")
{
  // With the device's echo on, a value a client writes over the WebSocket
  // goes to the other clients and not back to it, as over UDP
  for(bool over_websocket : {false, true})
  {
    server s;
    s.dev.set_echo(true);
    mirror a{s, 0, over_websocket};
    mirror b{s, 1, over_websocket};

    for(int i = 0; i < 20; i++)
    {
      a.level->push_value_quiet(float(i));
      std::this_thread::sleep_for(20ms);
    }
    REQUIRE(wait_for([&] { return b.has(19.f); }));
    std::this_thread::sleep_for(300ms);
    INFO(
        "over the WebSocket " << over_websocket << ": the sender received "
                              << a.values().size() << ", the other client "
                              << b.values().size());
    CHECK(a.values().empty());
    CHECK(b.values().size() == 20);
  }
}

TEST_CASE("test_oscquery_server_crossing_window_off", "[oscquery]")
{
  server s;
  REQUIRE(s.proto->crossing_window() == 0ms);
  mirror m{s, 0, false};

  crossed_writes(s, m);
  // As before: the server never sends a client its own value
  for(float v : m.values())
    CHECK(v < 200.f);
}

TEST_CASE("test_oscquery_server_crossed_writes_converge", "[oscquery]")
{
  for(bool over_websocket : {false, true})
  {
    server s;
    s.proto->set_crossing_window(100ms);
    mirror m{s, 0, over_websocket};
    INFO("over the WebSocket " << over_websocket);
    CHECK(crossed_writes(s, m) == 0);
  }
}

TEST_CASE("test_oscquery_server_crossed_writes_converge_with_echo", "[oscquery]")
{
  // The value the server forwards for the client must not hide the one it
  // sent
  server s;
  s.dev.set_echo(true);
  s.proto->set_crossing_window(100ms);
  mirror m{s, 0, false};
  mirror other{s, 1, false};
  CHECK(crossed_writes(s, m, &other) == 0);
}

TEST_CASE("test_oscquery_server_write_that_crossed_nothing", "[oscquery]")
{
  // Out of a crossing, nothing comes back
  server s;
  s.proto->set_crossing_window(100ms);
  mirror m{s, 0, false};

  s.level.push_value(1.f);
  REQUIRE(wait_for([&] { return m.has(1.f); }));
  // Past the window
  std::this_thread::sleep_for(300ms);
  for(int i = 0; i < 20; i++)
  {
    m.level->push_value_quiet(300.f + i);
    std::this_thread::sleep_for(20ms);
  }
  REQUIRE(wait_for([&] { return ossia::convert<float>(s.level.value()) == 319.f; }));
  std::this_thread::sleep_for(300ms);
  CHECK(m.values() == std::vector<float>{1.f});
}
