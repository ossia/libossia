// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// The mirror facing an OSCQuery server other than those of this library,
// written as the OSCQuery proposal has it:
// - PATH_ADDED gives the address of the new node and nothing else; the client
//   asks for the node. A server of this library goes on to describe it, by
//   ATTRIBUTES_CHANGED and by PATH_ADDED for its children; another does not.
// - VALUE is an array, one element per OSC argument; this library writes the
//   value of a single argument bare.
// - A node whose TYPE names no value ("TYPE": "" and "VALUE": null, what a
//   server gives for a map) has no parameter to read a value into.
#include <ossia/detail/config.hpp>

#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/network/sockets/websocket_server.hpp>
#include <ossia/network/value/value_conversion.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "include_catch.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace
{
// An OSCQuery server written by hand. Its tree is the JSON of its nodes, by
// name, under the root. It keeps every text it receives: the HTTP requests
// and the commands of its WebSocket clients.
struct other_server
{
  std::shared_ptr<ossia::net::network_context> ctx
      = std::make_shared<ossia::net::network_context>();
  ossia::net::websocket_server ws{ctx};
  std::mutex mutex;
  std::vector<ossia::net::websocket_server::connection_handler> clients;
  std::map<std::string, std::string> nodes;
  std::map<std::string, float> values;
  bool value_as_array{};
  std::vector<std::string> received;
  std::thread thread;

  explicit other_server(uint16_t port)
  {
    ws.set_open_handler([this](ossia::net::websocket_server::connection_handler hdl) {
      std::lock_guard lock{mutex};
      clients.push_back(hdl);
    });
    ws.set_close_handler([](ossia::net::websocket_server::connection_handler) {});
    ws.set_message_handler(
        [this](ossia::net::websocket_server::connection_handler, auto,
               const std::string& text) { return answer(text); });
    ws.listen(port);
    thread = std::thread{[this] { ctx->run(); }};
  }

  ~other_server()
  {
    ws.stop();
    ctx->context.stop();
    thread.join();
  }

  void add_float(const std::string& name, float v)
  {
    std::lock_guard lock{mutex};
    nodes[name] = R"({"FULL_PATH":"/)" + name + R"(","TYPE":"f","ACCESS":3,"VALUE":[)"
                  + std::to_string(v) + "]}";
    values[name] = v;
  }

  void set_value(const std::string& name, float v)
  {
    std::lock_guard lock{mutex};
    values[name] = v;
  }

  ossia::net::server_reply answer(const std::string& text)
  {
    ossia::net::server_reply reply;
    reply.type = ossia::net::server_reply::data_type::json;
    std::lock_guard lock{mutex};
    received.push_back(text);
    if(text.empty() || text[0] != '/')
      return reply; // A command
    if(text.find("HOST_INFO") != std::string::npos)
    {
      reply.data = R"({"NAME":"other","EXTENSIONS":{"VALUE":true,"LISTEN":true,"PATH_ADDED":true}})";
      return reply;
    }
    const auto query = text.find('?');
    const auto path = text.substr(0, query);
    if(path == "/")
    {
      std::string contents;
      for(auto& [name, json] : nodes)
        contents += (contents.empty() ? "\"" : ",\"") + name + "\":" + json;
      reply.data = R"({"FULL_PATH":"/","ACCESS":0,"CONTENTS":{)" + contents + "}}";
      return reply;
    }
    auto it = nodes.find(path.substr(1));
    if(it == nodes.end())
      throw ossia::node_not_found_error{path};
    if(query == std::string::npos)
      reply.data = it->second;
    else if(value_as_array)
      reply.data = R"({"VALUE":[)" + std::to_string(values[it->first]) + "]}";
    else
      reply.data = R"({"VALUE":)" + std::to_string(values[it->first]) + "}";
    return reply;
  }

  void send_text(const std::string& text)
  {
    std::vector<ossia::net::websocket_server::connection_handler> to;
    {
      std::lock_guard lock{mutex};
      to = clients;
    }
    for(auto& c : to)
      ws.send_message(c, text);
  }

  // How many texts received are that one
  int count(const std::string& what)
  {
    std::lock_guard lock{mutex};
    int n = 0;
    for(auto& t : received)
      n += t == what;
    return n;
  }
};

// A mirror, whose commands (the changes of its tree) the test runs
struct mirror
{
  ossia::oscquery::oscquery_mirror_protocol* protocol{};
  std::unique_ptr<ossia::net::generic_device> dev;

  mirror(const std::string& url, uint16_t local_port)
  {
    auto p = std::make_unique<ossia::oscquery::oscquery_mirror_protocol>(url, local_port);
    protocol = p.get();
    dev = std::make_unique<ossia::net::generic_device>(std::move(p), "mirror");
  }

  bool wait(const std::function<bool()>& done, int ms = 3000)
  {
    for(int t = 0; t < ms; t += 5)
    {
      protocol->run_commands();
      if(done())
        return true;
      std::this_thread::sleep_for(5ms);
    }
    protocol->run_commands();
    return done();
  }

  ossia::net::node_base* node(const std::string& path)
  {
    return ossia::net::find_node(dev->get_root_node(), path);
  }

  float value(const std::string& path)
  {
    auto* n = node(path);
    auto* p = n ? n->get_parameter() : nullptr;
    return p ? ossia::convert<float>(p->value()) : -1.f;
  }
};

constexpr uint16_t other_ws_port = 5804;
const std::string other_url = "ws://127.0.0.1:" + std::to_string(other_ws_port);
}

