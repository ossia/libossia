// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "OSCDeviceReleaseTestUtils.hpp"
#include "UnixSocketTestUtils.hpp"
#include "include_catch.hpp"

#include <ossia/network/sockets/configuration.hpp>
#include <ossia/protocols/osc/osc_factory.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/local/stream_protocol.hpp>

#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

/**
 * An OSC device over a stream transport (TCP, Unix stream, serial, WebSocket;
 * client and server) destroyed, stopped or given another device while
 * messages arrive, and a message that arrives before the protocol has its
 * device. The cases are the ones of OSCDeviceReleaseUnderTrafficTest, with
 * peers that speak the stream: for a server protocol, a client that connects
 * to it (again when the connection breaks); for a client protocol, a server
 * that exists before the protocol, accepts it and sends to every connection.
 *
 * Use-after-free and races: run under AddressSanitizer or ThreadSanitizer.
 */

using namespace ossia_test;

namespace
{
using conf = ossia::net::osc_protocol_configuration;
namespace beast = boost::beast;
namespace websocket = boost::beast::websocket;
using tcp = boost::asio::ip::tcp;
using framing_type = decltype(conf{}.framing);

// A write to a connection the device closed must not kill the test
[[maybe_unused]] const auto sigpipe_ignored = std::signal(SIGPIPE, SIG_IGN);

std::string payload()
{
  return std::string((const char*)osc_foo_int, sizeof(osc_foo_int));
}

//! "/foo" ,i 1 as the framing sends it
std::string framed(framing_type framing)
{
  const std::string p = payload();
  switch(framing)
  {
    case conf::SIZE_PREFIX: {
      std::string s(4, '\0');
      s[3] = char(p.size());
      return s + p;
    }
    case conf::COBS: {
      std::string s(1, '\0');
      std::size_t code_idx = 0;
      unsigned char code = 1;
      for(char c : p)
      {
        if(c == 0)
        {
          s[code_idx] = char(code);
          code_idx = s.size();
          s.push_back(0);
          code = 1;
        }
        else
        {
          s.push_back(c);
          code++;
        }
      }
      s[code_idx] = char(code);
      s.push_back(0);
      return s;
    }
    case conf::SLIP:
    default:
      // Nothing to escape in it
      return "\xC0" + p + "\xC0";
  }
}

//! Sends one frame on a non-blocking connection. A connection that breaks, or
//! takes only a part of the frame, is closed: the next one starts clean.
template <typename Socket>
void send_frame(Socket& sock, const std::string& f)
{
  boost::system::error_code ec;
  auto n = sock.send(boost::asio::buffer(f), 0, ec);
  if(ec == boost::asio::error::would_block)
    return;
  if(ec || n != f.size())
    sock.close(ec);
}

//! The peer of a server protocol: connects to it, again when needed
template <typename Proto>
struct stream_client_peer
{
  stream_client_peer(typename Proto::endpoint ep, std::string f)
      : endpoint{std::move(ep)}
      , frame{std::move(f)}
  {
    connect();
  }

  bool connect()
  {
    boost::system::error_code ec;
    socket.close(ec);
    socket = typename Proto::socket{context};
    socket.connect(endpoint, ec);
    if(ec)
    {
      socket.close(ec);
      return false;
    }
    socket.non_blocking(true, ec);
    return true;
  }

  void send()
  {
    if(!socket.is_open() && !connect())
    {
      // No server at the moment
      std::this_thread::sleep_for(std::chrono::microseconds(100));
      return;
    }
    send_frame(socket, frame);
  }

  boost::asio::io_context context;
  typename Proto::endpoint endpoint;
  typename Proto::socket socket{context};
  std::string frame;
};

//! The peer of a client protocol: a server it connects to, which sends to every
//! connection it has accepted. Made before the protocol.
template <typename Proto>
struct stream_server_peer
{
  stream_server_peer(typename Proto::endpoint ep, std::string f)
      : frame{std::move(f)}
  {
    acceptor.open(ep.protocol());
    if constexpr(std::is_same_v<Proto, boost::asio::ip::tcp>)
      acceptor.set_option(boost::asio::socket_base::reuse_address(true));
    acceptor.bind(ep);
    acceptor.listen();
    acceptor.non_blocking(true);
  }

