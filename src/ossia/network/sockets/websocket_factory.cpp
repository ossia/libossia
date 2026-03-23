#include <ossia/network/sockets/websocket_factory.hpp>

#include <ossia/network/sockets/websocket_client_beast.hpp>

namespace ossia::net
{

std::unique_ptr<websocket_client_interface> make_websocket_client(
    boost::asio::io_context& ctx, ws_client_message_handler handler,
    websocket_backend backend)
{
  (void)backend;
  return std::make_unique<websocket_client_beast>(ctx, std::move(handler));
}

}
