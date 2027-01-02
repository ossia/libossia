#include <ossia/detail/config.hpp>

#include <ossia/detail/timer.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/protocols/oscquery/oscquery_mirror_asio.hpp>
#include <ossia/protocols/oscquery/oscquery_mirror_asio_dense.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "BeastServerTestUtils.hpp"
#include "include_catch.hpp"

#include <boost/asio/ip/udp.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>

using namespace std::chrono_literals;
using namespace ossia::net;
using mirror_protocol = ossia::oscquery_asio::oscquery_mirror_asio_protocol;
using dense_mirror_protocol = ossia::oscquery_asio::oscquery_mirror_asio_protocol_dense;
using clk = std::chrono::steady_clock;

namespace
{
std::string url(uint16_t port)
{
  return "ws://127.0.0.1:" + std::to_string(port);
}

uint16_t free_udp_port()
{
  boost::asio::io_context io;
  boost::asio::ip::udp::socket s{io, {boost::asio::ip::udp::v4(), 0}};
  return s.local_endpoint().port();
}

bool udp_port_bound(uint16_t port)
{
  boost::asio::io_context io;
  boost::asio::ip::udp::socket s{io};
  s.open(boost::asio::ip::udp::v4());
  boost::system::error_code ec;
  s.bind({boost::asio::ip::udp::v4(), port}, ec);
  return bool(ec);
}

void send_osc_float(uint16_t port, float value)
{
  std::string msg("/f\0\0,f\0\0", 8);
  uint32_t bits;
  std::memcpy(&bits, &value, 4);
  for(int shift = 24; shift >= 0; shift -= 8)
    msg += char((bits >> shift) & 0xFF);
  boost::asio::io_context io;
  boost::asio::ip::udp::socket s{io, {boost::asio::ip::udp::v4(), 0}};
  s.send_to(
      boost::asio::buffer(msg), {boost::asio::ip::address_v4::loopback(), port});
}

double seconds_since(clk::time_point t)
{
  return std::chrono::duration<double>(clk::now() - t).count();
}

struct server
{
  explicit server(bool values_over_ws)
  {
    auto proto = std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(
        ctx, 0, 0, values_over_ws);
    protocol = proto.get();
    device = std::make_unique<generic_device>(std::move(proto), "server");
    param = create_node(device->get_root_node(), "/f")
                .create_parameter(ossia::val_type::FLOAT);
    param->push_value(0.25f);
    runner = std::make_unique<beast_test::context_runner>(ctx);
  }

  uint16_t ws_port() const { return uint16_t(protocol->get_ws_port()); }

  network_context_ptr ctx = std::make_shared<network_context>();
  ossia::oscquery_asio::oscquery_server_protocol* protocol{};
  std::unique_ptr<generic_device> device;
  parameter_base* param{};
  std::unique_ptr<beast_test::context_runner> runner;
};

[[noreturn]] void hung(const char* what)
{
  std::fprintf(stderr, "%s: deadlock\n", what);
  std::fflush(stderr);
  std::_Exit(1);
}

enum class competing
{
  udp,
  websocket,
  http
};

enum class caller
{
  main_thread,
  context_thread
};

// A value callback of /f calls `action` on the mirror while the network
// thread delivers another value of /f, so waits for that callback to return.
void while_a_value_waits(
    competing other, caller who, const std::function<void(mirror_protocol&)>& action)
{
  server srv{other == competing::websocket};
  auto ctx = std::make_shared<network_context>();
  std::vector<std::unique_ptr<beast_test::context_runner>> runners;
  for(int i = 0; i < (who == caller::context_thread ? 2 : 1); i++)
    runners.push_back(std::make_unique<beast_test::context_runner>(ctx));

  const auto port = free_udp_port();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(srv.ws_port()), port);
  auto& p = *proto;
  auto dev = std::make_unique<generic_device>(std::move(proto), "mirror");
  REQUIRE(p.update(dev->get_root_node()));
  REQUIRE(beast_test::wait_until([&] { return p.connected(); }));
  auto* q = find_node(dev->get_root_node(), "/f")->get_parameter();
  REQUIRE(q);

