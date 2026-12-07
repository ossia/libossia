// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// The application reads the HOST_INFO of the server with get_host_info()
// while the mirror takes the answer to /?HOST_INFO on its HTTP thread.
// get_host_info() copies it under a lock: the mirror must not write to it
// outside that lock. A server whose EXTENSIONS do not name OSC_STREAMING is
// enough for the mirror to write there.
#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/oscquery/oscquery_mirror.hpp>
#include <ossia/network/sockets/websocket_server.hpp>

#include "include_catch.hpp"

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>

using namespace std::chrono_literals;

namespace
{
// An OSCQuery server that answers HOST_INFO only, as another implementation
// may write it: every member there, but OSC_STREAMING not among its extensions
struct host_info_server
{
  std::shared_ptr<ossia::net::network_context> ctx
      = std::make_shared<ossia::net::network_context>();
  ossia::net::websocket_server ws{ctx};
  std::thread thread;

  explicit host_info_server(uint16_t port)
  {
    ws.set_open_handler([](ossia::net::websocket_server::connection_handler) {});
    ws.set_close_handler([](ossia::net::websocket_server::connection_handler) {});
    ws.set_message_handler(
        [](ossia::net::websocket_server::connection_handler, auto,
           const std::string& text) {
      ossia::net::server_reply reply;
      reply.type = ossia::net::server_reply::data_type::json;
      if(text.find("HOST_INFO") != std::string::npos)
        reply.data = R"({"NAME":"other","OSC_PORT":1800,"OSC_TRANSPORT":"UDP",)"
                     R"("EXTENSIONS":{"VALUE":true,"LISTEN":true}})";
      return reply;
    });
    ws.listen(port);
    thread = std::thread{[this] { ctx->run(); }};
  }

  ~host_info_server()
  {
    ws.stop();
    ctx->context.stop();
    thread.join();
  }
};
}

TEST_CASE(
    "test_oscquery_mirror_get_host_info_while_it_is_answered",
    "[oscquery][mirror][host_info]")
{
  host_info_server server{5800};

  for(int round = 0; round < 20; round++)
  {
    INFO("round " << round);
    auto p = std::make_unique<ossia::oscquery::oscquery_mirror_protocol>(
        "ws://127.0.0.1:5800", 10800);
    auto* mirror = p.get();

    std::atomic_bool stop{false};
    std::atomic_int seen{0};
    std::thread reader{[&] {
      while(!stop)
      {
        // The OSC port the server declares: there once the answer is taken
        // (the reader of HOST_INFO keeps no NAME)
        auto info = mirror->get_host_info();
        if(info.osc_port.value_or(0) == 1800)
          seen++;
        for(auto& [name, on] : info.extensions)
          (void)on;
      }
    }};

    std::unique_ptr<ossia::net::generic_device> dev;
    try
    {
      dev = std::make_unique<ossia::net::generic_device>(std::move(p), "mirror");
      for(int i = 0; i < 2000 && seen == 0; i++)
        std::this_thread::sleep_for(1ms);
      std::this_thread::sleep_for(20ms);
    }
    catch(...)
    {
    }
    stop = true;
    reader.join();

    REQUIRE(dev);
    REQUIRE(seen > 0);
    // What the server declared, and nothing more: what the mirror looks up
    // in it is not added to it
    const auto info = mirror->get_host_info();
    CHECK(info.osc_port.value_or(0) == 1800);
    CHECK(info.extensions.size() == 2);
    CHECK(info.extensions.find("OSC_STREAMING") == info.extensions.end());
  }
}
