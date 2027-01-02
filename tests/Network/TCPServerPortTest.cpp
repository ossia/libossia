#include <ossia/network/context.hpp>
#include <ossia/network/sockets/tcp_socket.hpp>

#include <boost/asio/ip/tcp.hpp>

#include "include_catch.hpp"

#include <chrono>
#include <string>
#include <thread>

using namespace std::chrono_literals;

TEST_CASE("tcp_server_port_in_use_is_reported", "[tcp_server]")
{
  auto ctx = std::make_shared<ossia::net::network_context>();
  const std::string bind = GENERATE("0.0.0.0", "127.0.0.1");
  CAPTURE(bind);
  ossia::net::inbound_socket_configuration conf{};
  conf.bind = bind;
  conf.port = 0;
  ossia::net::tcp_server first{conf, ctx};
  conf.port = first.m_acceptor.local_endpoint().port();
  REQUIRE_THROWS((ossia::net::tcp_server{conf, ctx}));
}

// The connections a server leaves behind do not hold its port
TEST_CASE("tcp_server_takes_its_port_back", "[tcp_server]")
{
  using tcp = boost::asio::ip::tcp;
  ossia::net::inbound_socket_configuration conf{};
  conf.bind = "127.0.0.1";
  conf.port = 0;
  for(int i = 0; i < 5; i++)
  {
    auto ctx = std::make_shared<ossia::net::network_context>();
    ossia::net::tcp_server server{conf, ctx};
    conf.port = server.m_acceptor.local_endpoint().port();

    tcp::socket client{ctx->context};
    client.connect({boost::asio::ip::address_v4::loopback(), conf.port});
    auto accepted = server.m_acceptor.accept();
    accepted.close();
    std::this_thread::sleep_for(20ms);
  }
}