  void accept_pending()
  {
    for(;;)
    {
      boost::system::error_code ec;
      typename Proto::socket s{context};
      acceptor.accept(s, ec);
      if(ec)
        return;
      s.non_blocking(true, ec);
      connections.push_back(std::move(s));
    }
  }

  void send()
  {
    accept_pending();
    // The protocol may not have connected yet
    for(int i = 0; i < 20 && connections.empty(); i++)
    {
      std::this_thread::sleep_for(std::chrono::microseconds(100));
      accept_pending();
    }

    for(auto& c : connections)
      send_frame(c, frame);
    std::erase_if(connections, [](auto& c) { return !c.is_open(); });
  }

  boost::asio::io_context context;
  typename Proto::acceptor acceptor{context};
  std::vector<typename Proto::socket> connections;
  std::string frame;
};

struct tcp_server_transport
{
  uint16_t port{};
  framing_type framing{conf::SLIP};

  std::unique_ptr<ossia::net::protocol_base>
  make(const ossia::net::network_context_ptr& ctx) const
  {
    return ossia::net::make_osc_protocol(
        ctx, {conf::HOST, conf::OSC1_0, framing, conf::NEVER_BUNDLE,
              ossia::net::tcp_server_configuration{{"127.0.0.1", port}}});
  }

  struct sender : stream_client_peer<boost::asio::ip::tcp>
  {
    explicit sender(const tcp_server_transport& t)
        : stream_client_peer{
            {boost::asio::ip::make_address("127.0.0.1"), t.port}, framed(t.framing)}
    {
    }
  };
};

struct tcp_client_transport
{
  using peer_type = stream_server_peer<boost::asio::ip::tcp>;
  tcp_client_transport(uint16_t port, framing_type framing)
      : port{port}
      , framing{framing}
      , peer{std::make_shared<peer_type>(
            boost::asio::ip::tcp::endpoint{
                boost::asio::ip::make_address("127.0.0.1"), port},
            framed(framing))}
  {
  }

  uint16_t port{};
  framing_type framing{conf::SLIP};
  std::shared_ptr<peer_type> peer;

  std::unique_ptr<ossia::net::protocol_base>
  make(const ossia::net::network_context_ptr& ctx) const
  {
    return ossia::net::make_osc_protocol(
        ctx, {conf::MIRROR, conf::OSC1_0, framing, conf::NEVER_BUNDLE,
              ossia::net::tcp_client_configuration{{"127.0.0.1", port}}});
  }

  struct sender
  {
    explicit sender(const tcp_client_transport& t)
        : peer{*t.peer}
    {
    }
    void send() { peer.send(); }
    peer_type& peer;
  };
};

struct unix_stream_server_transport
{
  std::string path;

  std::unique_ptr<ossia::net::protocol_base>
  make(const ossia::net::network_context_ptr& ctx) const
  {
    ossia::net::unix_stream_configuration unix_conf;
    unix_conf.fd = path;
    return ossia::net::make_osc_protocol(
        ctx, {conf::HOST, conf::OSC1_0, conf::SLIP, conf::NEVER_BUNDLE, unix_conf});
  }

  struct sender : stream_client_peer<boost::asio::local::stream_protocol>
  {
    explicit sender(const unix_stream_server_transport& t)
        : stream_client_peer{t.path, framed(conf::SLIP)}
    {
    }
  };
};

struct unix_stream_client_transport
{
  using peer_type = stream_server_peer<boost::asio::local::stream_protocol>;
  explicit unix_stream_client_transport(std::string p)
      : path{std::move(p)}
      , peer{[this] {
        ::unlink(path.c_str());
        return std::make_shared<peer_type>(path, framed(conf::SLIP));
      }()}
  {
  }

