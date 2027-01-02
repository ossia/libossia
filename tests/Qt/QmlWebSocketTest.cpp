#include <ossia/detail/config.hpp>

#include <ossia/network/context.hpp>

#include <ossia-qt/qml_protocols.hpp>

#include <QCoreApplication>
#include <QJSEngine>
#include <QThread>

#include "../Network/WebSocketTestPeer.hpp"
#include "include_catch.hpp"

#include <atomic>
#include <memory>
#include <thread>

#include <wobjectimpl.h>
#include <verdigris>

using namespace std::chrono_literals;
using ossia::test::ws_test_peer;

class Probe : public QObject
{
  W_OBJECT(Probe)
public:
  std::atomic_int off_qt_thread{0};
  std::atomic_int after_socket_death{0};
  std::atomic_bool socket_dead{false};
  QStringList events;

  void hit(QString what)
  {
    if(QThread::currentThread() != QCoreApplication::instance()->thread())
      off_qt_thread++;
    if(socket_dead)
      after_socket_death++;
    events.push_back(what);
  }
  W_INVOKABLE(hit)

  int count(const QString& what) const { return events.count(what); }
};
W_OBJECT_IMPL(Probe)

namespace
{
struct qml_ws_fixture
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
  Probe probe;

  qml_ws_fixture()
  {
    auto protocols = new ossia::qt::qml_protocols{ctx, nullptr};
    engine->globalObject().setProperty("Protocols", engine->newQObject(protocols));
    QJSEngine::setObjectOwnership(&probe, QJSEngine::CppOwnership);
    engine->globalObject().setProperty("Probe", engine->newQObject(&probe));
  }

  ~qml_ws_fixture()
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

  void spin_for(std::chrono::milliseconds d)
  {
    const auto deadline = std::chrono::steady_clock::now() + d;
    while(std::chrono::steady_clock::now() < deadline)
    {
      QCoreApplication::processEvents();
      std::this_thread::sleep_for(1ms);
    }
  }

  QJSValue open_socket(uint16_t port)
  {
    auto res = engine->evaluate(QStringLiteral(R"_(
      Protocols.outboundWS({
        Transport: { Host: "127.0.0.1", Port: %1 },
        onOpen: function(s) { Probe.hit("open"); s.write("from script"); },
        onTextMessage: function(m) { Probe.hit("text"); },
        onBinaryMessage: function(b) { Probe.hit("binary"); },
        onClose: function() { Probe.hit("close"); },
        onError: function() { Probe.hit("error"); }
      })
    )_")
                                    .arg(port));
    REQUIRE(!res.isError());
    REQUIRE(res.isQObject());
    return res;
  }
};
}

TEST_CASE("QML outbound WebSocket: callbacks run on the Qt thread", "[qml][ws]")
{
  ws_test_peer peer;
  qml_ws_fixture f;
  auto sock = f.open_socket(peer.port());

  REQUIRE(f.spin([&] { return f.probe.count("open") == 1; }));
  REQUIRE(ossia::test::wait_until([&] { return peer.messages().size() == 1; }));
  CHECK(peer.messages().front() == "from script");

  peer.send(true, "text");
  peer.send(false, "binary");
  REQUIRE(f.spin(
      [&] { return f.probe.count("text") == 1 && f.probe.count("binary") == 1; }));

  peer.close_all();
  REQUIRE(f.spin([&] { return f.probe.count("close") == 1; }));
  f.spin_for(100ms);

  CHECK(f.probe.count("close") == 1);
  CHECK(f.probe.count("error") == 0);
  CHECK(f.probe.off_qt_thread == 0);
}

TEST_CASE("QML outbound WebSocket: close() reports onClose once", "[qml][ws]")
{
  ws_test_peer peer;
  qml_ws_fixture f;
  auto sock = f.open_socket(peer.port());
  REQUIRE(f.spin([&] { return f.probe.count("open") == 1; }));

  auto close = f.engine->evaluate(QStringLiteral("(function(s) { s.close(); })"));
  REQUIRE(!close.call({sock}).isError());
  f.spin_for(200ms);

  CHECK(f.probe.count("close") == 1);
  CHECK(f.probe.off_qt_thread == 0);
  CHECK(
      ossia::test::wait_until([&] { return peer.closed_by_client_frame == 1; }, 2000ms));
}

TEST_CASE("QML outbound WebSocket: nothing reaches the script after deletion", "[qml][ws]")
{
  ws_test_peer peer;
  qml_ws_fixture f;
  auto sock = f.open_socket(peer.port());
  REQUIRE(f.spin([&] { return f.probe.count("open") == 1; }));

  for(int i = 0; i < 200; i++)
    peer.send(i % 2, "flood");
  REQUIRE(f.spin([&] { return f.probe.count("text") > 0; }));

  f.probe.socket_dead = true;
  delete sock.toQObject();
  peer.close_all();
  f.spin_for(200ms);

  CHECK(f.probe.after_socket_death == 0);
  CHECK(f.probe.off_qt_thread == 0);
}

TEST_CASE("QML outbound WebSocket: the engine dies while messages arrive", "[qml][ws]")
{
  ws_test_peer peer;
  qml_ws_fixture f;
  auto sock = f.open_socket(peer.port());
  REQUIRE(f.spin([&] { return f.probe.count("open") == 1; }));

  for(int i = 0; i < 500; i++)
    peer.send(true, "flood");
  sock = QJSValue{};
  f.probe.socket_dead = true;
  f.engine.reset();
  f.spin_for(100ms);
  peer.close_all();
  f.spin_for(100ms);

  CHECK(f.probe.after_socket_death == 0);
  CHECK(f.probe.off_qt_thread == 0);
}

TEST_CASE("QML outbound WebSocket: an IPv6 host", "[qml][ws]")
{
  std::unique_ptr<ws_test_peer> peer;
  try
  {
    peer = std::make_unique<ws_test_peer>(ws_test_peer::mode::websocket, true);
  }
  catch(...)
  {
    SKIP("no IPv6 loopback");
  }
  const QString host = GENERATE(QStringLiteral("::1"), QStringLiteral("[::1]"));
  CAPTURE(host.toStdString());
  qml_ws_fixture f;
  auto res = f.engine->evaluate(QStringLiteral(R"_(
    Protocols.outboundWS({
      Transport: { Host: "%2", Port: %1 },
      onOpen: function(s) { Probe.hit("open"); },
      onError: function() { Probe.hit("error"); }
    })
  )_")
                                    .arg(peer->port())
                                    .arg(host));
  REQUIRE(res.isQObject());
  REQUIRE(f.spin([&] { return f.probe.count("open") + f.probe.count("error") > 0; }));
  CHECK(f.probe.count("open") == 1);
}

TEST_CASE("QML http: https:// fails instead of going out in clear text", "[qml][http]")
{
  ws_test_peer peer{ws_test_peer::mode::silent};
  qml_ws_fixture f;
  auto res = f.engine->evaluate(QStringLiteral(R"_(
    Protocols.http({
      url: "https://127.0.0.1:%1/x",
      onResponse: function(status, body) { Probe.hit("response"); },
      onError: function(err) { Probe.hit("error"); }
    });
    Protocols.http("https://127.0.0.1:%1/y", function(x) { Probe.hit("legacy"); }, "GET");
  )_")
                                    .arg(peer.port()));
  REQUIRE(!res.isError());
  REQUIRE(f.spin([&] { return f.probe.count("error") == 1; }, 2000ms));
  f.spin_for(200ms);
  CHECK(f.probe.count("response") == 0);
  CHECK(f.probe.count("legacy") == 0);
  CHECK(peer.accepted == 0);
}