TEST_CASE("test_oscquery_mirror_reads_a_node_path_added_names", "[oscquery][mirror][path_added]")
{
  other_server s{other_ws_port};
  s.add_float("f", 0.5f);
  mirror m{other_url, 10804};
  REQUIRE(m.protocol->update(m.dev->get_root_node()));
  REQUIRE(m.node("/f"));
  // The WebSocket is up
  REQUIRE(m.wait([&] { return !m.protocol->get_host_info().extensions.empty(); }));
  std::this_thread::sleep_for(100ms);

  s.add_float("added", 1.5f);
  s.send_text(R"({"COMMAND":"PATH_ADDED","DATA":"/added"})");
  CHECK(m.wait([&] { return m.node("/added") != nullptr; }));
  CHECK(m.wait([&] { return m.value("/added") == 1.5f; }));
  // Asked once
  m.wait([] { return false; }, 500);
  CHECK(s.count("/added") == 1);
}

// A server of this library describes the nodes it adds: the mirror reads
// them as before, and asks for a node only if it stays empty.
TEST_CASE("test_oscquery_mirror_path_added_by_this_library", "[oscquery][mirror][path_added]")
{
  auto ctx = std::make_shared<ossia::net::network_context>();
  ossia::net::generic_device server{
      std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(ctx, 1805, 5805),
      "this_library"};
  ossia::net::create_node(server.get_root_node(), "/f")
      .create_parameter(ossia::val_type::FLOAT)
      ->set_value(0.5f);
  std::thread net{[ctx] { ctx->run(); }};
  {
    mirror m{"ws://127.0.0.1:5805", 10805};
    REQUIRE(m.protocol->update(m.dev->get_root_node()));
    REQUIRE(m.node("/f"));
    REQUIRE(m.wait([&] { return !m.protocol->get_host_info().extensions.empty(); }));
    std::this_thread::sleep_for(100ms);

    auto& added = ossia::net::create_node(server.get_root_node(), "/group/added");
    added.create_parameter(ossia::val_type::FLOAT)->push_value(1.5f);
    ossia::net::create_node(server.get_root_node(), "/empty");
    CHECK(m.wait([&] { return m.value("/group/added") == 1.5f; }));
    // Past the delay after which a node still empty is asked for
    m.wait([] { return false; }, 500);
    CHECK(m.node("/group"));
    CHECK(m.node("/empty"));
    CHECK(m.value("/group/added") == 1.5f);
  }
  ctx->context.stop();
  net.join();
}

TEST_CASE("test_oscquery_mirror_value_read_answered_with_an_array", "[oscquery][mirror][value]")
{
  const bool as_array = GENERATE(false, true);
  INFO((as_array ? "VALUE as an array" : "VALUE bare"));
  other_server s{other_ws_port};
  s.value_as_array = as_array;
  s.add_float("f", 0.5f);
  mirror m{other_url, 10804};
  REQUIRE(m.protocol->update(m.dev->get_root_node()));
  auto* f = m.node("/f");
  REQUIRE(f);
  REQUIRE(f->get_parameter());

  s.set_value("f", 0.25f);
  CHECK(m.protocol->pull(*f->get_parameter()));
  CHECK(m.value("/f") == 0.25f);
}

// Last: on a reader that dereferences the missing parameter, the process
// stops here
TEST_CASE("test_oscquery_mirror_reads_a_node_whose_type_names_no_value", "[oscquery][mirror][map]")
{
  other_server s{other_ws_port};
  {
    std::lock_guard lock{s.mutex};
    s.nodes["map"] = R"({"FULL_PATH":"/map","TYPE":"","ACCESS":3,"VALUE":null,)"
                     R"("RANGE":[{"MIN":0,"MAX":1}],"CONTENTS":{"below":)"
                     R"({"FULL_PATH":"/map/below","TYPE":"f","ACCESS":3,"VALUE":[0.25]}}})";
  }
  s.add_float("zz", 0.5f);
  mirror m{other_url, 10804};
  REQUIRE(m.protocol->update(m.dev->get_root_node()));

  auto* map = m.node("/map");
  REQUIRE(map);
  CHECK(map->get_parameter() == nullptr);
  CHECK(m.value("/map/below") == 0.25f);
  CHECK(m.value("/zz") == 0.5f);
}