  std::string path;
  std::shared_ptr<peer_type> peer;

  std::unique_ptr<ossia::net::protocol_base>
  make(const ossia::net::network_context_ptr& ctx) const
  {
    ossia::net::unix_stream_configuration unix_conf;
    unix_conf.fd = path;
    return ossia::net::make_osc_protocol(
        ctx, {conf::MIRROR, conf::OSC1_0, conf::SLIP, conf::NEVER_BUNDLE, unix_conf});
  }

  struct sender
  {
    explicit sender(const unix_stream_client_transport& t)
        : peer{*t.peer}
    {
    }
    void send() { peer.send(); }
    peer_type& peer;
  };
};

//! A pseudo-terminal stands in for the serial port: the protocol opens its
//! slave side, the test writes to its master side.
struct serial_transport
{
  struct pty
  {
    pty()
    {
      master = ::posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
      if(master < 0)
        return;
      if(::grantpt(master) != 0 || ::unlockpt(master) != 0)
        return;
      if(const char* name = ::ptsname(master))
        slave = name;
      // Raw until the protocol opens the slave (asio makes it raw then too)
      termios t{};
      if(::tcgetattr(master, &t) == 0)
      {
        ::cfmakeraw(&t);
        ::tcsetattr(master, TCSANOW, &t);
      }
    }
    ~pty()
    {
      if(master >= 0)
        ::close(master);
    }
    int master{-1};
    std::string slave;
  };

  serial_transport()
      : terminal{std::make_shared<pty>()}
  {
  }

  bool valid() const { return terminal->master >= 0 && !terminal->slave.empty(); }

  std::shared_ptr<pty> terminal;

  std::unique_ptr<ossia::net::protocol_base>
  make(const ossia::net::network_context_ptr& ctx) const
  {
    ossia::net::serial_configuration serial;
    serial.port = terminal->slave;
    serial.baud_rate = 115200;
    return ossia::net::make_osc_protocol(
        ctx, {conf::MIRROR, conf::OSC1_0, conf::SLIP, conf::NEVER_BUNDLE, serial});
  }

  struct sender
  {
    explicit sender(const serial_transport& t)
        : master{t.terminal->master}
        , f{framed(conf::SLIP)}
    {
    }
    void send()
    {
      // Without a reader the terminal fills up: then the write fails
      if(::write(master, f.data(), f.size()) < 0)
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    int master{};
    std::string f;
  };
};

//! The WebSocket peers run on a thread of their own, as the handshake needs
//! both sides: send() asks for one more message, sent to every connection
//! once there is one (at most 256 waiting).
struct ws_peer
{
  struct session
  {
    explicit session(tcp::socket s)
        : stream{std::move(s)}
    {
      stream.binary(true);
    }
    websocket::stream<tcp::socket> stream;
    beast::flat_buffer buffer;
    std::string data{payload()};
    bool open{};
    bool writing{};
    bool dead{};
  };

