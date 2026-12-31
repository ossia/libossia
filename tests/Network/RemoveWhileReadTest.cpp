// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// The host removes a node, or its parameter, while a network thread applies
// to it a message of a client: the thread found the node before it left the
// tree, and uses it after.
//
// - [in-use]: the removal placed at that very moment, on another thread. What
//   was found must stay in memory until the message is applied, the observers
//   of the node be told at once, by the thread that removes it, and the
//   removal not wait for the message: the message waits for it here.
// - [flood]: the host creates and removes a node as fast as it can, and
//   a client writes to it over UDP or reads it over HTTP. Fails by a crash, or
//   under AddressSanitizer.
#include <ossia/detail/config.hpp>

#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>

#include <ossia/network/generic/generic_node.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/local/local.hpp>
#include <ossia/network/osc/detail/osc_receive.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "OSCQueryHttpTestUtils.hpp"
#include "include_catch.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/udp.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace ossia::net;
using namespace std::chrono_literals;

namespace
{
struct watched_parameter final : generic_parameter
{
  std::atomic_bool& freed;
  watched_parameter(node_base& n, std::atomic_bool& f)
      : generic_parameter{n}
      , freed{f}
  {
    set_value_type(ossia::val_type::FLOAT);
  }
  ~watched_parameter() { freed = true; }
};

// What a protocol gives to on_input_message; use is called on the parameter
struct applier
{
  std::function<void(parameter_base&)> use;
  int* unhandled{};
  void on_listened_value(parameter_base& p, device_base&, network_logger&) { use(p); }
  void on_value(parameter_base& p, device_base&) { use(p); }
  void on_value_quiet(parameter_base& p, device_base&) { use(p); }
  void on_unhandled(device_base&) { ++*unhandled; }
  void log(network_logger&) { }
};

struct observer
{
  std::thread::id told_by{};
  int times{};
  void on_deleted(const node_base&)
  {
    told_by = std::this_thread::get_id();
    times++;
  }
};

// /a/late found by a message to pattern, then removed by remove, on another
// thread, before the message is applied
void remove_in_use(
    const std::string& pattern, bool listened, bool node_goes,
    std::function<void(node_base&)> remove)
{
  // Both used until the device is gone
  observer obs;
  std::atomic_bool freed{false};
  generic_device dev{std::make_unique<multiplex_protocol>(), "A"};
  auto& a = *dev.create_child("a");
  auto& late = *a.create_child("late");
  late.set_parameter(std::make_unique<watched_parameter>(late, freed));

  late.about_to_be_deleted.connect<&observer::on_deleted>(obs);
  int removed_params = 0;
  auto count = [&](const parameter_base&) { removed_params++; };
  dev.on_parameter_removing.connect(count);

  listened_parameters listening;
  if(listened)
    listening.insert({"/a/late", late.get_parameter()});

  int applied = 0, unhandled = 0;
  network_logger logger;
  applier f{
      [&](parameter_base& p) {
    applied++;
    std::thread::id remover;
    std::thread{[&] {
      remover = std::this_thread::get_id();
      remove(a);
    }}.join();

    // Gone from the tree, and its observers told, by the thread that did it
    auto* n = find_node(dev, "/a/late");
    CHECK((n && n->get_parameter()) == false);
    CHECK(removed_params == 1);
    CHECK(obs.times == (node_goes ? 1 : 0));
    if(node_goes)
      CHECK(obs.told_by == remover);

    // Still there for the message that found it
    REQUIRE_FALSE(freed);
    p.set_value(2.f);
    CHECK(p.value() == ossia::value{2.f});
    CHECK(p.get_node().osc_address() == "/a/late");
      },
      &unhandled};
  on_input_message<false>(pattern, f, listening, dev, logger);

  CHECK(applied == 1);
  CHECK(unhandled == 0);
  CHECK(freed);
  CHECK(removed_params == 1);
  CHECK(obs.times == (node_goes ? 1 : 0));
  dev.on_parameter_removing.disconnect(count);
}

// The server of an asio context, on the thread of that context
struct asio_server
{
  std::shared_ptr<network_context> ctx = std::make_shared<network_context>();
  ossia::oscquery_asio::oscquery_server_protocol* proto{
      new ossia::oscquery_asio::oscquery_server_protocol{ctx, 0, 0}};
  std::unique_ptr<generic_device> dev{
      std::make_unique<generic_device>(std::unique_ptr<protocol_base>(proto), "A")};
  std::thread net{[c = ctx] { c->run(); }};
  ~asio_server()
  {
    ctx->context.stop();
    net.join();
  }
  int osc() const { return proto->get_osc_port(); }
  int ws() const { return proto->get_ws_port(); }
};

// The server with threads of its own
struct legacy_server
{
  std::unique_ptr<generic_device> dev{std::make_unique<generic_device>(
      std::make_unique<ossia::oscquery::oscquery_server_protocol>(1794, 5794), "A")};
  int osc() const { return 1794; }
  int ws() const { return 5794; }
};

// The host creates and removes /a/late without a pause while client is called
// again and again on another thread
template <typename Server>
void flood(Server& s, std::function<void()> client)
{
  auto& root = s.dev->get_root_node();
  auto& a = *root.create_child("a");
  std::atomic_bool done{false};
  std::atomic_int calls{0};
  std::thread writer{[&] {
    while(!done)
    {
      client();
      calls++;
    }
  }};

  long removed = 0;
  for(auto end = std::chrono::steady_clock::now() + 1500ms;
      std::chrono::steady_clock::now() < end; removed++)
  {
    auto& late = *a.create_child("late");
    late.create_parameter(ossia::val_type::FLOAT);
    if(removed % 2)
      late.remove_parameter();
    a.remove_child("late");
  }
  done = true;
  writer.join();
  CHECK(removed > 0);
  CHECK(calls > 0);

  // The server still answers
  create_node(root, "/after").create_parameter(ossia::val_type::FLOAT);
  CHECK(ossia_test::http_get(s.ws(), "/after?VALUE").status == 200);
}

// address ,f 1. ; the address with its padding
std::string osc_float(std::string address)
{
  using namespace std::string_literals;
  return address + ",f\0\0\x3f\x80\0\0"s;
}

struct udp_writer
{
  boost::asio::io_context ctx;
  boost::asio::ip::udp::socket socket{ctx, boost::asio::ip::udp::v4()};
  void send(int port, const std::string& m)
  {
    boost::system::error_code ignored;
    socket.send_to(
        boost::asio::buffer(m),
        {boost::asio::ip::make_address("127.0.0.1"), (unsigned short)port}, 0, ignored);
  }
};
}

