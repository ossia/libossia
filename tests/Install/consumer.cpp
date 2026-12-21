#include <ossia/detail/base64.hpp>
#include <ossia/network/context.hpp>
#include <ossia/network/sockets/websocket.hpp>
#include <ossia/network/sockets/websocket_client.hpp>
#include <ossia/network/sockets/websocket_server.hpp>
#include <ossia/protocols/oscquery/oscquery_server_asio.hpp>

int main()
{
  const unsigned char bytes[] = {0x00, 0xff, 0x10};
  if(ossia::base64_decode(ossia::base64_encode(bytes, sizeof(bytes)))
     != std::string((const char*)bytes, sizeof(bytes)))
    return 1;

  auto ctx = std::make_shared<ossia::net::network_context>();
  ossia::net::websocket_server server{ctx};
  ossia::net::websocket_client client{ctx->context, [](auto&&...) { }};
  ossia::net::websocket_simple_client simple{{.url = "ws://127.0.0.1:1"}, ctx->context};
  return client.connected() || simple.connected() ? 1 : 0;
}
