#pragma once
#include <ossia/network/sockets/configuration.hpp>
#include <ossia/network/sockets/websocket_header_client.hpp>
#include <ossia/network/sockets/websocket_simple_beast.hpp>

#include <boost/asio/io_context.hpp>

#include <string>

namespace ossia::net
{
struct websocket_simple_client : websocket_simple_header_client
{
  using websocket_client = websocket_simple_header_client;

  websocket_simple_client(
      const ws_client_configuration& conf, boost::asio::io_context& ctx)
      : websocket_simple_header_client{ctx}
      , m_host{conf.url}
  {
  }

  void stop() { close(); }

  std::string m_host;
};

using websocket_simple_server = websocket_simple_server_beast;
}
