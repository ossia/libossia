// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/network/osc/detail/receiver.hpp>

#include <oscpack/osc/OscOutboundPacketStream.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <thread>

/**
 * osc::receiver on port 0 (any free port) reports the port the system gave
 * it, and stops cleanly.
 *
 * It used to keep port() == 0. stop() then woke its thread with a packet sent
 * to 127.0.0.1:0, which macOS refuses to connect to: the receiver detached its
 * thread, freed the socket under it, and the thread called Run() on the null
 * socket.
 */
TEST_CASE("test_osc_receiver_port_zero_reports_bound_port", "test_osc_receiver")
{
  std::atomic_int received{0};
  osc::receiver r{
      0, [&](const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName&) {
    if(std::string_view{m.AddressPattern()} == "/ping")
      received++;
  }};
  REQUIRE(r.port() != 0);

  r.run();
  {
    oscpack::UdpTransmitSocket s{oscpack::IpEndpointName("127.0.0.1", r.port())};
    // "/ping" with an empty type tag string, each padded to 4 bytes.
    const char message[] = {'/', 'p', 'i', 'n', 'g', 0, 0, 0, ',', 0, 0, 0};
    s.Send(message, sizeof(message));
  }
  for(int i = 0; i < 200 && received == 0; i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(received == 1);
  r.stop();
}

TEST_CASE("test_osc_receiver_port_zero_stops", "test_osc_receiver")
{
  for(int i = 0; i < 20; i++)
  {
    osc::receiver r{
        0, [](const oscpack::ReceivedMessage&, const oscpack::IpEndpointName&) { }};
    r.run();
    r.stop();
  }
  SUCCEED();
}

/**
 * osc::receiver keeps a burst of datagrams that arrived before its thread
 * read any of them.
 */
TEST_CASE("test_osc_receiver_keeps_a_burst_sent_before_it_reads", "test_osc_receiver")
{
  constexpr int count = 300;
  std::atomic_int received{0};
  osc::receiver r{
      0, [&](const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName&) {
    if(std::string_view{m.AddressPattern()} == "/8/21")
      received++;
  }};
  REQUIRE(r.port() != 0);
  {
    oscpack::UdpTransmitSocket s{oscpack::IpEndpointName("127.0.0.1", r.port())};
    // "/8/21" with type tags ",ff" and two floats, as an OSCQuery value.
    const char message[] = {'/', '8', '/', '2', '1', 0, 0, 0, ',', 'f', 'f', 0,
                            0,   0,   0,   0,   0x44, 0x7a, 0, 0};
    for(int i = 0; i < count; i++)
      s.Send(message, sizeof(message));
  }
  r.run();
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while(received < count && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(received == count);
  r.stop();
}

/**
 * osc::receiver destroyed by a message it is handling, as osc_protocol::stop()
 * does when a message stops the device: its thread cannot join itself, and
 * the handler that is running must outlive the receiver.
 */
TEST_CASE("test_osc_receiver_destroyed_by_its_handler", "test_osc_receiver")
{
  std::atomic_bool done{false};
  std::unique_ptr<osc::receiver> r;
  r = std::make_unique<osc::receiver>(
      0, [&r, &done](const oscpack::ReceivedMessage&, const oscpack::IpEndpointName&) {
    if(!r)
      return;
    r.reset();
    done = true;
  });
  REQUIRE(r->port() != 0);
  const auto port = r->port();
  r->run();
  {
    oscpack::UdpTransmitSocket s{oscpack::IpEndpointName("127.0.0.1", port)};
    const char message[] = {'/', 'p', 'i', 'n', 'g', 0, 0, 0, ',', 0, 0, 0};
    s.Send(message, sizeof(message));
    s.Send(message, sizeof(message));
  }
  for(int i = 0; i < 400 && !done; i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  CHECK(done);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
}

#if !defined(_WIN32)
#include <sys/resource.h>
#include <sys/select.h>

#include <fcntl.h>
#include <unistd.h>

#include <vector>

/**
 * osc::receiver receives and stops when its socket and its break pipe are
 * descriptors at or above FD_SETSIZE.
 *
 * oscpack waited on them with select(): FD_SET wrote past the fd_set, on the
 * stack of the receive thread, and the wake-up from stop() could be lost, so
 * that stop() never returned.
 */
TEST_CASE("test_osc_receiver_descriptors_above_fd_setsize", "test_osc_receiver")
{
  const int wanted = FD_SETSIZE + 16;
  rlimit lim{};
  REQUIRE(getrlimit(RLIMIT_NOFILE, &lim) == 0);
  if(lim.rlim_cur < (rlim_t)wanted + 64)
  {
    lim.rlim_cur = std::min<rlim_t>(lim.rlim_max, (rlim_t)wanted + 64);
    setrlimit(RLIMIT_NOFILE, &lim);
  }

  std::vector<int> filler;
  for(;;)
  {
    int fd = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    if(fd < 0)
      break;
    filler.push_back(fd);
    if(fd >= wanted)
      break;
  }
  if(filler.empty() || filler.back() < wanted)
  {
    for(int fd : filler)
      ::close(fd);
    SKIP("cannot open descriptors above FD_SETSIZE here");
  }

  {
    std::atomic_int received{0};
    osc::receiver r{
        0, [&](const oscpack::ReceivedMessage& m, const oscpack::IpEndpointName&) {
      if(std::string_view{m.AddressPattern()} == "/ping")
        received++;
    }};
    r.run();
    {
      oscpack::UdpTransmitSocket s{oscpack::IpEndpointName("127.0.0.1", r.port())};
      const char message[] = {'/', 'p', 'i', 'n', 'g', 0, 0, 0, ',', 0, 0, 0};
      s.Send(message, sizeof(message));
    }
    for(int i = 0; i < 200 && received == 0; i++)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(received == 1);
    r.stop();
  }

  for(int i = 0; i < 20; i++)
  {
    osc::receiver r{
        0, [](const oscpack::ReceivedMessage&, const oscpack::IpEndpointName&) { }};
    r.run();
    r.stop();
  }

  for(int fd : filler)
    ::close(fd);
}
#endif

namespace
{
void send_raw(unsigned int port, const char* data, std::size_t size)
{
  oscpack::UdpTransmitSocket s{oscpack::IpEndpointName("127.0.0.1", port)};
  s.Send(data, size);
}
}

/**
 * osc::receiver stopped by its handler for a message that was queued before
 * run(): run() waited for the loop to be running while stop() waited for
 * run() to return.
 */
TEST_CASE("test_osc_receiver_stopped_by_a_queued_message", "test_osc_receiver")
{
  const char message[] = {'/', 'p', 'i', 'n', 'g', 0, 0, 0, ',', 0, 0, 0};
  for(int i = 0; i < 20; i++)
  {
    std::atomic_bool entered{false}, stopped{false};
    osc::receiver* self{};
    osc::receiver r{
        0, [&](const oscpack::ReceivedMessage&, const oscpack::IpEndpointName&) {
      if(entered.exchange(true))
        return;
      self->stop();
      stopped = true;
    }};
    self = &r;
    REQUIRE(r.port() != 0);
    send_raw(r.port(), message, sizeof(message));

    std::atomic_bool ran{false};
    std::thread running{[&] {
      r.run();
      ran = true;
    }};
    for(int k = 0; k < 400 && !(ran && stopped); k++)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    if(!ran)
    {
      std::fprintf(stderr, "run() and stop() wait for each other\n");
      std::_Exit(1);
    }
    running.join();
    CHECK(stopped);
  }
}

/**
 * osc::receiver stopped by the first message of a bundle hands on none of
 * the others.
 */
TEST_CASE("test_osc_receiver_stopped_inside_a_bundle", "test_osc_receiver")
{
  std::atomic_int handled{0};
  std::atomic_bool stopped{false};
  osc::receiver* self{};
  osc::receiver r{0, [&](const oscpack::ReceivedMessage&, const oscpack::IpEndpointName&) {
    if(handled++ == 0)
    {
      self->stop();
      stopped = true;
    }
  }};
  self = &r;
  r.run();

  char buffer[256];
  oscpack::OutboundPacketStream p{buffer, sizeof(buffer)};
  p << oscpack::BeginBundleImmediate() << oscpack::BeginMessage("/a")
    << oscpack::EndMessage() << oscpack::BeginMessage("/b") << oscpack::EndMessage()
    << oscpack::BeginMessage("/c") << oscpack::EndMessage() << oscpack::EndBundle();
  send_raw(r.port(), p.Data(), p.Size());

  for(int k = 0; k < 400 && !stopped; k++)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(handled == 1);
}
