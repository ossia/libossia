#pragma once
#include <ossia/detail/config.hpp>

#include <ossia/detail/case_insensitive.hpp>
#include <ossia/detail/fmt.hpp>
#include <ossia/detail/from_chars.hpp>
#include <ossia/detail/logger.hpp>

#include <boost/asio.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ossia::net
{
using tcp = boost::asio::ip::tcp;

// Verbs are case-sensitive on the wire, but a script may well send "head":
// comparing ASCII-case-insensitively keeps a bodiless reply from being taken
// for a truncated one.
inline bool http_verb_is(std::string_view verb, std::string_view upper) noexcept
{
  return ossia::case_insensitive_equal{}(verb, upper);
}

//! The value of a header line if its field name is `name`, whatever its case
inline std::optional<std::string_view>
http_header_value(std::string_view line, std::string_view name) noexcept
{
  if(line.size() <= name.size() || line[name.size()] != ':'
     || !ossia::case_insensitive_equal{}(line.substr(0, name.size()), name))
    return std::nullopt;
  auto value = line.substr(name.size() + 1);
  while(!value.empty() && (value.front() == ' ' || value.front() == '\t'))
    value.remove_prefix(1);
  while(!value.empty()
        && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r'))
    value.remove_suffix(1);
  return value;
}

//! A bare IPv6 address goes between brackets in a Host header and an URL;
//! anything else is kept as given, port included
inline std::string http_host(std::string_view host)
{
  const auto colon = host.find(':');
  if(colon != std::string_view::npos && host.find(':', colon + 1) != std::string_view::npos
     && !host.starts_with('['))
    return "[" + std::string(host) + "]";
  return std::string(host);
}

//! Whether the last transfer coding of a Transfer-Encoding field is chunked
inline bool http_last_coding_is_chunked(std::string_view codings) noexcept
{
  if(auto comma = codings.rfind(','); comma != std::string_view::npos)
    codings.remove_prefix(comma + 1);
  while(!codings.empty() && (codings.front() == ' ' || codings.front() == '\t'))
    codings.remove_prefix(1);
  while(!codings.empty() && (codings.back() == ' ' || codings.back() == '\t'))
    codings.remove_suffix(1);
  return ossia::case_insensitive_equal{}(codings, "chunked");
}

//! Largest body a response may carry, whatever its framing
inline constexpr std::size_t http_max_body = 256 * 1024 * 1024;
//! Longest status, header, chunk size or trailer line
inline constexpr std::size_t http_max_line = 64 * 1024;

//! Matches the end of a line, and stops at http_max_line bytes without one
struct http_line_end
{
  bool* too_long;
  template <typename It>
  std::pair<It, bool> operator()(It begin, It end) const
  {
    std::size_t n = 0;
    bool cr = false;
    for(It i = begin; i != end; ++i, ++n)
    {
      if(cr && *i == '\n')
        return {++i, true};
      if(n >= http_max_line)
      {
        *too_long = true;
        return {i, true};
      }
      cr = *i == '\r';
    }
    return {begin, false};
  }
};
}

namespace boost::asio
{
template <>
struct is_match_condition<ossia::net::http_line_end> : public std::true_type
{
};
}

namespace ossia::net
{

// Full HTTP client supporting all methods, custom headers, request body.
// Success callback receives (request, status_code, response_body).
// Error callback receives (request, error_message).
template <typename Fun, typename Err>
class http_client_request
    : public std::enable_shared_from_this<http_client_request<Fun, Err>>
{
  fmt::memory_buffer m_request;

public:
  using std::enable_shared_from_this<http_client_request<Fun, Err>>::shared_from_this;

  http_client_request(
      Fun f, Err err, boost::asio::io_context& ctx, std::string_view verb,
      std::string_view host, std::string_view path,
      const std::vector<std::pair<std::string, std::string>>& headers = {},
      std::string_view body = {})
      : m_resolver(ctx)
      , m_socket(ctx)
      , m_headRequest{http_verb_is(verb, "HEAD")}
      , m_connectRequest{http_verb_is(verb, "CONNECT")}
      , m_fun{std::move(f)}
      , m_err{std::move(err)}
      , m_target{http_host(host) + std::string(path)}
  {
    m_request.reserve(256 + host.size() + path.size() + body.size());
    m_response.prepare(Fun::reserve_expect);

    // Request line: VERB /path HTTP/1.1
    fmt::format_to(fmt::appender(m_request), "{} ", verb);
    for(auto c : path)
    {
      if(c != ' ')
        fmt::format_to(fmt::appender(m_request), "{}", c);
      else
        fmt::format_to(fmt::appender(m_request), "%20");
    }
    fmt::format_to(fmt::appender(m_request), " HTTP/1.1\r\n");

    // Host header (always required)
    fmt::format_to(fmt::appender(m_request), "Host: {}\r\n", http_host(host));

    // Track which default headers the user already provided
    bool hasAccept = false;
    bool hasConnection = false;
    bool hasContentLength = false;
    bool hasContentType = false;

    // User-supplied headers
    for(const auto& [key, value] : headers)
    {
      fmt::format_to(fmt::appender(m_request), "{}: {}\r\n", key, value);
      if(ossia::case_insensitive_equal{}(key, "Accept"))
        hasAccept = true;
      else if(ossia::case_insensitive_equal{}(key, "Connection"))
        hasConnection = true;
      else if(ossia::case_insensitive_equal{}(key, "Content-Length"))
        hasContentLength = true;
      else if(ossia::case_insensitive_equal{}(key, "Content-Type"))
        hasContentType = true;
    }

    // Fill in defaults for headers the user didn't set
    if(!hasAccept)
      fmt::format_to(fmt::appender(m_request), "Accept: */*\r\n");
    if(!hasConnection)
      fmt::format_to(fmt::appender(m_request), "Connection: close\r\n");

    if(!body.empty())
    {
      if(!hasContentLength)
        fmt::format_to(
            fmt::appender(m_request), "Content-Length: {}\r\n", body.size());
      if(!hasContentType)
        fmt::format_to(
            fmt::appender(m_request), "Content-Type: application/octet-stream\r\n");
    }

    // End of headers + body
    fmt::format_to(fmt::appender(m_request), "\r\n");
    if(!body.empty())
      fmt::format_to(fmt::appender(m_request), "{}", body);
  }

  //! host:port and the request, as an error names them
  const std::string& target() const noexcept { return m_target; }

  void resolve(const std::string& server, const std::string& port)
  {
    // What an error names: the host as it is resolved, and the request
    const auto path = m_target.substr(std::min(m_target.find('/'), m_target.size()));
    m_target = http_host(server) + ":" + port + path;
    std::string_view name = server;
    if(name.size() > 2 && name.starts_with('[') && name.ends_with(']'))
      name = name.substr(1, name.size() - 2);
    m_resolver.async_resolve(
        name, port,
        [self = this->shared_from_this()](
            const boost::system::error_code& err,
            const tcp::resolver::results_type& endpoints) {
      self->handle_resolve(err, endpoints);
    });
  }

  void close() { m_socket.close(); }

private:
  void handle_resolve(
      const boost::system::error_code& err,
      const tcp::resolver::results_type& endpoints)
  {
    if(!err)
    {
      boost::asio::async_connect(
          m_socket, endpoints,
          [self = this->shared_from_this()](
              const boost::system::error_code& err, auto&&...) {
        self->handle_connect(err);
      });
    }
    else
    {
      ossia::logger().error("HTTP Error: {}: {}", m_target, err.message());
      m_err(*this, err.message());
    }
  }

  void handle_connect(const boost::system::error_code& err)
  {
    if(!err)
    {
      boost::asio::const_buffer request(m_request.data(), m_request.size());
      boost::asio::async_write(
          m_socket, request,
          [self = this->shared_from_this()](
              const boost::system::error_code& err, std::size_t size) {
        self->handle_write_request(err, size);
      });
    }
    else
    {
      ossia::logger().error("HTTP Error: {}: {}", m_target, err.message());
      m_err(*this, err.message());
    }
  }

  void handle_write_request(const boost::system::error_code& err, std::size_t size)
  {
    if(!err)
    {
      read_line([self = this->shared_from_this()](
              const boost::system::error_code& err, std::size_t size) {
        self->handle_read_status_line(err, size);
      });
    }
    else
    {
      ossia::logger().error("HTTP Error: {}: {}", m_target, err.message());
      m_err(*this, err.message());
    }
  }

  void handle_read_status_line(const boost::system::error_code& err, std::size_t size)
  {
    if(!err || err == boost::asio::error::eof)
    {
      std::istream response_stream(&m_response);
      std::string http_version;
      response_stream >> http_version;
      response_stream >> m_statusCode;
      std::string status_message;
      std::getline(response_stream, status_message);

      if(!response_stream || http_version.substr(0, 5) != "HTTP/")
      {
        ossia::logger().error("HTTP Error: {}: invalid response", m_target);
        m_err(*this, "Invalid HTTP response");
        return;
      }

      if(err)
      {
        fail("HTTP response ended inside its headers");
        return;
      }
      read_header_line();
    }
    else
    {
      ossia::logger().error("HTTP Error: {}: {}", m_target, err.message());
      m_err(*this, err.message());
    }
  }

  // Headers are read one field at a time: the status line's CRLF has already
  // been consumed, so a response carrying no header field at all has only the
  // empty line left and waiting for "\r\n\r\n" would never complete.
  void read_header_line()
  {
    read_line([self = this->shared_from_this()](
            const boost::system::error_code& err, std::size_t size) {
      self->handle_read_header_line(err, size);
    });
  }

  void handle_read_header_line(const boost::system::error_code& err, std::size_t size)
  {
    if(err && err != boost::asio::error::eof)
    {
      ossia::logger().error("HTTP Error: {}: {}", m_target, err.message());
      m_err(*this, err.message());
      return;
    }

    std::istream response_stream(&m_response);
    std::string header;
    if(err || !std::getline(response_stream, header))
    {
      ossia::logger().error(
          "HTTP Error: {}: response ended inside its headers", m_target);
      m_err(*this, "HTTP response ended inside its headers");
      return;
    }

    if(!(header.empty() || header == "\r"))
    {
      if(auto sz = http_header_value(header, "Content-Length"))
      {
        std::uint64_t num{};
        const auto end = sz->data() + sz->size();
        const auto [ptr, ec] = ossia::from_chars(sz->data(), end, num);
        if(ec == std::errc::result_out_of_range
           || (ec == std::errc{} && num > std::uint64_t(INT64_MAX)))
          m_contentLength = INT64_MAX;
        else if(ec == std::errc{})
          m_contentLength = std::int64_t(num);
      }
      else if(auto te = http_header_value(header, "Transfer-Encoding"))
      {
        m_chunked = http_last_coding_is_chunked(*te);
      }
      read_header_line();
      return;
    }

    handle_headers_complete(size);
  }

  void handle_headers_complete(std::size_t size)
  {
    // 1xx are interim: the real response follows on the same connection
    // (RFC 9110 §15.2), and whatever is already buffered belongs to it.
    if(m_statusCode >= 100 && m_statusCode < 200)
    {
      m_statusCode = 0;
      m_contentLength = -1;
      m_chunked = false;
      read_line([self = this->shared_from_this()](
              const boost::system::error_code& err, std::size_t size) {
        self->handle_read_status_line(err, size);
      });
      return;
    }

    // HEAD replies, 204, 304 and a successful CONNECT never carry a body: their
    // Content-Length, if any, describes what a GET would have returned.
    const bool bodiless
        = m_headRequest || m_statusCode == 204 || m_statusCode == 304
          || (m_connectRequest && m_statusCode >= 200 && m_statusCode < 300);
    if(bodiless)
    {
      // Anything that follows belongs to no response of ours
      m_response.consume(m_response.size());
      m_contentLength = 0;
      finish_read(boost::asio::error::eof, 0);
    }
    else if(m_chunked)
    {
      m_contentLength = -1;
      read_chunk_size();
    }
    else if(m_contentLength == 0)
    {
      finish_read(boost::asio::error::eof, 0);
    }
    else if(m_contentLength > 0)
    {
      if(std::size_t(m_contentLength) > http_max_body)
        fail("HTTP body too large");
      else if(std::size_t(m_contentLength) <= m_response.size())
      {
        finish_read(boost::asio::error::eof, size);
      }
      else
      {
        boost::asio::async_read(
            m_socket, m_response,
            boost::asio::transfer_exactly(m_contentLength - m_response.size()),
            [self = this->shared_from_this()](
                const boost::system::error_code& err, std::size_t size) {
          self->handle_read_content(err, size);
        });
      }
    }
    else
    {
      // No Content-Length — read until EOF
      read_until_eof();
    }
  }

  void handle_read_content(const boost::system::error_code& err, std::size_t size)
  {
    if(!err)
    {
      finish_read(err, size);
    }
    else if(err == boost::asio::error::eof)
    {
      // EOF only delimits the body when no Content-Length was advertised:
      // otherwise the peer closed before sending the announced payload.
      if(m_contentLength > 0 && m_response.size() < std::size_t(m_contentLength))
      {
        ossia::logger().error(
            "HTTP Error: {}: response truncated before Content-Length", m_target);
        m_err(*this, "HTTP response truncated before Content-Length");
        return;
      }
      finish_read(err, size);
    }
    else
    {
      ossia::logger().error("HTTP Error: {}: {}", m_target, err.message());
      m_err(*this, err.message());
    }
  }

  //! A line, at most http_max_line bytes long
  template <typename F>
  void read_line(F&& handler)
  {
    m_lineTooLong = false;
    boost::asio::async_read_until(
        m_socket, m_response, http_line_end{&m_lineTooLong},
        [self = this->shared_from_this(), handler = std::forward<F>(handler)](
            const boost::system::error_code& err, std::size_t size) mutable {
      if(self->m_lineTooLong)
        self->fail("HTTP line too long");
      else
        handler(err, size);
    });
  }

  void read_until_eof()
  {
    boost::asio::async_read(
        m_socket, m_response, boost::asio::transfer_at_least(1),
        [self = this->shared_from_this()](
            const boost::system::error_code& err, std::size_t size) {
      if(!err && self->m_response.size() > http_max_body)
        self->fail("HTTP body too large");
      else if(!err)
        self->read_until_eof();
      else
        self->handle_read_content(err, size);
    });
  }

  void fail(const std::string& message)
  {
    ossia::logger().error("HTTP Error: {}: {}", m_target, message);
    m_err(*this, message);
  }

  void read_chunk_size()
  {
    read_line([self = this->shared_from_this()](
            const boost::system::error_code& err, std::size_t) {
      self->handle_chunk_size(err);
    });
  }

  void handle_chunk_size(const boost::system::error_code& err)
  {
    if(err)
    {
      fail(
          err == boost::asio::error::eof ? "HTTP response ended inside its chunked body"
                                         : err.message());
      return;
    }

    std::istream response_stream(&m_response);
    std::string line;
    std::getline(response_stream, line);
    if(line.empty() || line.back() != '\r')
    {
      fail("invalid HTTP chunk size");
      return;
    }
    line.pop_back();

    const auto end = std::min(line.find_first_of("; \t"), line.size());
    std::size_t chunk = 0;
    const char* first = line.data();
    const char* last = line.data() + end;
    auto [ptr, ec] = std::from_chars(first, last, chunk, 16);
    if(ec != std::errc{} || ptr != last || first == last)
    {
      fail("invalid HTTP chunk size");
      return;
    }
    if(chunk > http_max_body - m_body.size())
    {
      fail("HTTP chunked body too large");
      return;
    }

    if(chunk == 0)
    {
      read_trailer();
      return;
    }
    m_chunkRemaining = chunk;
    read_chunk_data();
  }

  void read_chunk_data()
  {
    if(const auto n = std::min(m_chunkRemaining, m_response.size()); n > 0)
    {
      const auto begin = boost::asio::buffers_begin(m_response.data());
      m_body.append(begin, begin + n);
      m_response.consume(n);
      m_chunkRemaining -= n;
    }

    if(m_chunkRemaining == 0)
    {
      read_chunk_end();
      return;
    }

    boost::asio::async_read(
        m_socket, m_response, boost::asio::transfer_at_least(1),
        [self = this->shared_from_this()](
            const boost::system::error_code& err, std::size_t) {
      if(err)
        self->fail(
            err == boost::asio::error::eof ? "HTTP response ended inside its chunked body"
                                           : err.message());
      else
        self->read_chunk_data();
    });
  }

  void read_chunk_end()
  {
    if(m_response.size() >= 2)
    {
      const auto begin = boost::asio::buffers_begin(m_response.data());
      if(begin[0] != '\r' || begin[1] != '\n')
      {
        fail("invalid HTTP chunk: no CRLF after its data");
        return;
      }
      m_response.consume(2);
      read_chunk_size();
      return;
    }

    boost::asio::async_read(
        m_socket, m_response, boost::asio::transfer_at_least(2 - m_response.size()),
        [self = this->shared_from_this()](
            const boost::system::error_code& err, std::size_t) {
      if(err)
        self->fail(
            err == boost::asio::error::eof ? "HTTP response ended inside its chunked body"
                                           : err.message());
      else
        self->read_chunk_end();
    });
  }

  void read_trailer()
  {
    read_line([self = this->shared_from_this()](
            const boost::system::error_code& err, std::size_t) {
      self->handle_trailer(err);
    });
  }

  void handle_trailer(const boost::system::error_code& err)
  {
    if(err)
    {
      fail(
          err == boost::asio::error::eof ? "HTTP response ended inside its chunked trailer"
                                         : err.message());
      return;
    }

    std::istream response_stream(&m_response);
    std::string line;
    std::getline(response_stream, line);
    if(line != "\r")
    {
      read_trailer();
      return;
    }

    m_fun(*this, m_statusCode, m_body);
    close();
  }

  void finish_read(const boost::system::error_code& err, std::size_t size)
  {
    const auto& dat = m_response.data();
    auto begin = boost::asio::buffers_begin(dat);
    auto end = boost::asio::buffers_end(dat);
    auto sz = end - begin;

    // Content-Length is an upper bound as well: bytes read past it belong to
    // whatever follows on the connection, never to this body.
    if(m_contentLength >= 0 && sz > (std::ptrdiff_t)m_contentLength)
    {
      sz = m_contentLength;
      end = begin + sz;
    }

    std::string str;
    str.reserve(sz + 16);
    str.assign(begin, end);
    m_fun(*this, m_statusCode, str);
    close();
  }

  tcp::resolver m_resolver;
  tcp::socket m_socket;
  boost::asio::streambuf m_response;
  bool m_lineTooLong{};
  std::int64_t m_contentLength{-1};
  std::size_t m_chunkRemaining{};
  std::string m_body;
  bool m_chunked{};
  bool m_headRequest{};
  bool m_connectRequest{};
  int m_statusCode{0};
  Fun m_fun;
  Err m_err;
  //! host:port and the request, for the errors
  std::string m_target;
};
}
