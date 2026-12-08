// The OSCQuery server (not the asio one) given a bundle: its clients get it
// as OSC bundles, over UDP when they stream, and a large bundle is split so
// that no datagram goes above 1400 bytes.
#include <ossia/detail/config.hpp>

#include <ossia/network/base/bundle.hpp>
#include <ossia/network/base/parameter_data.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/udp.hpp>

#include "include_catch.hpp"
#include "OSCQueryHttpTestUtils.hpp"

#include <oscpack/osc/OscReceivedElements.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace
{
// Receives the datagrams sent to a UDP port of the loopback, and the float
// values of the OSC messages in them
struct udp_sink
{
  explicit udp_sink(uint16_t port)
      : socket{ctx, {boost::asio::ip::make_address("127.0.0.1"), port}}
  {
    thread = std::thread{[this] {
      std::vector<char> buf(65536);
      boost::asio::ip::udp::endpoint from;
      for(;;)
      {
        boost::system::error_code ec;
        const auto n = socket.receive_from(boost::asio::buffer(buf), from, 0, ec);
        if(ec || stopping)
          return;
        std::lock_guard l{mutex};
        datagrams.push_back(n);
        try
        {
          read(oscpack::ReceivedPacket{buf.data(), std::size_t(n)});
        }
        catch(...)
        {
          malformed++;
        }
      }
    }};
  }

  ~udp_sink()
  {
    stopping = true;
    // Wakes the receiving thread up
    boost::asio::ip::udp::socket wake{ctx, boost::asio::ip::udp::v4()};
    wake.send_to(boost::asio::buffer("", 1), socket.local_endpoint());
    thread.join();
  }

  void read(const oscpack::ReceivedPacket& p)
  {
    if(p.IsBundle())
    {
      oscpack::ReceivedBundle b{p};
      for(auto it = b.ElementsBegin(); it != b.ElementsEnd(); ++it)
        read(oscpack::ReceivedPacket{it->Contents(), it->Size()});
    }
    else
    {
      oscpack::ReceivedMessage m{p};
      values.push_back(m.ArgumentsBegin()->AsFloat());
    }
  }

  void clear()
  {
    std::lock_guard l{mutex};
    datagrams.clear();
    values.clear();
  }

  // Waits until that many messages came, then a little more for any other
  void wait(std::size_t messages)
  {
    for(int i = 0; i < 300; i++)
    {
      {
        std::lock_guard l{mutex};
        if(values.size() >= messages)
          break;
      }
      std::this_thread::sleep_for(10ms);
    }
    std::this_thread::sleep_for(100ms);
  }

  boost::asio::io_context ctx;
  boost::asio::ip::udp::socket socket;
  std::thread thread;
  std::atomic_bool stopping{false};

  std::mutex mutex;
  std::vector<std::size_t> datagrams;
  std::vector<float> values;
  int malformed{};
};

struct bundle_server
{
  static constexpr int count = 400;

  bundle_server()
      : device{std::make_unique<ossia::oscquery::oscquery_server_protocol>(1824, 5824),
               "bundles"}
  {
    for(int i = 0; i < count; i++)
    {
      auto& n = ossia::net::create_node(device.get_root_node(), "/p" + std::to_string(i));
      params.push_back(n.create_parameter(ossia::val_type::FLOAT));
      params.back()->set_value_quiet(float(i));
    }
  }

  ossia::net::protocol_base& server() { return device.get_protocol(); }

  std::vector<const ossia::net::parameter_base*> parameters(int n)
  {
    return {params.begin(), params.begin() + n};
  }

  std::vector<ossia::net::full_parameter_data> raw(int n)
  {
    std::vector<ossia::net::full_parameter_data> r;
    for(int i = 0; i < n; i++)
      r.emplace_back("/p" + std::to_string(i), ossia::value{float(i)});
    return r;
  }

  ossia::net::generic_device device;
  std::vector<ossia::net::parameter_base*> params;
};

// A client that streams to the sink, and one that does not
struct clients
{
  clients()
  {
    if(!streaming.connected() || !other.connected())
      return;
    streaming.send(
        R"({"COMMAND":"START_OSC_STREAMING","DATA":{"LOCAL_SERVER_PORT":10820,"LOCAL_SENDER_PORT":0}})");
    std::this_thread::sleep_for(300ms);
  }

  bool connected() const { return streaming.connected() && other.connected(); }

  // The bundles the client that does not stream got on its WebSocket
  int ws_bundles()
  {
    std::lock_guard l{other.mutex};
    return (int)std::count_if(other.received.begin(), other.received.end(), [](auto& m) {
      return m.rfind("#bundle", 0) == 0;
    });
  }

  udp_sink sink{10820};
  ossia_test::raw_ws_client streaming{5824};
  ossia_test::raw_ws_client other{5824};
};
}