TEST_CASE("a node removed while a message is applied to it", "[in-use]")
{
  const auto child = [](node_base& a) { a.remove_child("late"); };
  SECTION("by its address") { remove_in_use("/a/late", false, true, child); }
  SECTION("listened to") { remove_in_use("/a/late", true, true, child); }
  SECTION("by a pattern") { remove_in_use("/a/l*", false, true, child); }
  SECTION("with the other children of its parent")
  {
    remove_in_use("/a/late", false, true, [](node_base& a) { a.clear_children(); });
  }
  SECTION("with its parent")
  {
    remove_in_use("/a/late", false, true, [](node_base& a) {
      a.get_parent()->remove_child(a);
    });
  }
  SECTION("its parameter alone")
  {
    remove_in_use("/a/late", false, false, [](node_base& a) {
      a.find_child("late")->remove_parameter();
    });
  }
}

// A protocol listens to addresses: what is freed late must not end the
// listening of what took its address meanwhile
TEST_CASE("a node made again while the removed one is in use", "[in-use]")
{
  struct protocol final : protocol_base
  {
    std::vector<bool>& observed;
    explicit protocol(std::vector<bool>& o)
        : protocol_base{flags{}}
        , observed{o}
    {
    }
    bool pull(parameter_base&) override { return false; }
    bool push(const parameter_base&, const ossia::value&) override { return false; }
    bool push_raw(const full_parameter_data&) override { return false; }
    bool observe(parameter_base&, bool b) override
    {
      observed.push_back(b);
      return true;
    }
    bool update(node_base&) override { return false; }
  };
  std::vector<bool> observed;
  generic_device dev{std::make_unique<protocol>(observed), "A"};
  auto make = [&] {
    dev.create_child("late")->create_parameter(ossia::val_type::FLOAT)->add_callback(
        [](const ossia::value&) {});
  };
  make();

  listened_parameters listening;
  int unhandled = 0;
  network_logger logger;
  applier f{
      [&](parameter_base&) {
    dev.remove_child("late");
    make();
      },
      &unhandled};
  on_input_message<false>("/late", f, listening, dev, logger);
  REQUIRE(!observed.empty());
  CHECK(observed.back());
}

