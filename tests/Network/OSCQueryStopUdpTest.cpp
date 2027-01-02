// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
// OSC datagrams arrive without pause while an OSCQuery server is removed from
// another thread, as a host that runs the network context on a thread of its
// own does. A datagram being handled must not outlive the server it is handed
// to, and removing the server must not wait forever for it. Best run under
// AddressSanitizer.
#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/local/local.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

#include "include_catch.hpp"

#include <boost/asio/ip/udp.hpp>
#include <boost/endian/conversion.hpp>

#include <atomic>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>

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
}

TEST_CASE("test_oscquery_server_removed_while_datagrams_arrive", "[oscquery][stop]")
{
  const bool echo = GENERATE(false, true);
  INFO((echo ? "echo" : "no echo"));
  constexpr unsigned short osc_port = 1795;
  constexpr unsigned short ws_port = 5795;

  std::atomic_bool flood{true};
  std::thread sender{[&] {
    boost::asio::io_context io;
    boost::asio::ip::udp::socket sock{io, boost::asio::ip::udp::v4()};
    const boost::asio::ip::udp::endpoint to{
        boost::asio::ip::make_address("127.0.0.1"), osc_port};
    const std::string m = osc_float_message("/p", 0.5f);
    boost::system::error_code ec;
    while(flood)
      sock.send_to(boost::asio::buffer(m), to, 0, ec);
  }};

  const int rounds = 150;
  for(int round = 0; round < rounds; round++)
  {
    auto ctx = std::make_shared<ossia::net::network_context>();
    ossia::net::generic_device dev{
        std::make_unique<ossia::net::multiplex_protocol>(), "stop_udp"};
    dev.set_echo(echo);
    ossia::net::find_or_create_node(dev.get_root_node(), "/p")
        .create_parameter(ossia::val_type::FLOAT);
    auto& multiplex = static_cast<ossia::net::multiplex_protocol&>(dev.get_protocol());
    auto server = std::make_unique<ossia::oscquery_asio::oscquery_server_protocol>(
        ctx, osc_port, ws_port);
    auto* exposed = server.get();
    multiplex.expose_to(std::move(server));
    std::thread net{[ctx] { ctx->run(); }};
    std::this_thread::sleep_for(std::chrono::microseconds(1500 + 53 * (round % 40)));
    multiplex.stop_expose_to(*exposed);
    ctx->context.stop();
    net.join();
  }
  flood = false;
  sender.join();
  SUCCEED();
}
