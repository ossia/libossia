#pragma once

#include <memory>
#include <string>
#include <string_view>

namespace ossia::net
{

/// WebSocket frame opcode
enum class ws_opcode
{
  text,
  binary
};

/// Type-erased connection handle for WebSocket connections.
/// Both websocketpp and beast use weak_ptr<void> for this purpose.
using ws_connection_handle = std::weak_ptr<void>;

/// Parsed pieces of a ws://, wss://, http:// or https:// URI.
struct ws_parsed_uri
{
  std::string host;
  std::string port;
  std::string path;
  bool secure{false}; // true for wss:// or https://
  bool valid{true};
};

/// Parses a URI of the form scheme://[userinfo@]host[:port][/path][?query].
/// The scheme (any case) can be ws://, wss://, http:// or https://; if missing
/// it is treated as ws://. An IPv6 literal is written in brackets, with its
/// zone as %25zone; the brackets are removed from `host`. When no port is
/// specified, the default depends on the scheme: 443 for secure, 80 otherwise.
/// The fragment is dropped.
inline ws_parsed_uri parse_websocket_uri(std::string_view uri)
{
  ws_parsed_uri out;
  std::string_view sv = uri;

  auto starts_with_ci = [](std::string_view s, std::string_view prefix) {
    if(s.size() < prefix.size())
      return false;
    for(std::size_t i = 0; i < prefix.size(); i++)
    {
      char c = s[i];
      if(c >= 'A' && c <= 'Z')
        c = char(c - 'A' + 'a');
      if(c != prefix[i])
        return false;
    }
    return true;
  };

  if(starts_with_ci(sv, "wss://"))
  {
    sv.remove_prefix(6);
    out.secure = true;
  }
  else if(starts_with_ci(sv, "https://"))
  {
    sv.remove_prefix(8);
    out.secure = true;
  }
  else if(starts_with_ci(sv, "ws://"))
  {
    sv.remove_prefix(5);
  }
  else if(starts_with_ci(sv, "http://"))
  {
    sv.remove_prefix(7);
  }

  if(auto frag = sv.find('#'); frag != std::string_view::npos)
    sv = sv.substr(0, frag);

  auto authority_end = sv.find_first_of("/?");
  if(authority_end != std::string_view::npos)
  {
    if(sv[authority_end] == '?')
      out.path = "/";
    out.path.append(sv.substr(authority_end));
    sv = sv.substr(0, authority_end);
  }
  else
  {
    out.path = "/";
  }

  if(auto at = sv.rfind('@'); at != std::string_view::npos)
    sv.remove_prefix(at + 1);

  std::string_view port;
  if(!sv.empty() && sv.front() == '[')
  {
    auto close = sv.find(']');
    if(close == std::string_view::npos)
    {
      out.valid = false;
      out.host.assign(sv);
    }
    else
    {
      auto literal = sv.substr(1, close - 1);
      if(auto zone = literal.find("%25"); zone != std::string_view::npos)
      {
        out.host.assign(literal.substr(0, zone));
        out.host += '%';
        out.host.append(literal.substr(zone + 3));
      }
      else
      {
        out.host.assign(literal);
      }
      sv = sv.substr(close + 1);
      if(!sv.empty())
      {
        if(sv.front() == ':')
          port = sv.substr(1);
        else
          out.valid = false;
      }
    }
  }
  else
  {
    auto first = sv.find(':');
    if(first != std::string_view::npos && sv.find(':', first + 1) != std::string_view::npos)
    {
      out.host.assign(sv);
    }
    else if(first != std::string_view::npos)
    {
      out.host.assign(sv.substr(0, first));
      port = sv.substr(first + 1);
    }
    else
    {
      out.host.assign(sv);
    }
  }

  if(out.host.empty())
    out.valid = false;

  if(port.empty())
  {
    out.port = out.secure ? "443" : "80";
  }
  else
  {
    unsigned value = 0;
    for(char c : port)
    {
      if(c < '0' || c > '9' || value > 65535)
      {
        out.valid = false;
        break;
      }
      value = value * 10 + unsigned(c - '0');
    }
    if(value == 0 || value > 65535)
      out.valid = false;
    out.port.assign(port);
  }

  return out;
}

/// Value of the Host header for a parsed URI: an IPv6 literal goes back in
/// brackets, and the port is omitted when it is the default of the scheme.
inline std::string websocket_host_header(const ws_parsed_uri& uri)
{
  std::string out;
  out.reserve(uri.host.size() + 8);
  const bool v6 = uri.host.find(':') != std::string::npos;
  if(v6)
    out += '[';
  for(char c : uri.host)
  {
    if(v6 && c == '%')
      out += "%25";
    else
      out += c;
  }
  if(v6)
    out += ']';
  if(uri.port != (uri.secure ? "443" : "80"))
  {
    out += ':';
    out += uri.port;
  }
  return out;
}

}
