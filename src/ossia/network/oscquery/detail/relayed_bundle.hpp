#pragma once
#include <ossia/detail/logger.hpp>

#include <boost/endian/conversion.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

/**
 * \file relayed_bundle.hpp
 *
 * How the OSCQuery servers relay to their other clients the bundle one of them
 * wrote.
 *
 * The device gives its server the values one by one, as they are applied.
 * Those of one packet wait here, encoded, until the packet is done, and leave
 * then in one bundle. No timer. What the server sends meanwhile, from any
 * thread, makes them leave first: a client never ends on the older value.
 */
namespace ossia::oscquery::detail
{
//! The bundle that this thread is applying, null when it applies none
inline const void*& packet_under_way() noexcept
{
  thread_local const void* packet{};
  return packet;
}

//! The values of one bundle that wait to be relayed. Used with the clients locked.
class relayed_bundle
{
public:
  static constexpr std::size_t header_size = 16; // "#bundle\0" and the time tag
  //! Over UDP a bundle stays under a usual Ethernet MTU
  static constexpr std::size_t max_size = 1400;

  bool empty() const noexcept { return m_messages.empty(); }
  bool holds(const void* packet) const noexcept
  {
    return !m_messages.empty() && m_packet == packet;
  }

  void add(const void* packet, uintptr_t author, std::string message, bool critical)
  {
    m_messages.push_back(std::move(message));
    m_packet = packet;
    m_author = author;
    m_critical |= critical;
  }

  //! Every client but the author gets the values, in the order written: a value
  //! alone without a bundle, the others in bundles of at most max_size bytes, a
  //! value too large for one alone. One critical value makes them all critical.
  //! is_author(client, author), write_to(client, data, critical)
  template <typename Clients, typename IsAuthor, typename WriteTo>
  void send(Clients& clients, IsAuthor is_author, WriteTo write_to)
  {
    // Out of here first: whatever happens, they are sent once
    const auto messages = std::move(m_messages);
    const bool critical = m_critical;
    m_messages.clear();
    m_critical = false;

    const auto packets = make_packets(messages);
    for(auto& client_p : clients)
    {
      auto& client = *client_p;
      if(is_author(client, m_author))
        continue;
      try
      {
        for(const auto& packet : packets)
          write_to(client, std::string_view{packet}, critical);
      }
      catch(const std::exception& e)
      {
        // The others get theirs all the same
        ossia::logger().error("oscquery: a bundle not relayed: {}", e.what());
      }
    }
  }

private:
  static std::vector<std::string> make_packets(const std::vector<std::string>& messages)
  {
    std::vector<std::string> packets;
    std::size_t begin = 0;
    while(begin < messages.size())
    {
      std::size_t end = begin, size = header_size;
      while(end < messages.size()
            && (end == begin || size + 4 + messages[end].size() <= max_size))
        size += 4 + messages[end++].size();

      if(end - begin == 1)
      {
        packets.push_back(messages[begin]);
      }
      else
      {
        // Due immediately: the time tag of the client is not relayed, the
        // values are applied already
        std::string bundle{"#bundle\0\0\0\0\0\0\0\0\1", header_size};
        bundle.reserve(size);
        for(std::size_t i = begin; i < end; i++)
        {
          unsigned char length[4];
          boost::endian::store_big_s32(length, int32_t(messages[i].size()));
          bundle.append(reinterpret_cast<const char*>(length), 4);
          bundle.append(messages[i]);
        }
        packets.push_back(std::move(bundle));
      }
      begin = end;
    }
    return packets;
  }

  std::vector<std::string> m_messages;
  const void* m_packet{};
  uintptr_t m_author{};
  bool m_critical{};
};

//! While it lives, this thread applies a bundle that `server` received
template <typename Server>
class applied_bundle
{
public:
  explicit applied_bundle(Server& server)
      : m_server{server}
      , m_outer{packet_under_way()}
  {
    packet_under_way() = this;
  }
  ~applied_bundle()
  {
    packet_under_way() = m_outer;
    m_server.bundle_applied(this);
  }
  applied_bundle(const applied_bundle&) = delete;
  applied_bundle& operator=(const applied_bundle&) = delete;

private:
  Server& m_server;
  const void* m_outer{};
};
}
