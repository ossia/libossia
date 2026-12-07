// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// What a server and its clients listen to, by address, when a node is
// renamed or removed.
//
// Renamed: renaming the container /foo moves what is listened to at /foo and
// under it, and nothing else (not /foobar), both in what the device itself
// listens to and in what each client listens to.
//
// Removed: a client that listened to a removed node does not listen to the
// node created later at the same address; a mirror that still follows the
// address sends LISTEN again when PATH_ADDED says the node is back.
#include <ossia/detail/config.hpp>

#include <ossia/detail/mutex.hpp>
#include <ossia/network/base/osc_address.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/network/sockets/websocket_server.hpp>
#include <ossia/network/value/value_conversion.hpp>
#include <ossia/protocols/oscquery/oscquery_client_asio.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "include_catch.hpp"
#include "OSCQueryHttpTestUtils.hpp"

#include <boost/asio/ip/udp.hpp>
#include <boost/endian/conversion.hpp>

#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace ossia;
using namespace ossia::net;
using namespace std::chrono_literals;

namespace
{
//! "<address> ,f <f>" as one OSC message
std::string osc_float_message(const std::string& address, float f)
{
  std::string m = address;
  m.append(4 - m.size() % 4, '\0');
  m += ",f";
  m.append(2, '\0');
  uint32_t bits;
  std::memcpy(&bits, &f, 4);
  bits = boost::endian::native_to_big(bits);
  m.append(reinterpret_cast<const char*>(&bits), 4);
  return m;
}

void send_udp(int port, const std::string& data)
{
  boost::asio::io_context ctx;
  boost::asio::ip::udp::socket sock{ctx, boost::asio::ip::udp::v4()};
  sock.send_to(
      boost::asio::buffer(data),
      {boost::asio::ip::make_address("127.0.0.1"), (unsigned short)port});
}

bool wait_for(const std::function<bool()>& f, std::chrono::milliseconds d = 2000ms)
{
  for(auto end = std::chrono::steady_clock::now() + d;
      std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(10ms))
    if(f())
      return true;
  return f();
}

float value_of(parameter_base& p)
{
  return ossia::convert<float>(p.value());
}

parameter_base* make_float(node_base& root, const std::string& address)
{
  return ossia::net::create_node(root, address).create_parameter(val_type::FLOAT);
}

// An asio server that shows what its first client listens to, and keeps the
// text frames its clients send
struct inspected_server : ossia::oscquery_asio::oscquery_server_protocol
{
  inspected_server(network_context_ptr ctx, uint16_t osc_port, uint16_t ws_port)
      : oscquery_server_protocol{std::move(ctx), osc_port, ws_port}
  {
    m_websocketServer->set_message_handler(
        [this](
            const connection_handler& hdl, websocketpp::frame::opcode::value op,
            const std::string& str) -> ossia::net::server_reply {
      switch(op)
      {
        case websocketpp::frame::opcode::value::TEXT: {
          {
            std::lock_guard l{texts_mutex};
            texts.push_back(str);
          }
          return on_text_ws_message(hdl, str);
        }
        case websocketpp::frame::opcode::value::BINARY:
          return on_binary_ws_message(hdl, str);
        default:
          return {};
      }
    });
  }

  //! The parameter the first client listens to at that address; null when
  //! it listens to nothing there
  parameter_base* listened(const std::string& address)
  {
    ossia::lock_t lock(m_clientsMutex);
    if(m_clients.empty())
      return nullptr;
    auto& client = *m_clients.front();
    std::lock_guard lck{client.listeningMutex};
    auto it = client.listening.find(address);
    return it != client.listening.end() ? it->second : nullptr;
  }

  //! How many text frames the clients sent that hold both texts
  int received(const std::string& a, const std::string& b)
  {
    std::lock_guard l{texts_mutex};
    int n = 0;
    for(auto& t : texts)
      n += t.find(a) != std::string::npos && t.find(b) != std::string::npos;
    return n;
  }