  void start()
  {
    thread = std::thread{[this] {
      while(running)
      {
        context.poll();
        context.restart();
        on_poll();
        std::erase_if(sessions, [](auto& s) { return s->dead && !s->writing; });
        if(pending.load() > 0)
        {
          bool sent = false;
          for(auto& s : sessions)
          {
            if(s->open && !s->writing)
            {
              write(s);
              sent = true;
            }
          }
          if(sent)
            pending--;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
      for(auto& s : sessions)
      {
        if(s->open && !s->writing)
        {
          s->stream.async_close(websocket::close_code::going_away, [s](auto) { });
        }
        else
        {
          boost::system::error_code ec;
          beast::get_lowest_layer(s->stream).close(ec);
        }
      }
      for(int i = 0; i < 20; i++)
      {
        context.poll();
        context.restart();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    }};
  }

  void stop()
  {
    running = false;
    if(thread.joinable())
      thread.join();
  }

  void send()
  {
    if(pending.load() < 256)
      pending++;
    else
      std::this_thread::sleep_for(std::chrono::microseconds(100));
  }

  void opened(const std::shared_ptr<session>& s)
  {
    s->open = true;
    read(s);
  }

  void forget(const std::shared_ptr<session>& s)
  {
    if(s->dead)
      return;
    s->open = false;
    s->dead = true;
    on_forget();
  }

  // Reads what the protocol sends, and its close and ping frames
  void read(const std::shared_ptr<session>& s)
  {
    s->stream.async_read(s->buffer, [this, s](boost::system::error_code ec, std::size_t) {
      if(ec)
        return forget(s);
      s->buffer.clear();
      read(s);
    });
  }

  void write(const std::shared_ptr<session>& s)
  {
    s->writing = true;
    s->stream.async_write(
        boost::asio::buffer(s->data), [this, s](boost::system::error_code ec, std::size_t) {
      s->writing = false;
      if(ec)
        forget(s);
    });
  }

  bool has_session() const
  {
    return std::any_of(
        sessions.begin(), sessions.end(), [](auto& s) { return !s->dead; });
  }

  virtual void on_poll() { }
  virtual void on_forget() { }
  virtual ~ws_peer() = default;

  boost::asio::io_context context;
  std::vector<std::shared_ptr<session>> sessions;
  std::atomic_int pending{0};
  std::atomic_bool running{true};
  std::thread thread;
};

//! The peer of a WebSocket client protocol
struct ws_server_peer : ws_peer
{
  explicit ws_server_peer(uint16_t port)
      : acceptor{context}
  {
    const tcp::endpoint ep{boost::asio::ip::make_address("127.0.0.1"), port};
    acceptor.open(ep.protocol());
    acceptor.set_option(tcp::acceptor::reuse_address(true));
    acceptor.bind(ep);
    acceptor.listen();
    accept();
    start();
  }
  ~ws_server_peer() override
  {
    stop();
    boost::system::error_code ec;
    acceptor.close(ec);
  }

  void accept()
  {
    acceptor.async_accept([this](boost::system::error_code ec, tcp::socket sock) {
      if(ec)
        return;
      auto s = std::make_shared<session>(std::move(sock));
      sessions.push_back(s);
      s->stream.async_accept([this, s](boost::system::error_code ec) {
        if(ec)
          return forget(s);
        opened(s);
      });
      accept();
    });
  }

  tcp::acceptor acceptor;
};

//! The peer of a WebSocket server protocol: connects, again when needed
struct ws_client_peer : ws_peer
{
  explicit ws_client_peer(uint16_t port)
      : port{port}
  {
    start();
  }
  ~ws_client_peer() override { stop(); }

  void on_poll() override
  {
    if(connecting || has_session())
      return;
    connecting = true;
    auto s = std::make_shared<session>(tcp::socket{context});
    sessions.push_back(s);
    beast::get_lowest_layer(s->stream).async_connect(
        {boost::asio::ip::make_address("127.0.0.1"), port},
        [this, s](boost::system::error_code ec) {
      if(ec)
      {
        connecting = false;
        return forget(s);
      }
      s->stream.async_handshake(
          "127.0.0.1:" + std::to_string(this->port), "/",
          [this, s](boost::system::error_code ec) {
        connecting = false;
        if(ec)
          return forget(s);
        opened(s);
      });
    });
  }
  void on_forget() override { std::this_thread::sleep_for(std::chrono::microseconds(500)); }

  uint16_t port{};
  bool connecting{};
};

struct ws_server_transport
{
  static constexpr std::chrono::milliseconds connection_time{5};

  uint16_t port{};

  std::unique_ptr<ossia::net::protocol_base>
  make(const ossia::net::network_context_ptr& ctx) const
  {
    return ossia::net::make_osc_protocol(
        ctx, {conf::HOST, conf::OSC1_0, conf::SLIP, conf::NEVER_BUNDLE,
              ossia::net::ws_server_configuration{port}});
  }

  struct sender
  {
    explicit sender(const ws_server_transport& t)
        : peer{std::make_unique<ws_client_peer>(t.port)}
    {
    }
    void send() { peer->send(); }
    std::unique_ptr<ws_client_peer> peer;
  };
};

struct ws_client_transport
{
  static constexpr std::chrono::milliseconds connection_time{5};

  explicit ws_client_transport(uint16_t p)
      : port{p}
      , peer{std::make_shared<ws_server_peer>(p)}
  {
  }

  uint16_t port{};
  std::shared_ptr<ws_server_peer> peer;

  std::unique_ptr<ossia::net::protocol_base>
  make(const ossia::net::network_context_ptr& ctx) const
  {
    return ossia::net::make_osc_protocol(
        ctx, {conf::MIRROR, conf::OSC1_0, conf::SLIP, conf::NEVER_BUNDLE,
              ossia::net::ws_client_configuration{
                  "ws://127.0.0.1:" + std::to_string(port)}});
  }

  struct sender
  {
    explicit sender(const ws_client_transport& t)
        : peer{*t.peer}
    {
    }
    void send() { peer.send(); }
    ws_server_peer& peer;
  };
};

//! Every case, for a transport made by make_transport (a fresh one each: the
//! peer of a client protocol holds connections).
template <typename MakeTransport>
void all_cases(MakeTransport make_transport)
{
  SECTION("released while a message is handled")
  {
    released_while_a_datagram_is_handled(make_transport(0));
  }
  SECTION("released by score under traffic")
  {
    released_by_score_under_traffic(make_transport(1));
  }
  SECTION("destroyed off the network thread under traffic")
  {
    destroyed_off_the_network_thread_under_traffic(make_transport(2));
  }
  SECTION("stopped applies nothing")
  {
    stopped_device_applies_nothing(make_transport(3));
  }
  SECTION("receives once it has its device")
  {
    receives_once_it_has_its_device(make_transport(4));
  }
  SECTION("given another device under traffic")
  {
    given_another_device_under_traffic(make_transport(5));
  }
}
}

TEST_CASE("osc_tcp_server_device_under_traffic", "[osc][tcp][lifetime]")
{
  const framing_type framing = GENERATE(conf::SLIP, conf::SIZE_PREFIX, conf::COBS);
  CAPTURE(int(framing));
  all_cases([&](int i) {
    return tcp_server_transport{uint16_t(24100 + 10 * framing + i), framing};
  });
}

TEST_CASE("osc_tcp_client_device_under_traffic", "[osc][tcp][lifetime]")
{
  const framing_type framing = GENERATE(conf::SLIP, conf::SIZE_PREFIX, conf::COBS);
  CAPTURE(int(framing));
  all_cases([&](int i) {
    return tcp_client_transport{uint16_t(24200 + 10 * framing + i), framing};
  });
}

TEST_CASE("osc_unix_stream_server_device_under_traffic", "[osc][unix][lifetime]")
{
  all_cases([&](int i) {
    return unix_stream_server_transport{
        ossia_test::unix_socket_path("stream_server_" + std::to_string(i))};
  });
}

TEST_CASE("osc_unix_stream_client_device_under_traffic", "[osc][unix][lifetime]")
{
  all_cases([&](int i) {
    return unix_stream_client_transport{
        ossia_test::unix_socket_path("stream_client_" + std::to_string(i))};
  });
}

TEST_CASE("osc_serial_device_under_traffic", "[osc][serial][lifetime]")
{
  if(!serial_transport{}.valid())
    SKIP("could not allocate a pseudo-terminal");
  all_cases([&](int) { return serial_transport{}; });
}

TEST_CASE("osc_ws_server_device_under_traffic", "[osc][ws][lifetime]")
{
  all_cases([&](int i) { return ws_server_transport{uint16_t(24300 + i)}; });
}

TEST_CASE("osc_ws_client_device_under_traffic", "[osc][ws][lifetime]")
{
  all_cases([&](int i) { return ws_client_transport{uint16_t(24400 + i)}; });
}
