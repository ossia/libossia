// The type tag of an impulse that an OSCQuery server sends: I, alone as in a
// bundle, whether it comes from the host or from another client. The two
// servers, on the WebSocket and over UDP.
#include "OSCQueryHttpTestUtils.hpp"
#include "TestUtils.hpp"
#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/network/base/bundle.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/oscquery/detail/json_writer.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include <boost/asio/ip/udp.hpp>

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace ossia;
using namespace ossia::net;
using namespace std::chrono_literals;

namespace
{
// /go, with the type tag I and with none
const std::string tagged{"/go\0,I\0\0", 8};
const std::string untagged{"/go\0,\0\0\0", 8};

// The datagrams that reach a port of this machine
struct udp_sink
{
  boost::asio::io_context ctx;
  boost::asio::ip::udp::socket socket{
      ctx, {boost::asio::ip::make_address_v4("127.0.0.1"), 0}};
  std::mutex mutex;
  std::vector<std::string> received;
  std::atomic_bool done{false};
  std::thread thread{[this] {
    socket.non_blocking(true);
    char buf[2048];
    while(!done)
    {
      boost::system::error_code ec;
      const auto n = socket.receive(boost::asio::buffer(buf), 0, ec);
      if(n > 0 && !ec)
      {
        std::lock_guard l{mutex};
        received.emplace_back(buf, n);
      }
      else
        std::this_thread::sleep_for(2ms);
    }
  }};
  ~udp_sink()
  {
    done = true;
    thread.join();
  }
  std::vector<std::string> messages()
  {
    std::lock_guard l{mutex};
    return received;
  }
  int port() const { return socket.local_endpoint().port(); }
};

template <typename Client>
int count(Client& c, const std::string& packet)
{
  int n = 0;
  for(auto& m : c.messages())
    n += m == packet;
  return n;
}

template <typename Client>
bool gets(Client& c, const std::string& packet, int times)
{
  for(int i = 0; i < 300 && count(c, packet) < times; i++)
    std::this_thread::sleep_for(10ms);
  return count(c, packet) == times;
}

void check_impulses(generic_device& dev, int ws_port, bool bundles)
{
  dev.set_echo(true);
  auto go = find_or_create_node(dev, "/go").create_parameter(val_type::IMPULSE);
  auto level = find_or_create_node(dev, "/level").create_parameter(val_type::FLOAT);

  ossia_test::raw_ws_client writer{ws_port}, on_ws{ws_port}, on_udp{ws_port};
  REQUIRE(writer.connected());
  REQUIRE(on_ws.connected());
  REQUIRE(on_udp.connected());
  udp_sink sink;
  on_udp.send(
      ossia::oscquery::json_writer::start_osc_streaming(sink.port(), 0).GetString());
  std::this_thread::sleep_for(300ms);

  // From the host
  go->push_value(impulse{});
  CHECK(gets(on_ws, tagged, 1));
  CHECK(gets(sink, tagged, 1));

  // From another client, with the type tag or with none: both are read
  writer.client.send_binary_message(untagged);
  CHECK(gets(on_ws, tagged, 2));
  CHECK(gets(sink, tagged, 2));
  writer.client.send_binary_message(tagged);
  CHECK(gets(on_ws, tagged, 3));
  CHECK(gets(sink, tagged, 3));

  // Critical: on the WebSocket for all
  go->set_critical(true);
  go->push_value(impulse{});
  CHECK(gets(on_ws, tagged, 4));
  CHECK(gets(on_udp, tagged, 1));
  go->set_critical(false);

  CHECK(count(on_ws, untagged) == 0);
  CHECK(count(on_udp, untagged) == 0);
  CHECK(count(sink, untagged) == 0);

  // In a bundle: the same message, as before
  if(bundles)
  {
    go->set_value_quiet(impulse{});
    level->set_value_quiet(0.5f);
    const std::vector<const parameter_base*> both{go, level};
    dev.get_protocol().push_bundle(both);
    int n = 0;
    for(int i = 0; i < 300 && n == 0; i++)
    {
      std::this_thread::sleep_for(10ms);
      for(auto& m : on_ws.messages())
        n += m.rfind("#bundle", 0) == 0 && m.find(tagged) != std::string::npos;
    }
    CHECK(n == 1);
  }
}
}

TEST_CASE("an impulse leaves the server of the C API with its type tag", "[impulse-tag]")
{
  auto proto = std::make_unique<ossia::oscquery::oscquery_server_protocol>(1780, 5780);
  generic_device dev{std::move(proto), "A"};
  check_impulses(dev, 5780, false);
}

TEST_CASE("an impulse leaves the asio server with its type tag", "[impulse-tag]")
{
  auto ctx = ossia::net::create_network_context();
  auto proto = std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(
      ctx, 1781, 5781, false);
  generic_device dev{std::move(proto), "A"};
  std::thread net{[&] { ossia::net::run_network_context(*ctx); }};
  check_impulses(dev, 5781, true);
  ossia::net::stop_network_context(*ctx);
  net.join();
}