TEST_CASE("test_oscquery_server_push_bundle", "[oscquery][bundle]")
{
  bundle_server s;
  clients c;
  REQUIRE(c.connected());
  const int n = 40;

  SECTION("push_bundle of parameters")
  {
    CHECK(s.server().push_bundle(s.parameters(n)));
  }
  SECTION("push_raw_bundle")
  {
    CHECK(s.server().push_raw_bundle(s.raw(n)));
  }
  c.sink.wait(n);
  std::lock_guard l{c.sink.mutex};
  CHECK(c.sink.values.size() == std::size_t(n));
  CHECK(c.sink.datagrams.size() == 1);
  CHECK(c.sink.malformed == 0);
  for(std::size_t i = 0; i < c.sink.values.size(); i++)
    CHECK(c.sink.values[i] == float(i));
  for(int i = 0; i < 100 && c.ws_bundles() == 0; i++)
    std::this_thread::sleep_for(10ms);
  CHECK(c.ws_bundles() == 1);
}

TEST_CASE("test_oscquery_server_push_bundle_of_values", "[oscquery][bundle]")
{
  bundle_server s;
  clients c;
  REQUIRE(c.connected());

  // A parameter may come several times, each with its own value
  std::vector<ossia::bundle_element> elements{
      {s.params[0], 1.f}, {s.params[0], 2.f}, {s.params[0], 3.f}};
  SECTION("push_bundle of values")
  {
    CHECK(s.server().push_bundle(std::span<ossia::bundle_element>(elements)));
  }
  SECTION("push_bundle_bounded")
  {
    CHECK(s.server().push_bundle_bounded(std::span<ossia::bundle_element>(elements)));
  }
  c.sink.wait(3);
  std::lock_guard l{c.sink.mutex};
  CHECK(c.sink.values == std::vector<float>{1.f, 2.f, 3.f});
  CHECK(c.sink.datagrams.size() == 1);
  CHECK(c.sink.malformed == 0);
  for(int i = 0; i < 100 && c.ws_bundles() == 0; i++)
    std::this_thread::sleep_for(10ms);
  CHECK(c.ws_bundles() == 1);
}

TEST_CASE("test_oscquery_server_large_bundle_split", "[oscquery][bundle]")
{
  bundle_server s;
  clients c;
  REQUIRE(c.connected());
  const int n = bundle_server::count;

  SECTION("push_bundle of parameters")
  {
    CHECK(s.server().push_bundle(s.parameters(n)));
  }
  SECTION("push_raw_bundle")
  {
    CHECK(s.server().push_raw_bundle(s.raw(n)));
  }
  c.sink.wait(n);
  std::lock_guard l{c.sink.mutex};
  CHECK(c.sink.values.size() == std::size_t(n));
  CHECK(c.sink.malformed == 0);
  for(std::size_t i = 0; i < c.sink.values.size(); i++)
    CHECK(c.sink.values[i] == float(i));
  REQUIRE(!c.sink.datagrams.empty());
  const auto largest = *std::max_element(c.sink.datagrams.begin(), c.sink.datagrams.end());
  INFO(c.sink.datagrams.size() << " datagrams, the largest of " << largest << " bytes");
  CHECK(largest <= 1400);
  // Bundles, not one value per datagram
  CHECK(largest > 1000);
}