  std::atomic_bool armed{};
  std::atomic_int entered{}, returned{};
  std::atomic<double> took{-1.};
  q->add_callback([&](const ossia::value&) {
    if(!armed || entered++ != 0)
      return;
    switch(other)
    {
      case competing::udp:
        send_osc_float(port, 3.f);
        break;
      case competing::websocket:
        srv.param->push_value(3.f);
        break;
      case competing::http:
        p.request(*q);
        break;
    }
    std::this_thread::sleep_for(300ms);
    const auto t0 = clk::now();
    action(p);
    took = seconds_since(t0);
    returned++;
  });

  if(other == competing::websocket)
  {
    float v = 10.f;
    REQUIRE(beast_test::wait_until([&] {
      srv.param->push_value(++v);
      std::this_thread::sleep_for(5ms);
      return q->value() == ossia::value{v};
    }));
  }

  armed = true;
  std::thread trigger;
  if(who == caller::main_thread)
    trigger = std::thread{[&] { q->push_value(2.f); }};
  else
    p.request(*q);

  if(!beast_test::wait_until([&] { return returned > 0; }, 12s))
    hung("the value callback");
  if(trigger.joinable())
    trigger.join();
  CHECK(took < 1.);
  for(auto& r : runners)
    CHECK(r->responsive(2s));

  if(!beast_test::returns_within([&] { dev.reset(); }, 8s))
    hung("the destruction after the callback");
  for(auto& r : runners)
    CHECK(r->escaped == 0);
}

const auto stop = [](mirror_protocol& p) { p.stop(); };
const auto reconnect = [](mirror_protocol& p) { p.connect(); };
}

TEST_CASE(
    "asio mirror: a callback on the main thread stops it while a UDP value waits",
    "[oscquery][mirror][lifetime]")
{
  while_a_value_waits(competing::udp, caller::main_thread, stop);
}

TEST_CASE(
    "asio mirror: a callback on the main thread reconnects it while a UDP value waits",
    "[oscquery][mirror][lifetime]")
{
  while_a_value_waits(competing::udp, caller::main_thread, reconnect);
}

TEST_CASE(
    "asio mirror: a callback on the main thread stops it while a WebSocket value waits",
    "[oscquery][mirror][lifetime]")
{
  while_a_value_waits(competing::websocket, caller::main_thread, stop);
}

TEST_CASE(
    "asio mirror: a callback on the main thread reconnects it while a WebSocket value "
    "waits",
    "[oscquery][mirror][lifetime]")
{
  while_a_value_waits(competing::websocket, caller::main_thread, reconnect);
}

TEST_CASE(
    "asio mirror: a callback on the main thread stops it at once while an HTTP reply "
    "waits",
    "[oscquery][mirror][lifetime]")
{
  while_a_value_waits(competing::http, caller::main_thread, stop);
}

TEST_CASE(
    "asio mirror: a callback on the main thread reconnects it at once while an HTTP "
    "reply waits",
    "[oscquery][mirror][lifetime]")
{
  while_a_value_waits(competing::http, caller::main_thread, reconnect);
}

TEST_CASE(
    "asio mirror: a callback of an HTTP reply stops it while a UDP value waits on "
    "another context thread",
    "[oscquery][mirror][lifetime]")
{
  while_a_value_waits(competing::udp, caller::context_thread, stop);
}

TEST_CASE(
    "asio mirror: a callback of an HTTP reply reconnects it while a UDP value waits on "
    "another context thread",
    "[oscquery][mirror][lifetime]")
{
  while_a_value_waits(competing::udp, caller::context_thread, reconnect);
}

