// A bundle that a client writes stays a bundle for the other clients: whole and
// in order, on the WebSocket and over UDP, with what the host sends meanwhile
// after what it follows. The two servers.
#include "OSCQueryHttpTestUtils.hpp"
#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/oscquery/detail/json_writer.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include <boost/asio/ip/udp.hpp>
#include <boost/endian/conversion.hpp>

#include <bit>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace ossia;
using namespace ossia::net;
using namespace std::chrono_literals;

namespace
{
void add_big(std::string& s, uint32_t v)
{
  boost::endian::native_to_big_inplace(v);
  s.append(reinterpret_cast<const char*>(&v), 4);
}

uint32_t big_at(const std::string& s, std::size_t i)
{
  return boost::endian::load_big_u32(reinterpret_cast<const unsigned char*>(s.data() + i));
}

std::string message(std::string address, float v)
{
  address.append(4 - address.size() % 4, '\0');
  address.append(",f\0\0", 4);
  add_big(address, std::bit_cast<uint32_t>(v));
  return address;
}

std::string bundle(const std::vector<std::string>& messages, char time_tag = 1)
{
  std::string b("#bundle\0\0\0\0\0\0\0\0", 15);
  b += time_tag;
  for(auto& m : messages)
  {
    add_big(b, uint32_t(m.size()));
    b += m;
  }
  return b;
}

bool is_bundle(const std::string& packet)
{
  return packet.rfind("#bundle", 0) == 0;
}

//! The messages of the packets, in the order they came
std::vector<std::string> flat(const std::vector<std::string>& packets)
{
  std::vector<std::string> out;
  for(auto& p : packets)
  {
    if(!is_bundle(p))
      out.push_back(p);
    else
      for(std::size_t i = 16; i + 4 <= p.size(); i += 4 + big_at(p, i))
        out.push_back(p.substr(i + 4, big_at(p, i)));
  }
  return out;
}

//! The OSC packets among what a client got; its JSON is left out
std::vector<std::string> packets(ossia_test::raw_ws_client& c)
{
  std::vector<std::string> out;
  for(auto& m : c.messages())
    if(!m.empty() && (m[0] == '#' || m[0] == '/'))
      out.push_back(m);
  return out;
}

struct api_server
{
  static constexpr int port = 5790;
  generic_device dev{
      std::make_unique<ossia::oscquery::oscquery_server_protocol>(1790, port), "A"};
};

struct asio_server
{
  static constexpr int port = 5791;
  network_context_ptr ctx = create_network_context();
  generic_device dev{
      std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(
          ctx, 1791, port, false),
      "A"};
  std::thread net{[this] { run_network_context(*ctx); }};
  ~asio_server()
  {
    stop_network_context(*ctx);
    net.join();
  }
};
}

TEMPLATE_TEST_CASE(
    "a client's bundle is relayed in one bundle", "[relay]", api_server, asio_server)
{
  TestType s;
  s.dev.set_echo(true);
  std::vector<parameter_base*> p;
  for(int i = 0; i < 100; i++)
    p.push_back(find_or_create_node(s.dev, "/p" + std::to_string(i))
                    .create_parameter(val_type::FLOAT));

  ossia_test::raw_ws_client writer{s.port}, reader{s.port};
  REQUIRE(writer.connected());
  REQUIRE(reader.connected());
  auto write = [&](const std::string& packet) {
    writer.client.send_binary_message(packet);
    std::this_thread::sleep_for(400ms);
  };

  SECTION("whole, its time tag not relayed")
  {
    const std::vector<std::string> values{
        message("/p0", 1.f), message("/p1", 2.f), message("/p0", 3.f)};
    write(bundle(values, 9));
    const auto got = packets(reader);
    REQUIRE(got.size() == 1);
    CHECK(got[0] == bundle(values));
    CHECK(ossia::convert<float>(p[0]->value()) == 3.f);
  }

  SECTION("one value: without a bundle")
  {
    write(bundle({message("/p0", 1.f)}));
    const auto got = packets(reader);
    REQUIRE(got.size() == 1);
    CHECK(got[0] == message("/p0", 1.f));
  }

  SECTION("a bundle in a bundle: one bundle, in order")
  {
    write(bundle(
        {message("/p0", 1.f), bundle({message("/p1", 2.f), message("/p2", 3.f)}),
         message("/p3", 4.f)}));
    const auto got = packets(reader);
    REQUIRE(got.size() == 1);
    CHECK(
        got[0]
        == bundle(
            {message("/p0", 1.f), message("/p1", 2.f), message("/p2", 3.f),
             message("/p3", 4.f)}));
  }

  SECTION("a long one: several, of at most 1400 bytes, in order")
  {
    std::vector<std::string> values;
    for(int i = 0; i < 100; i++)
      values.push_back(message("/p" + std::to_string(i), float(i)));
    write(bundle(values));
    const auto got = packets(reader);
    CHECK(got.size() == 2);
    for(auto& b : got)
      CHECK(b.size() <= 1400);
    CHECK(flat(got) == values);
  }

  SECTION("what the host sends meanwhile leaves after what it follows")
  {
    p[1]->add_callback([&](const ossia::value&) { p[0]->push_value(0.5f); });
    write(bundle({message("/p0", 1.f), message("/p1", 2.f), message("/p2", 3.f)}));
    const auto got = flat(packets(reader));
    REQUIRE(got.size() == 4);
    std::string last;
    for(auto& m : got)
      if(m.rfind("/p0", 0) == 0)
        last = m;
    CHECK(last == message("/p0", 0.5f));
    CHECK(ossia::convert<float>(p[0]->value()) == 0.5f);
  }

  SECTION("over UDP in one datagram, and on the WebSocket if a value is critical")
  {
    boost::asio::io_context ctx;
    boost::asio::ip::udp::socket udp{
        ctx, {boost::asio::ip::make_address_v4("127.0.0.1"), 0}};
    udp.non_blocking(true);
    auto datagrams = [&] {
      std::vector<std::string> out;
      char buf[2048];
      boost::system::error_code ec;
      for(std::size_t n; (n = udp.receive(boost::asio::buffer(buf), 0, ec)) > 0 && !ec;)
        out.emplace_back(buf, n);
      return out;
    };
    reader.send(
        ossia::oscquery::json_writer::start_osc_streaming(udp.local_endpoint().port(), 0)
            .GetString());
    std::this_thread::sleep_for(400ms);
    datagrams();

    const auto both = bundle({message("/p0", 1.f), message("/p1", 2.f)});
    write(both);
    const auto got = datagrams();
    REQUIRE(got.size() == 1);
    CHECK(got[0] == both);
    CHECK(packets(reader).empty());

    p[1]->set_critical(true);
    write(both);
    CHECK(datagrams().empty());
    CHECK(packets(reader) == std::vector<std::string>{both});
  }
}
