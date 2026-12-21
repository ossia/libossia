#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>

#include <ossia-qt/qml_protocols.hpp>

#include <boost/asio/buffers_iterator.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>

#include <QCoreApplication>
#include <QJSEngine>

#include "include_catch.hpp"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include <wobjectimpl.h>
#include <verdigris>

using namespace std::chrono_literals;
namespace asio = boost::asio;
using asio::ip::tcp;

class HttpProbe : public QObject
{
  W_OBJECT(HttpProbe)
public:
  QStringList events;
  void hit(QString what) { events.push_back(what); }
  W_INVOKABLE(hit)
};
W_OBJECT_IMPL(HttpProbe)

namespace
{
struct recording_server
{
  asio::io_context ctx;
  tcp::acceptor acceptor;
  uint16_t port{};
  std::mutex mutex;
  std::string request;
  std::atomic_bool received{};
  std::thread thread;

  explicit recording_server(asio::ip::address addr)
      : acceptor{ctx, tcp::endpoint{addr, 0}}
      , port{acceptor.local_endpoint().port()}
  {
    thread = std::thread{[this] {
      boost::system::error_code ec;
      tcp::socket socket(ctx);
      acceptor.accept(socket, ec);
      if(ec)
        return;
      asio::streambuf buf;
      asio::read_until(socket, buf, "\r\n\r\n", ec);
      {
        std::lock_guard l{mutex};
        request.assign(asio::buffers_begin(buf.data()), asio::buffers_end(buf.data()));
      }
      received = true;
      const std::string_view reply
          = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
      asio::write(socket, asio::buffer(reply), ec);
      socket.shutdown(tcp::socket::shutdown_both, ec);
    }};
  }

  ~recording_server()
  {
    boost::system::error_code ec;
    acceptor.close(ec);
    thread.join();
  }

  std::string host_header()
  {
    std::lock_guard l{mutex};
    const auto begin = request.find("\r\nHost: ");
    if(begin == std::string::npos)
      return {};
    const auto end = request.find("\r\n", begin + 2);
    return request.substr(begin + 8, end - begin - 8);
  }
};

struct qml_http_fixture
{
  int argc{};
  char** argv{};
  QCoreApplication app{argc, argv};
  std::shared_ptr<ossia::net::network_context> ctx
      = std::make_shared<ossia::net::network_context>();
  boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work{
      ctx->context.get_executor()};
  std::thread network{[this] { ctx->context.run(); }};
  std::unique_ptr<QJSEngine> engine = std::make_unique<QJSEngine>();
  HttpProbe probe;

  qml_http_fixture()
  {
    auto protocols = new ossia::qt::qml_protocols{ctx, nullptr};
    engine->globalObject().setProperty("Protocols", engine->newQObject(protocols));
    QJSEngine::setObjectOwnership(&probe, QJSEngine::CppOwnership);
    engine->globalObject().setProperty("Probe", engine->newQObject(&probe));
  }

  ~qml_http_fixture()
  {
    engine.reset();
    work.reset();
    ctx->context.stop();
    network.join();
  }

  template <typename F>
  bool spin(F pred, std::chrono::milliseconds timeout = 5000ms)
  {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while(!pred())
    {
      if(std::chrono::steady_clock::now() >= deadline)
        return false;
      QCoreApplication::processEvents();
      std::this_thread::sleep_for(1ms);
    }
    return true;
  }

  // `script` and `expected` have %1 replaced by the port of the server
  void check_host(asio::ip::address addr, QString script, QString expected)
  {
    recording_server srv{addr};
    probe.events.clear();
    auto res = engine->evaluate(script.arg(srv.port));
    INFO(script.toStdString() << " -> " << res.toString().toStdString());
    REQUIRE(!res.isError());
    REQUIRE(spin([&] { return srv.received.load(); }));
    CHECK(spin([&] { return probe.events.contains(QStringLiteral("ok")); }));
    CHECK(srv.host_header() == expected.arg(srv.port).toStdString());
  }
};

bool has_ipv6_loopback()
{
  asio::io_context ctx;
  boost::system::error_code ec;
  tcp::acceptor a{ctx};
  a.open(tcp::v6(), ec);
  if(!ec)
    a.bind({asio::ip::address_v6::loopback(), 0}, ec);
  return !ec;
}
}

TEST_CASE("Protocols.http sends the authority of the URL as Host", "[qml][http]")
{
  qml_http_fixture f;
  const auto v4 = asio::ip::make_address("127.0.0.1");
  const auto v6 = asio::ip::make_address("::1");
  const QString legacy
      = R"_(Protocols.http("%2", function(body) { Probe.hit(body); }, "GET"))_";
  const QString fetch = R"_(Protocols.http({
        url: "%2",
        onResponse: function(status, body) { Probe.hit(body); },
        onError: function(e) { Probe.hit("error " + e); } }))_";

  for(const auto& script : {legacy, fetch})
  {
    f.check_host(v4, script.arg(QStringLiteral("http://127.0.0.1:%1/x?y=1")), "127.0.0.1:%1");
    f.check_host(v4, script.arg(QStringLiteral("http://localhost:%1/x")), "localhost:%1");
    if(has_ipv6_loopback())
      f.check_host(v6, script.arg(QStringLiteral("http://[::1]:%1/")), "[::1]:%1");
  }
}
