#pragma once
#include <boost/asio/append.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/post.hpp>
#include <boost/beast/core/async_base.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace ossia::net::detail
{
//! Read layer under a Beast WebSocket stream: reads the socket in 64 KiB
//! chunks and hands Beast the bytes of one frame at most, so that whole
//! frames left in its buffer can be taken without Beast.
template <typename NextLayer>
class websocket_frame_layer
{
public:
  using executor_type = typename NextLayer::executor_type;
  using next_layer_type = NextLayer;
  static constexpr std::size_t read_chunk = 65536;
  static constexpr int max_inline_depth = 8;

  template <typename... Args>
  explicit websocket_frame_layer(Args&&... args)
      : m_next{std::forward<Args>(args)...}
  {
    m_buffer.reserve(read_chunk);
  }

  executor_type get_executor() noexcept { return m_next.get_executor(); }
  next_layer_type& next_layer() noexcept { return m_next; }
  const next_layer_type& next_layer() const noexcept { return m_next; }

  //! Bytes read and not yet handed out
  boost::beast::flat_buffer& buffer() noexcept { return m_buffer; }

  //! Bytes read from the socket since construction, frames of any kind
  uint64_t bytes_received() const noexcept { return m_bytes_received; }

  //! When bytes were last read from the socket; the epoch before any
  std::chrono::steady_clock::time_point last_received() const noexcept
  {
    return m_last_received;
  }

  template <typename MutableBufferSequence, typename ReadHandler>
  auto async_read_some(const MutableBufferSequence& buffers, ReadHandler&& handler)
  {
    return boost::asio::async_initiate<
        ReadHandler, void(boost::beast::error_code, std::size_t)>(
        run_read_op{this}, handler, buffers);
  }

  //! Before, bytes are handed out up to the end of the HTTP headers
  void start_frames() noexcept
  {
    m_frames = true;
    m_frame_left = 0;
  }

  struct frame
  {
    const char* data{};
    std::size_t size{};
    std::size_t total{};
    const unsigned char* key{};
  };

  //! A whole unfragmented binary frame at the front of the buffer, masked or
  //! not as asked, of a canonical length of at most `max` (0: no limit)
  bool front_binary_frame(std::size_t max, bool masked, frame& f) const noexcept
  {
    if(!m_frames || m_frame_left > 0)
      return false;
    const auto buf = m_buffer.data();
    const auto* p = static_cast<const unsigned char*>(buf.data());
    const std::size_t avail = buf.size();
    if(avail < 2 || p[0] != 0x82 || bool(p[1] & 0x80) != masked)
      return false;

    std::size_t header = 2;
    uint64_t len = p[1] & 0x7f;
    if(len == 126)
    {
      if(avail < 4)
        return false;
      len = (uint64_t(p[2]) << 8) | p[3];
      if(len < 126)
        return false;
      header = 4;
    }
    else if(len == 127)
    {
      if(avail < 10)
        return false;
      len = 0;
      for(int i = 2; i < 10; i++)
        len = (len << 8) | p[i];
      if(len < 65536 || (len >> 63))
        return false;
      header = 10;
    }
    if(masked)
    {
      if(avail < header + 4)
        return false;
      f.key = p + header;
      header += 4;
    }
    if((max && len > max) || len > avail - header)
      return false;

    f.data = reinterpret_cast<const char*>(p + header);
    f.size = len;
    f.total = header + len;
    return true;
  }

  void drop(std::size_t n) noexcept { m_buffer.consume(n); }

private:
  std::size_t readable() noexcept
  {
    const auto buf = m_buffer.data();
    const auto* p = static_cast<const unsigned char*>(buf.data());
    const std::size_t avail = buf.size();
    if(avail == 0)
      return 0;

    if(!m_frames)
    {
      if(m_headers_end == 4)
        return avail;
      int state = m_headers_end;
      for(std::size_t i = 0; i < avail; i++)
      {
        state = advance_headers_end(state, p[i]);
        if(state == 4)
          return i + 1;
      }
      return avail;
    }

    if(m_frame_left == 0)
    {
      std::size_t header = 2;
      if(avail < header)
        return 0;
      const auto len7 = p[1] & 0x7f;
      header += (len7 == 126 ? 2 : len7 == 127 ? 8 : 0) + ((p[1] & 0x80) ? 4 : 0);
      if(avail < header)
        return 0;
      uint64_t len = len7;
      if(len7 == 126)
        len = (uint64_t(p[2]) << 8) | p[3];
      else if(len7 == 127)
      {
        len = 0;
        for(int i = 2; i < 10; i++)
          len = (len << 8) | p[i];
      }
      m_frame_left = len > std::numeric_limits<uint64_t>::max() - header
                         ? std::numeric_limits<uint64_t>::max()
                         : header + len;
    }
    return m_frame_left < avail ? std::size_t(m_frame_left) : avail;
  }

  static int advance_headers_end(int state, unsigned char c) noexcept
  {
    static constexpr char end[] = "\r\n\r\n";
    if(c == end[state])
      return state + 1;
    return c == '\r' ? 1 : 0;
  }

  template <typename MutableBufferSequence>
  std::size_t hand_out(const MutableBufferSequence& buffers)
  {
    const std::size_t n = std::min(readable(), boost::asio::buffer_size(buffers));
    const auto* p = static_cast<const unsigned char*>(m_buffer.data().data());
    boost::asio::buffer_copy(buffers, boost::asio::buffer(p, n));
    if(!m_frames)
    {
      for(std::size_t i = 0; i < n && m_headers_end < 4; i++)
        m_headers_end = advance_headers_end(m_headers_end, p[i]);
    }
    else
    {
      m_frame_left -= n;
    }
    m_buffer.consume(n);
    return n;
  }

  template <typename MutableBufferSequence, typename Handler>
  class read_op : public boost::beast::async_base<Handler, executor_type>
  {
  public:
    template <typename Handler_>
    read_op(Handler_&& h, websocket_frame_layer& s, const MutableBufferSequence& b)
        : boost::beast::async_base<Handler, executor_type>{
              std::forward<Handler_>(h), s.get_executor()}
        , m_layer{s}
        , m_buffers{b}
    {
      if(boost::asio::buffer_size(m_buffers) == 0 || m_layer.readable() > 0)
      {
        auto& layer = m_layer;
        if(layer.m_inline_depth < max_inline_depth)
        {
          ++layer.m_inline_depth;
          const auto ex = this->get_immediate_executor();
          boost::asio::dispatch(
              ex,
              boost::asio::append(std::move(*this), boost::beast::error_code{}, 0));
          --layer.m_inline_depth;
        }
        else
        {
          boost::asio::post(
              boost::asio::append(std::move(*this), boost::beast::error_code{}, 0));
        }
      }
      else
      {
        read_socket();
      }
    }

    void operator()(boost::beast::error_code ec, std::size_t n)
    {
      if(m_from_socket)
      {
        m_layer.m_buffer.commit(n);
        m_layer.m_bytes_received += n;
        if(n > 0)
          m_layer.m_last_received = std::chrono::steady_clock::now();
        if(ec)
          return this->complete_now(ec, std::size_t{0});
        if(m_layer.readable() == 0)
          return read_socket();
      }
      const auto copied = m_layer.hand_out(m_buffers);
      this->complete_now(boost::beast::error_code{}, copied);
    }

  private:
    void read_socket()
    {
      m_from_socket = true;
      auto& l = m_layer;
      l.m_next.async_read_some(
          l.m_buffer.prepare(read_chunk - std::min(read_chunk, l.m_buffer.size())),
          std::move(*this));
    }

    websocket_frame_layer& m_layer;
    MutableBufferSequence m_buffers;
    bool m_from_socket{};
  };

  struct run_read_op
  {
    websocket_frame_layer* self;

    template <typename ReadHandler, typename MutableBufferSequence>
    void operator()(ReadHandler&& h, const MutableBufferSequence& b) const
    {
      read_op<MutableBufferSequence, std::decay_t<ReadHandler>>(
          std::forward<ReadHandler>(h), *self, b);
    }
  };

  NextLayer m_next;
  boost::beast::flat_buffer m_buffer;
  uint64_t m_frame_left{};
  uint64_t m_bytes_received{};
  std::chrono::steady_clock::time_point m_last_received{};
  int m_headers_end{};
  int m_inline_depth{};
  bool m_frames{};
};

//! Masks or unmasks `n` bytes in place
inline void mask_in_place(unsigned char* p, std::size_t n, const unsigned char* key) noexcept
{
  unsigned char k8[8];
  std::memcpy(k8, key, 4);
  std::memcpy(k8 + 4, key, 4);
  uint64_t k;
  std::memcpy(&k, k8, 8);
  std::size_t i = 0;
  for(; i + 8 <= n; i += 8)
  {
    uint64_t v;
    std::memcpy(&v, p + i, 8);
    v ^= k;
    std::memcpy(p + i, &v, 8);
  }
  for(; i < n; i++)
    p[i] ^= key[i % 4];
}
}
