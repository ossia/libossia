// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// An OSCQuery server given port 0 lets the system choose its ports, and says
// which ones it took: get_osc_port() and get_ws_port(), HOST_INFO and mDNS.
#include <ossia/detail/config.hpp>

#include <ossia/detail/json.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/local/local.hpp>
#include <ossia/network/zeroconf/zeroconf.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "include_catch.hpp"
#include "BeastServerTestUtils.hpp"

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/ip/v6_only.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace
{
struct http_reply
{
  int status{};
  std::string body;
};

// GET <target> on 127.0.0.1:port, with a deadline; status 0 if nothing answered
http_reply http_get(int port, const std::string& target)
{
  const auto r = beast_test::http_exchange(
      uint16_t(port),
      "GET " + target + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
  return {r.status(), r.body()};
}

// An asio OSCQuery server whose cache of its WebSocket port can be cleared,
// as it is between the listen and the store of the bound port
struct forgetful_server : ossia::oscquery_asio::oscquery_server_protocol
{
  using oscquery_server_protocol::oscquery_server_protocol;
  void forget_ws_port() noexcept { m_wsPort = 0; }
};

// An asio OSCQuery server exposing a device with a float parameter /f
struct exposed_device
{
  exposed_device(const std::string& name, uint16_t osc, uint16_t ws)
      : proto{new ossia::oscquery_asio::oscquery_server_protocol{ctx, osc, ws}}
      , device{std::make_unique<ossia::net::generic_device>(
            std::unique_ptr<ossia::net::protocol_base>(proto), name)}
  {
    f = ossia::net::create_node(device->get_root_node(), "/f")
            .create_parameter(ossia::val_type::FLOAT);
    net = std::thread{[c = ctx] { c->run(); }};
  }

  ~exposed_device()
  {
    // The thread of the context ends before the server goes: nothing of the
    // server runs on it once it is destroyed
    ctx->context.stop();
    net.join();
    device.reset();
  }

  std::shared_ptr<ossia::net::network_context> ctx
      = std::make_shared<ossia::net::network_context>();
  ossia::oscquery_asio::oscquery_server_protocol* proto{};
  std::unique_ptr<ossia::net::generic_device> device;
  ossia::net::parameter_base* f{};
  std::thread net;
};

// The OSC message "/f 0.75", sent to a UDP port of this machine
void send_f(int port)
{
  static constexpr char message[]
      = {'/', 'f', 0, 0, ',', 'f', 0, 0, 0x3F, 0x40, 0, 0};
  boost::asio::io_context ctx;
  boost::asio::ip::udp::socket socket{ctx, boost::asio::ip::udp::v4()};
  socket.send_to(
      boost::asio::buffer(message),
      {boost::asio::ip::make_address("127.0.0.1"), (unsigned short)port});
}

// The server answers at the ports it says, and says them in HOST_INFO
void check_ports(exposed_device& d)
{
  const int ws = d.proto->get_ws_port();
  const int osc = d.proto->get_osc_port();
  INFO("WebSocket port " << ws << ", OSC port " << osc);
  CHECK(ws > 0);
  CHECK(osc > 0);
  REQUIRE((ws > 0 && osc > 0));

  const auto reply = http_get(ws, "/?HOST_INFO");
  REQUIRE(reply.status == 200);
  rapidjson::Document doc;
  doc.Parse(reply.body.c_str());
  REQUIRE(!doc.HasParseError());
  REQUIRE(doc.IsObject());
  REQUIRE(doc.HasMember("WS_PORT"));
  REQUIRE(doc.HasMember("OSC_PORT"));
  CHECK(doc["WS_PORT"].GetInt() == ws);
  CHECK(doc["OSC_PORT"].GetInt() == osc);

  send_f(osc);
  bool applied = false;
  for(int i = 0; i < 200 && !applied; i++)
  {
    applied = d.f->value() == ossia::value{0.75f};
    if(!applied)
      std::this_thread::sleep_for(10ms);
  }
  CHECK(applied);
}

std::string unique_name(const char* what)
{
  return std::string{"ossia_test_"} + what + "_"
         + std::to_string(
             std::chrono::steady_clock::now().time_since_epoch().count() % 1000000);
}
}

TEST_CASE("test_oscquery_port_zero", "[oscquery][port-zero]")
{
  exposed_device d{"port_zero", 0, 0};
  check_ports(d);
}

TEST_CASE("test_oscquery_port_zero_two_servers", "[oscquery][port-zero]")
{
  exposed_device a{"port_zero_a", 0, 0};
  exposed_device b{"port_zero_b", 0, 0};
  check_ports(a);
  check_ports(b);
  CHECK(a.proto->get_ws_port() != b.proto->get_ws_port());
  CHECK(a.proto->get_osc_port() != b.proto->get_osc_port());
}

TEST_CASE("test_oscquery_ports_given", "[oscquery][port-zero]")
{
  exposed_device d{"ports_given", 1851, 5851};
  CHECK(d.proto->get_osc_port() == 1851);
  CHECK(d.proto->get_ws_port() == 5851);
  check_ports(d);
}

TEST_CASE("test_oscquery_port_zero_mdns", "[oscquery][port-zero][mdns]")
{
  if(!ossia::net::zeroconf_supported())
    return;

  // The device with its ports given tells whether this machine sees its own
  // announcements
  const auto given = unique_name("given");
  const auto zero = unique_name("zero");
  exposed_device d_given{given, 1852, 5852};
  exposed_device d_zero{zero, 0, 0};

  std::vector<ossia::net::oscquery_connection_data> devices;
  try
  {
    devices = ossia::net::list_oscquery_devices();
  }
  catch(const std::exception& e)
  {
    SKIP("mDNS browsing is not available: " << e.what());
  }

  bool sees_given = false;
  int zero_port = -1;
  for(auto& dev : devices)
  {
    sees_given |= dev.name == given;
    if(dev.name == zero)
      zero_port = dev.port;
  }
  if(!sees_given)
    SKIP("this machine does not see its own mDNS announcements");

  CHECK(zero_port > 0);
  CHECK(zero_port == d_zero.proto->get_ws_port());
}

namespace
{
// A device not exposed yet, and a server given its ports, attached by hand
struct detached_server
{
  detached_server(uint16_t osc, uint16_t ws)
      : device{std::make_unique<ossia::net::multiplex_protocol>(), "retry"}
      , proto{std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(
            ctx, osc, ws)}
  {
    f = ossia::net::create_node(device.get_root_node(), "/f")
            .create_parameter(ossia::val_type::FLOAT);
    net = std::thread{[c = ctx] { c->run(); }};
  }

  ~detached_server()
  {
    ctx->context.stop();
    net.join();
    proto.reset();
  }

  // Applied once the server receives /f on its OSC port
  bool receives_f()
  {
    send_f(proto->get_osc_port());
    for(int i = 0; i < 200; i++)
    {
      if(f->value() == ossia::value{0.75f})
        return true;
      std::this_thread::sleep_for(10ms);
    }
    return false;
  }

  std::shared_ptr<ossia::net::network_context> ctx
      = std::make_shared<ossia::net::network_context>();
  ossia::net::generic_device device;
  std::unique_ptr<ossia::oscquery_asio::oscquery_server_protocol> proto;
  ossia::net::parameter_base* f{};
  std::thread net;
};

// Takes the port on every address the server would listen on: IPv6 and
// IPv4 together where the machine has IPv6, IPv4 otherwise
template <typename Socket>
void bind_any(Socket& s, uint16_t port)
{
  using proto = typename Socket::protocol_type;
  boost::system::error_code ec;
  s.open(proto::v6(), ec);
  if(!ec)
    s.set_option(boost::asio::ip::v6_only(false), ec);
  if(!ec)
    s.bind({proto::v6(), port}, ec);
  if(ec)
  {
    if(s.is_open())
      s.close(ec);
    s.open(proto::v4());
    s.bind({proto::v4(), port});
  }
}
}

TEST_CASE("test_oscquery_retry_after_ws_port_busy", "[oscquery][port-zero]")
{
  boost::asio::io_context io;
  auto busy = std::make_unique<boost::asio::ip::tcp::acceptor>(io);
  bind_any(*busy, 0);
  busy->listen();
  const uint16_t ws = busy->local_endpoint().port();

  detached_server s{0, ws};
  CHECK_THROWS(s.proto->set_device(s.device));

  busy.reset();
  REQUIRE_NOTHROW(s.proto->set_device(s.device));
  CHECK(s.proto->get_ws_port() == ws);
  CHECK(s.proto->get_osc_port() > 0);
  CHECK(s.receives_f());

  const auto reply = http_get(ws, "/?HOST_INFO");
  REQUIRE(reply.status == 200);
  rapidjson::Document doc;
  doc.Parse(reply.body.c_str());
  REQUIRE(doc.IsObject());
  CHECK(doc["OSC_PORT"].GetInt() == s.proto->get_osc_port());
}

TEST_CASE("test_oscquery_retry_after_osc_port_busy", "[oscquery][port-zero]")
{
  boost::asio::io_context io;
  auto busy = std::make_unique<boost::asio::ip::udp::socket>(io);
  bind_any(*busy, 0);
  const uint16_t osc = busy->local_endpoint().port();

  detached_server s{osc, 0};
  CHECK_THROWS(s.proto->set_device(s.device));

  busy.reset();
  REQUIRE_NOTHROW(s.proto->set_device(s.device));
  CHECK(s.proto->get_osc_port() == osc);
  CHECK(s.proto->get_ws_port() > 0);
  CHECK(s.receives_f());
}

TEST_CASE("test_oscquery_host_info_before_the_port_is_stored", "[oscquery][port-zero]")
{
  // HOST_INFO can come once the listener has its port and before the server
  // has stored it: the answer gives the port the listener has
  auto ctx = std::make_shared<ossia::net::network_context>();
  auto* proto = new forgetful_server{ctx, 0, 0};
  ossia::net::generic_device device{std::unique_ptr<ossia::net::protocol_base>(proto), "forgetful"};
  beast_test::context_runner runner{ctx};
  const int ws = proto->get_ws_port();
  REQUIRE(ws > 0);
  proto->forget_ws_port();

  const auto reply = http_get(ws, "/?HOST_INFO");
  REQUIRE(reply.status == 200);
  rapidjson::Document doc;
  doc.Parse(reply.body.c_str());
  REQUIRE(doc.IsObject());
  REQUIRE(doc.HasMember("WS_PORT"));
  CHECK(doc["WS_PORT"].GetInt() == ws);
}
