#include <ossia/network/sockets/websocket_server_interface.hpp>

namespace ossia::net
{
websocket_server_interface::~websocket_server_interface() = default;

uint16_t websocket_server_interface::local_port() const noexcept
{
  return 0;
}
}
