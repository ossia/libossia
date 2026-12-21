#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>

#include "include_catch.hpp"

#include <atomic>
#include <chrono>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#if defined(OSSIA_PROTOCOL_OSCQUERY)
#include "BeastServerTestUtils.hpp"

#include <ossia/network/base/parameter.hpp>
#include <ossia/network/common/debug.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/network/oscquery/oscquery_server.hpp>
#include <ossia/network/sockets/websocket_client_beast.hpp>
#include <ossia/network/sockets/websocket_server_beast.hpp>

using namespace beast_test;
using namespace ossia::net;

TEST_CASE("ws_beast_concurrent_send_read", "ws_beast_concurrent_send_read")
{
  constexpr int count = 3000;

  auto server_ctx = std::make_shared<network_context>();
  websocket_server_beast server{server_ctx};

  std::mutex hmtx;
  std::optional<ws_connection_handle> hdl;
  std::atomic_int from_client{};
  std::atomic_int from_client_misordered{};

  server.set_open_handler([&](ws_connection_handle h) {
    std::lock_guard l{hmtx};
    hdl = h;
  });
  server.set_close_handler([](ws_connection_handle) {});
  server.set_message_handler(
      [&](const ws_connection_handle&, ws_opcode, const std::string& msg) {
    if(msg != std::to_string(from_client.load()))
      from_client_misordered++;
    from_client++;
    return server_reply{};
  });
  server.listen(0);
  const auto port = server.local_port();
  REQUIRE(port != 0);
  context_runner server_runner{server_ctx};

  auto client_ctx = std::make_shared<network_context>();
  std::mutex rmtx;
  std::vector<std::string> received;
  websocket_client_beast client{
      client_ctx->context, [&](const ws_connection_handle&, ws_opcode, std::string& msg) {
    std::lock_guard l{rmtx};
    received.push_back(msg);
  }};
  client.connect("ws://127.0.0.1:" + std::to_string(port));
  context_runner client_runner{client_ctx};

  REQUIRE(wait_until([&] {
    std::lock_guard l{hmtx};
    return hdl.has_value() && client.connected();
  }));
  ws_connection_handle h;
  {
    std::lock_guard l{hmtx};
    h = *hdl;
  }

  // Both directions at once: the server reads while this thread writes
  std::thread client_writer{[&] {
    for(int i = 0; i < count; ++i)
      client.send_message(std::to_string(i));
  }};
  for(int i = 0; i < count; ++i)
    server.send_binary_message(h, std::to_string(i));
  client_writer.join();

  CHECK(wait_until([&] { return from_client == count; }, 20s));
  CHECK(from_client_misordered == 0);
  CHECK(wait_until(
      [&] {
    std::lock_guard l{rmtx};
    return received.size() >= count;
  },
      20s));
  {
    std::lock_guard l{rmtx};
    CHECK(received.size() == count);
    int misordered = 0;
    for(std::size_t i = 0; i < received.size(); ++i)
      if(received[i] != std::to_string(i))
        misordered++;
    CHECK(misordered == 0);
  }

  client.stop();
  server.stop();
}

TEST_CASE("ws_beast_teardown_under_load", "ws_beast_teardown_under_load")
{
  for(int round = 0; round < 5; ++round)
  {
    auto server_ctx = std::make_shared<network_context>();
    auto server = std::make_unique<websocket_server_beast>(server_ctx);

    std::atomic_bool opened{false};
    std::atomic_bool stopped{false};
    std::atomic_int messages{};
    std::atomic_int after_stop{};
    auto count = [&] {
      if(stopped)
        after_stop++;
    };
    server->set_open_handler([&](ws_connection_handle) {
      count();
      opened = true;
    });
    server->set_close_handler([&](ws_connection_handle) { count(); });
    server->set_message_handler(
        [&](const ws_connection_handle&, ws_opcode, const std::string& msg) {
      count();
      messages++;
      return server_reply{std::string{msg}};
    });
    server->listen(0);
    const auto port = server->local_port();
    context_runner server_runner{server_ctx};

    auto client_ctx = std::make_shared<network_context>();
    std::atomic_int echoes{};
    websocket_client_beast client{
        client_ctx->context,
        [&](const ws_connection_handle&, ws_opcode, std::string&) { echoes++; }};
    client.connect("ws://127.0.0.1:" + std::to_string(port));
    context_runner client_runner{client_ctx};

    REQUIRE(wait_until([&] { return opened.load() && client.connected(); }));

    std::atomic_bool done{};
    std::thread writer{[&] {
      while(!done)
      {
        client.send_message("x");
        std::this_thread::yield();
      }
    }};
    const bool loaded = wait_until([&] { return messages > 10 && echoes > 10; });

    // Reads, writes and handlers are in flight
    server->stop();
    stopped = true;
    server.reset();

    const bool disconnected = wait_until([&] { return !client.connected(); });
    done = true;
    writer.join();
    client.stop();

    CHECK(loaded);
    CHECK(disconnected);
    CHECK(after_stop == 0);
  }
}

TEST_CASE("oscquery_concurrent_push", "oscquery_concurrent_push")
{
  using namespace ossia;

  auto proto = new oscquery::oscquery_server_protocol{0, 0};
  net::generic_device server_dev{std::unique_ptr<net::protocol_base>(proto), "srv"};
  const auto ws_port = proto->get_ws_port();
  REQUIRE(ws_port != 0);

  auto param = server_dev.create_child("val")->create_parameter(ossia::val_type::INT);
  param->push_value(0);

  auto mirror = new oscquery::oscquery_mirror_protocol(
      "ws://127.0.0.1:" + std::to_string(ws_port), free_port());
  net::generic_device mirror_dev{std::unique_ptr<net::protocol_base>(mirror), "mirror"};
  mirror->update(mirror_dev.get_root_node());

  auto node = net::find_node(mirror_dev, "/val");
  REQUIRE(node);
  auto remote = node->get_parameter();
  REQUIRE(remote);

  std::atomic_int last{std::numeric_limits<int>::min()};
  std::atomic_bool in_order{};
  std::atomic_int previous{};
  std::atomic_int misordered{};
  remote->add_callback([&](const ossia::value& v) {
    auto i = v.target<int>();
    if(!i)
      return;
    if(in_order && *i != previous + 1 && !(*i == previous && *i < 0))
      misordered++;
    previous = *i;
    last = *i;
  });
  mirror->observe(*remote, true);

  // Pushes the value until the mirror has it: the first ones may go out before
  // the server knows that the mirror listens
  auto reaches_mirror = [&](int v) {
    return wait_until(
        [&] {
      param->push_value(v);
      return last == v;
    },
        10s);
  };

  // Non-critical: pushed over OSC / UDP, which may drop under a flood
  param->set_critical(false);
  REQUIRE(reaches_mirror(-1000));
  for(int i = 0; i < 3000; ++i)
    param->push_value(i);
  CHECK(reaches_mirror(-2000));

  // Critical: pushed over the WebSocket, which keeps all of them, in order
  param->set_critical(true);
  REQUIRE(reaches_mirror(-1));
  in_order = true;
  for(int i = 0; i < 3000; ++i)
    param->push_value(i);
  CHECK(wait_until([&] { return last == 2999; }, 20s));
  CHECK(misordered == 0);
}
#endif
