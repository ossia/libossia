#pragma once

#include <ossia/detail/config.hpp>
#include <ossia/network/sockets/websocket_client_interface.hpp>

#include <boost/asio/io_context.hpp>

#include <memory>
#include <string>

namespace ossia::net
{

/// Backend selection for the websocket client factory.
///
/// Boost.Beast (plaintext TCP only).
/// TLS (wss://) is not yet implemented in the Beast backend: a wss:// URI is
/// rejected with a failure rather than being silently downgraded to plaintext.
enum class websocket_backend
{
  automatic,
  beast,
};

/// Construct a websocket client implementing websocket_client_interface.
///
/// The returned object can be `connect()`-ed to a `ws://` or `http://` URI.
/// Secure schemes (`wss://`, `https://`) are not yet supported and the
/// connection fails rather than falling back to plaintext.
OSSIA_EXPORT
std::unique_ptr<websocket_client_interface> make_websocket_client(
    boost::asio::io_context& ctx, ws_client_message_handler handler,
    websocket_backend backend = websocket_backend::automatic);

}
