#include "resolve.hpp"

#include <ossia/network/context_functions.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/basic_resolver.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>

namespace ossia
{

static bool is_local_v4(boost::asio::ip::address_v4 addr)
{
  struct range
  {
    uint32_t min, max;
  };
  static const range local_range[3]
      = {{
             .min = boost::asio::ip::make_address_v4("10.0.0.0").to_uint(),
             .max = boost::asio::ip::make_address_v4("10.255.255.255").to_uint(),
         },
         {
             .min = boost::asio::ip::make_address_v4("172.16.0.0").to_uint(),
             .max = boost::asio::ip::make_address_v4("172.31.255.255").to_uint(),
         },
         {
             .min = boost::asio::ip::make_address_v4("192.168.0.0").to_uint(),
             .max = boost::asio::ip::make_address_v4("192.168.255.255").to_uint(),
         }};

  auto ip = addr.to_uint();
  return (ip >= local_range[0].min && ip <= local_range[0].max)
         || (ip >= local_range[1].min && ip <= local_range[1].max)
         || (ip >= local_range[2].min && ip <= local_range[2].max);
}

static bool is_local_v6(boost::asio::ip::address_v6 addr)
{
  auto bytes = addr.to_bytes();
  return (bytes[0] & 0xfe) == 0xfc;
}

static bool is_local_address(const boost::asio::ip::address& addr)
{
  if(addr.is_v4())
    return is_local_v4(addr.to_v4());
  if(addr.is_v6())
    return is_local_v6(addr.to_v6());
  return false;
}

static std::optional<resolved_url>
process_resolve_results(resolved_url ret, auto results)
{
  // 1. Give priority to localhost
  for(auto& result : results)
  {
    if(result.endpoint().address().is_loopback())
    {
      ossia::logger().info(
          "-> Resolved {} as a loopback ip", result.endpoint().address().to_string());
      ret.host = result.endpoint().address().to_string();
      return ret;
    }
  }

  // 2. Give priority to local addresses
  for(auto& result : results)
  {
    const auto& addr = result.endpoint().address();
    if(is_local_address(addr))
    {
      ret.host = addr.to_string();
      ossia::logger().info("-> Resolved {} as a local network address", ret.host);
      return ret;
    }
  }

  // 3. Anything else
  for(auto& result : results)
  {
    if(const auto& addr = result.endpoint().address(); addr.is_v4())
    {
      ret.host = addr.to_string();
      ossia::logger().info("-> Resolved {} as an internet address", ret.host);
      return ret;
    }
  }
  for(auto& result : results)
  {
    const auto& addr = result.endpoint().address();
    ret.host = addr.to_string();
    ossia::logger().info("-> Resolved {} as an internet address (v6)", ret.host);
    return ret;
  }

  ossia::logger().info("-> Failed to resolve", ret.host);
  return std::nullopt;
}

splitted_host_and_port url_to_host_and_port(std::string_view url)
{
  splitted_host_and_port ret;

  std::string_view rest = url;
  if(auto scheme = rest.find("://"); scheme != std::string_view::npos)
    rest = rest.substr(scheme + 3);
  rest = rest.substr(0, rest.find('/'));

  ret.port = "80";
  if(rest.starts_with('['))
  {
    const auto close = rest.find(']');
    if(close == std::string_view::npos)
    {
      ret.host = rest;
      return ret;
    }
    ret.host = rest.substr(1, close - 1);
    rest = rest.substr(close + 1);
    if(rest.starts_with(':') && rest.size() > 1)
      ret.port = rest.substr(1);
    return ret;
  }

  const auto port_idx = rest.find(':');
  if(port_idx != std::string_view::npos
     && rest.find(':', port_idx + 1) == std::string_view::npos)
  {
    ret.host = rest.substr(0, port_idx);
    ret.port = rest.substr(port_idx + 1);
  }
  else
  {
    ret.host = rest;
  }

  return ret;
}

static std::string ip_literal(std::string_view host)
{
  if(host.size() >= 2 && host.front() == '[' && host.back() == ']')
    host = host.substr(1, host.size() - 2);
  std::string ret{host};
  if(auto zone = ret.find("%25"); zone != std::string::npos)
    ret.erase(zone + 1, 2);
  return ret;
}

template <typename Proto>
std::optional<resolved_url>
resolve_sync_v4(const std::string_view host, const std::string_view port)
{
  ossia::logger().info("Resolving {}@{}", host, port);
  if(host.empty() || port.empty())
    return std::nullopt;

  try
  {
    resolved_url ret;
    ret.port = port;

    {
      boost::system::error_code ec;
      const auto literal = ip_literal(host);
      auto addr = boost::asio::ip::make_address(literal, ec);
      if(!ec)
      {
        ret.host = addr.is_v6() ? addr.to_string() : std::string(host);
        ret.protocol = addr.is_v6() ? Proto::v6().protocol() : Proto::v4().protocol();
        ret.family = addr.is_v6() ? Proto::v6().family() : Proto::v4().family();
        return ret;
      }
    }

    ossia::net::start_winsock();
    boost::asio::io_context io_service;
    typename Proto::resolver resolver(io_service);

    boost::system::error_code ec;
    auto results = resolver.resolve(
        Proto::v4(), host, port, boost::asio::ip::resolver_base::numeric_service, ec);
    if(!ec)
    {
      ret.protocol = Proto::v4().protocol();
      ret.family = Proto::v4().family();
      if(auto resolved = process_resolve_results(ret, results))
        return resolved;
    }

    results = resolver.resolve(
        Proto::v6(), host, port, boost::asio::ip::resolver_base::numeric_service);
    ret.protocol = Proto::v6().protocol();
    ret.family = Proto::v6().family();
    return process_resolve_results(ret, results);
  }
  catch(const std::exception& e)
  {
    ossia::logger().error("Could not resolve host: {} => {}", host, e.what());
  }
  catch(...)
  {
    ossia::logger().error("Could not resolve host: {} => unknown error");
  }
  return std::nullopt;
}

template OSSIA_EXPORT std::optional<resolved_url> resolve_sync_v4<boost::asio::ip::tcp>(
    const std::string_view host, const std::string_view port);
template OSSIA_EXPORT std::optional<resolved_url> resolve_sync_v4<boost::asio::ip::udp>(
    const std::string_view host, const std::string_view port);
}