// The callback runs under the lock of the callbacks of the parameter: a removal
// that takes it would wait for the callback, which may wait for the removal
TEST_CASE("a node removed while its own callback runs", "[in-use]")
{
  generic_device dev{std::make_unique<multiplex_protocol>(), "A"};
  auto& late = *dev.create_child("late");
  std::atomic_bool freed{false};
  late.set_parameter(std::make_unique<watched_parameter>(late, freed));

  bool other_thread{};
  SECTION("by another thread") { other_thread = true; }
  SECTION("by the callback") { other_thread = false; }

  int calls = 0;
  late.get_parameter()->add_callback([&, copy = std::string(64, 'x')](const ossia::value&) {
    if(other_thread)
      std::thread{[&] { dev.remove_child("late"); }}.join();
    else
      dev.remove_child("late");
    REQUIRE_FALSE(freed);
    CHECK(copy == std::string(64, 'x')); // the callback itself is still there
    calls++;
  });

  listened_parameters listening;
  int unhandled = 0;
  network_logger logger;
  applier f{[](parameter_base& p) { p.set_value(1.f); }, &unhandled};
  on_input_message<false>("/late", f, listening, dev, logger);
  CHECK(calls == 1);
  CHECK(freed);
}

TEST_CASE("nothing is kept when nobody reads the tree", "[in-use]")
{
  generic_device dev{std::make_unique<multiplex_protocol>(), "A"};
  auto& late = *dev.create_child("late");
  std::atomic_bool freed{false};
  late.set_parameter(std::make_unique<watched_parameter>(late, freed));
  dev.remove_child("late");
  CHECK(freed);
}

TEST_CASE("each reading keeps what was removed since it began", "[in-use]")
{
  generic_device dev{std::make_unique<multiplex_protocol>(), "A"};
  std::atomic_bool freed[3]{};
  auto add = [&](int i) {
    auto& n = *dev.create_child(std::to_string(i));
    n.set_parameter(std::make_unique<watched_parameter>(n, freed[i]));
  };
  for(int i = 0; i < 3; i++)
    add(i);

  auto first = std::make_unique<tree_reading>(dev);
  dev.remove_child("0");
  auto second = std::make_unique<tree_reading>(dev);
  dev.remove_child("1");
  CHECK_FALSE(freed[0]);

  // Readings that always overlap must not keep everything
  first.reset();
  CHECK(freed[0]);
  CHECK_FALSE(freed[1]);

  auto third = std::make_unique<tree_reading>(dev);
  dev.remove_child("2");
  third.reset(); // the last begun ends first
  CHECK_FALSE(freed[1]);
  CHECK_FALSE(freed[2]);
  second.reset();
  CHECK(freed[1]);
  CHECK(freed[2]);
}

TEMPLATE_TEST_CASE(
    "a node removed while clients write to it and read it", "[flood]", asio_server,
    legacy_server)
{
  using namespace std::string_literals;
  TestType s;
  SECTION("OSC over UDP")
  {
    udp_writer w;
    flood(s, [&, m = osc_float("/a/late\0"s)] { w.send(s.osc(), m); });
  }
  SECTION("OSC over UDP, a pattern")
  {
    udp_writer w;
    flood(s, [&, m = osc_float("/a/l*\0\0\0"s)] { w.send(s.osc(), m); });
  }
  SECTION("HTTP")
  {
    flood(s, [&, i = 0]() mutable {
      static const char* const targets[] = {"/a/late", "/a/late?VALUE", "/a", "/"};
      ossia_test::http_get(s.ws(), targets[i++ % 4]);
      // Each GET takes a port of the machine for a while
      std::this_thread::sleep_for(200us);
    });
  }
}
