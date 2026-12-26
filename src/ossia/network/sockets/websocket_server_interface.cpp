#include <ossia/network/sockets/websocket_server_interface.hpp>

namespace ossia::net
{
websocket_server_interface::~websocket_server_interface() = default;

uint16_t websocket_server_interface::local_port() const noexcept
{
  return 0;
}

void websocket_server_interface::set_pong_handler(ws_pong_handler) { }

bool websocket_server_interface::ping(
    const ws_connection_handle&, std::string_view, std::chrono::milliseconds)
{
  return false;
}
}