  std::mutex texts_mutex;
  std::vector<std::string> texts;
};

struct asio_server
{
  asio_server(uint16_t osc_port, uint16_t ws_port)
      : proto{new inspected_server{ctx, osc_port, ws_port}}
      , dev{std::make_unique<generic_device>(
            std::unique_ptr<protocol_base>(proto), "listen_moved_asio")}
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
  inspected_server* proto{};
  std::unique_ptr<generic_device> dev;
  std::thread thread;
};

// /foo/bar and /foobar, a callback on /foobar, a client that listens to
// both; /foo becomes /baz. listened, when given, tells what the server's
// client listens to at an address.
void rename_container(
    generic_device& dev, int osc_port, int ws_port,
    const std::function<parameter_base*(const std::string&)>& listened)
{
  auto& root = dev.get_root_node();
  auto bar = make_float(root, "/foo/bar");
  auto foobar = make_float(root, "/foobar");
  std::atomic_int called{0};
  foobar->add_callback([&](const ossia::value&) { called++; });

  ossia_test::raw_ws_client c{ws_port};
  REQUIRE(c.connected());
  c.send(R"({"COMMAND":"LISTEN","DATA":"/foo/bar"})");
  c.send(R"({"COMMAND":"LISTEN","DATA":"/foobar"})");
  if(listened)
    REQUIRE(wait_for([&] { return listened("/foo/bar") && listened("/foobar"); }));
  else
    std::this_thread::sleep_for(300ms);

  // Before the rename, what a client writes to /foobar reaches its callback
  send_udp(osc_port, osc_float_message("/foobar", 1.f));
  REQUIRE(wait_for([&] { return called == 1; }));

  find_node(root, "/foo")->set_name("baz");
  REQUIRE(wait_for([&] { return c.count("PATH_RENAMED") == 1; }));
  REQUIRE(find_node(root, "/baz/bar"));

  // /foobar was not renamed: what a client writes there still reaches it
  send_udp(osc_port, osc_float_message("/foobar", 2.f));
  wait_for([&] { return called == 2; }, 1000ms);
  CHECK(value_of(*foobar) == 2.f);
  CHECK(called == 2);

  if(listened)
  {
    // The client listens to the parameter under the renamed container at
    // its new address, and to /foobar where it was
    CHECK(listened("/baz/bar") == bar);
    CHECK(listened("/foo/bar") == nullptr);
    CHECK(listened("/foobar") == foobar);
  }
}
}

TEST_CASE("test_oscquery_rename_container_keeps_listens", "[oscquery][rename-listen]")
{
  SECTION("websocketpp server")
  {
    auto proto = new ossia::oscquery::oscquery_server_protocol{1817, 5816};
    generic_device dev{std::unique_ptr<protocol_base>(proto), "listen_moved"};
    rename_container(dev, 1817, 5816, {});
  }
  SECTION("asio server")
  {
    asio_server s{1818, 5817};
    rename_container(*s.dev, 1818, 5817, [&](const std::string& a) {
      return s.proto->listened(a);
    });
  }
}

TEST_CASE("test_oscquery_removed_node_loses_listens", "[oscquery][removed-listen]")
{
  asio_server s{1819, 5818};
  auto& root = s.dev->get_root_node();
  make_float(root, "/group/f");
  auto keep = make_float(root, "/keep");

  ossia_test::raw_ws_client c{5818};
  REQUIRE(c.connected());
  c.send(R"({"COMMAND":"LISTEN","DATA":"/group/f"})");
  c.send(R"({"COMMAND":"LISTEN","DATA":"/keep"})");
  REQUIRE(wait_for(
      [&] { return s.proto->listened("/group/f") && s.proto->listened("/keep"); }));

  root.remove_child("group");
  REQUIRE(wait_for([&] { return c.count("PATH_REMOVED") >= 1; }));
  // Nothing is listened to at the address of a node that is gone
  CHECK(s.proto->listened("/group/f") == nullptr);
  CHECK(s.proto->listened("/keep") == keep);

  // A node created there later is listened to once the client asks for it
  auto f = make_float(root, "/group/f");
  c.send(R"({"COMMAND":"LISTEN","DATA":"/group/f"})");
  CHECK(wait_for([&] { return s.proto->listened("/group/f") == f; }));
}

TEST_CASE("test_oscquery_mirror_listens_again", "[oscquery][listen-again]")
{
  asio_server s{1819, 5819};
  auto& root = s.dev->get_root_node();
  make_float(root, "/group/f");

  auto mirror_proto = new ossia::oscquery::oscquery_mirror_protocol{
      "ws://127.0.0.1:5819", 10810};
  generic_device mirror{std::unique_ptr<protocol_base>(mirror_proto), "mirror"};
  REQUIRE(mirror_proto->update(mirror.get_root_node()));
  node_base* node{};
  REQUIRE(wait_for([&] {
    mirror_proto->run_commands();
    node = find_node(mirror.get_root_node(), "/group/f");
    return node && node->get_parameter();
  }));

  // Followed by the mirror: it sends LISTEN
  std::atomic_int called{0};
  node->get_parameter()->add_callback([&](const ossia::value&) { called++; });
  REQUIRE(wait_for([&] { return s.proto->received("LISTEN", "/group/f") == 1; }));

  // Removed, then created again on the server
  root.remove_child("group");
  wait_for(
      [&] {
    mirror_proto->run_commands();
    return false;
  },
      500ms);
  auto f = make_float(root, "/group/f");

  // The mirror asks again
  const bool again = wait_for(
      [&] {
    mirror_proto->run_commands();
    return s.proto->received("LISTEN", "/group/f") >= 2;
  },
      3000ms);
  INFO("LISTEN sent " << s.proto->received("LISTEN", "/group/f") << " time(s)");
  CHECK(again);
  CHECK(wait_for([&] { return s.proto->listened("/group/f") == f; }));

  // and gets the values of the new node
  f->push_value(0.75f);
  CHECK(wait_for(
      [&] {
    mirror_proto->run_commands();
    auto n = find_node(mirror.get_root_node(), "/group/f");
    return n && n->get_parameter() && value_of(*n->get_parameter()) == 0.75f;
  },
      2000ms));
}
