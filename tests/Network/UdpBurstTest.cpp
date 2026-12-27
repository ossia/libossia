// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/network/sockets/udp_socket.hpp>

#include <boost/asio/io_context.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>

/**
 * A device sends a value for each of its thousand addresses at once, while the
 * thread that reads them is late: they wait in the socket.
 */
TEST_CASE("test_udp_burst_waits_for_a_late_reader", "[udp]")
{
  namespace ip = boost::asio::ip;
  constexpr int count = 1002;

  boost::asio::io_context ctx;
  ossia::net::udp_receive_socket receiver{
      ossia::net::inbound_socket_configuration{.bind = "127.0.0.1", .port = 0}, ctx};
  receiver.open();
  const auto to = receiver.m_socket.local_endpoint();

  int received = 0;
  receiver.receive([&](const char*, std::size_t) { received++; });

  boost::asio::io_context send_ctx;
  ip::udp::socket sender{send_ctx, ip::udp::v4()};
  const std::array<char, 56> message{};
  for(int i = 0; i < count; i++)
    sender.send_to(boost::asio::buffer(message), to);

  using clock = std::chrono::steady_clock;
  const auto end = clock::now() + std::chrono::seconds(5);
  while(received < count && clock::now() < end)
    ctx.run_for(std::chrono::milliseconds(50));

  boost::asio::socket_base::receive_buffer_size size;
  receiver.m_socket.get_option(size);
  INFO("receive buffer: " << size.value() << " bytes");
  // Where the system allows it: net.core.rmem_max is often lower on Linux
  if(size.value() >= 1024 * 1024)
    CHECK(received == count);
  else
    WARN("only " << received << " of " << count << " messages were kept");

#if defined(__linux__)
  int allowed = 0;
  if(std::ifstream f{"/proc/sys/net/core/rmem_max"}; f >> allowed)
    CHECK(size.value() >= std::min(allowed, 1024 * 1024));
#endif
}