TEST_CASE(
    "asio mirror: stop() wins over a value callback that reconnects it meanwhile",
    "[oscquery][mirror][lifetime]")
{
  server srv{false};
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  const auto port = free_udp_port();
  auto proto = std::make_unique<mirror_protocol>(ctx, url(srv.ws_port()), port);
  auto& p = *proto;
  generic_device dev{std::move(proto), "mirror"};
  REQUIRE(p.update(dev.get_root_node()));
  REQUIRE(beast_test::wait_until([&] { return p.connected(); }));
  auto* q = find_node(dev.get_root_node(), "/f")->get_parameter();

  std::atomic_bool in{}, stopping{};
  std::atomic_int n{};
  q->add_callback([&](const ossia::value&) {
    if(n++ != 0)
      return;
    in = true;
    beast_test::wait_until([&] { return stopping.load(); });
    std::this_thread::sleep_for(100ms);
    p.connect();
  });
  send_osc_float(port, 4.f);
  REQUIRE(beast_test::wait_until([&] { return in.load(); }));

  stopping = true;
  p.stop();
  CHECK_FALSE(udp_port_bound(port));
  CHECK_FALSE(beast_test::wait_until([&] { return p.connected(); }, 1s));
  CHECK_FALSE(udp_port_bound(port));
  CHECK(runner.responsive());
}

TEST_CASE("timer: stop() returns at once when no call runs", "[timer]")
{
  auto ctx = std::make_shared<network_context>();
  ossia::timer t{ctx->context};
  t.set_delay(1ms);
  std::atomic_int calls{};
  t.start([&] { calls++; });

  auto t0 = clk::now();
  t.stop();
  CHECK(seconds_since(t0) < 0.5);
  t0 = clk::now();
  t.stop();
  CHECK(seconds_since(t0) < 0.5);

  ctx->context.poll();
  CHECK(calls == 0);
}

TEST_CASE("timer: stop() waits for a call running on another thread", "[timer]")
{
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  ossia::timer t{ctx->context};
  t.set_delay(1ms);
  std::atomic_bool inside{}, finished{};
  std::atomic_int after_stop{};
  std::atomic_bool stopped{};
  t.start([&] {
    if(stopped)
      after_stop++;
    if(!finished)
    {
      inside = true;
      std::this_thread::sleep_for(200ms);
      finished = true;
    }
  });
  REQUIRE(beast_test::wait_until([&] { return inside.load(); }));
  t.stop();
  stopped = true;
  CHECK(finished);
  std::this_thread::sleep_for(50ms);
  CHECK(after_stop == 0);
}

TEST_CASE("timer: the function can stop its own timer", "[timer]")
{
  auto ctx = std::make_shared<network_context>();
  beast_test::context_runner runner{ctx};
  auto t = std::make_shared<ossia::timer>(ctx->context);
  t->set_delay(1ms);
  std::atomic_int calls{};
  std::atomic_bool returned{};
  t->start([&] {
    if(calls++ == 0)
    {
      t->stop();
      returned = true;
    }
  });
  CHECK(beast_test::wait_until([&] { return returned.load(); }, 1s));
  std::this_thread::sleep_for(50ms);
  CHECK(calls == 1);
  CHECK(runner.responsive());
}

TEST_CASE(
    "dense asio mirror: connect() and stop() and its destruction do not wait for a "
    "context nobody runs",
    "[oscquery][mirror][dense]")
{
  auto ctx = std::make_shared<network_context>();
  auto proto = std::make_unique<dense_mirror_protocol>(ctx, "ws://127.0.0.1:9", 0);
  auto& p = *proto;
  auto dev = std::make_unique<generic_device>(std::move(proto), "mirror");

  auto t0 = clk::now();
  p.connect();
  CHECK(seconds_since(t0) < 0.5);
  t0 = clk::now();
  p.stop();
  CHECK(seconds_since(t0) < 0.5);
  t0 = clk::now();
  dev.reset();
  CHECK(seconds_since(t0) < 0.5);
}
