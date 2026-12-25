// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "ServusAvahiTest.hpp"

#include "include_catch.hpp"

#include <catch2/generators/catch_generators.hpp>

#include <dbus/dbus.h>

#include <linux/sockios.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{
using namespace std::chrono_literals;
using Servus = servus::avahi::Servus;

constexpr const char* type = "_osc._udp";

//! A system bus of its own, with what a client asks of the Avahi daemon.
class PrivateBus
{
public:
  PrivateBus()
  {
    char dir[] = "/tmp/ossia-bus-XXXXXX";
    if(!mkdtemp(dir))
      return;
    m_dir = dir;
    const auto conf = m_dir / "bus.conf";
    std::ofstream{conf}
        << "<busconfig><type>system</type><listen>unix:dir=" << dir
        << "</listen><auth>EXTERNAL</auth><policy context=\"default\">"
           "<allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/>"
           "<allow own=\"*\"/><allow user=\"*\"/></policy></busconfig>";
    const auto address = startDaemon("--config-file=" + conf.string());
    if(address.empty())
      return;

    setenv("DBUS_SYSTEM_BUS_ADDRESS", address.c_str(), 1);
    m_avahi = connect();
    if(!m_avahi)
      return;
    dbus_bus_request_name(m_avahi, "org.freedesktop.Avahi", 0, nullptr);
    m_thread = std::thread{[this] {
      while(!m_stop && dbus_connection_read_write(m_avahi, 20))
        while(auto msg = dbus_connection_pop_message(m_avahi))
        {
          if(dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_METHOD_CALL)
            answer(*msg);
          dbus_message_unref(msg);
        }
    }};
  }

  ~PrivateBus()
  {
    m_stop = true;
    if(m_thread.joinable())
      m_thread.join();
    if(m_avahi)
      disconnect(m_avahi);
    if(m_daemon > 0)
    {
      kill(m_daemon, SIGTERM);
      waitpid(m_daemon, nullptr, 0);
    }
    std::error_code ec;
    if(!m_dir.empty())
      std::filesystem::remove_all(m_dir, ec);
  }

  PrivateBus(const PrivateBus&) = delete;
  PrivateBus& operator=(const PrivateBus&) = delete;

  bool running() const { return m_avahi; }

  //! How many times this was asked of Avahi
  int calls(const std::string& method) const
  {
    std::lock_guard lock{m_mutex};
    return std::ranges::count(m_calls, method);
  }

  //! Avahi answers an error to this
  void refuse(const std::string& method)
  {
    std::lock_guard lock{m_mutex};
    m_refused = method;
  }

  //! Avahi does not answer to this until it is released, or too late
  void hold(const std::string& method)
  {
    std::lock_guard lock{m_mutex};
    m_held = method;
  }
  void release() { hold({}); }
  bool holding() const { return m_holding; }

  //! What browsing finds, and if it is resolved at once
  void setServices(std::vector<std::string> names, bool resolved = true)
  {
    std::lock_guard lock{m_mutex};
    m_services = std::move(names);
    m_resolved = resolved;
    m_pending.clear();
  }

  //! The answers to the resolvers that wait
  void resolve()
  {
    std::lock_guard lock{m_mutex};
    for(const auto& p : m_pending)
      found(p);
    m_pending.clear();
    dbus_connection_flush(m_avahi);
  }

  //! The service is not there any more
  void removeService(const std::string& service)
  {
    std::lock_guard lock{m_mutex};
    browserEvent("ItemRemove", m_browser.client, m_browser.path, service);
    dbus_connection_flush(m_avahi);
  }

  //! The daemon goes away, and comes back
  void setPresent(bool present)
  {
    if(present)
      dbus_bus_request_name(m_avahi, "org.freedesktop.Avahi", 0, nullptr);
    else
      dbus_bus_release_name(m_avahi, "org.freedesktop.Avahi", nullptr);
  }

  //! Other programs which come and go: two signals each, for every client
  void traffic(int programs)
  {
    for(int i = 0; i < programs; i++)
      if(auto c = connect())
        disconnect(c);
  }

  //! The host takes another name: its records are registered again
  void renameHost()
  {
    for(const dbus_int32_t state : {1, 2})
    {
      const char* error = "";
      auto msg = dbus_message_new_signal(
          "/", "org.freedesktop.Avahi.Server", "StateChanged");
      dbus_message_append_args(
          msg, DBUS_TYPE_INT32, &state, DBUS_TYPE_STRING, &error, DBUS_TYPE_INVALID);
      send(msg);
    }
    dbus_connection_flush(m_avahi);
  }

private:
  struct Resolver
  {
    std::string client, path, name;
  };

  std::string startDaemon(const std::string& conf)
  {
    int out[2];
    if(pipe(out) != 0)
      return {};
    m_daemon = fork();
    if(m_daemon == 0)
    {
      prctl(PR_SET_PDEATHSIG, SIGTERM);
      dup2(out[1], 1);
      close(out[0]);
      close(out[1]);
      execlp(
          "dbus-daemon", "dbus-daemon", "--nofork", "--nosyslog", "--print-address=1",
          conf.c_str(), nullptr);
      _exit(127);
    }
    close(out[1]);
    std::string address;
    if(m_daemon > 0)
      for(char c; read(out[0], &c, 1) == 1 && c != '\n';)
        address += c;
    close(out[0]);
    return address;
  }

  static DBusConnection* connect()
  {
    auto c = dbus_bus_get_private(DBUS_BUS_SYSTEM, nullptr);
    if(c)
      dbus_connection_set_exit_on_disconnect(c, false);
    return c;
  }

  static void disconnect(DBusConnection* c)
  {
    dbus_connection_close(c);
    dbus_connection_unref(c);
  }

  void send(DBusMessage* msg)
  {
    dbus_connection_send(m_avahi, msg, nullptr);
    dbus_message_unref(msg);
  }

  void answer(DBusMessage& msg)
  {
    const std::string method = dbus_message_get_member(&msg);
    const std::string client = dbus_message_get_sender(&msg);
    {
      std::unique_lock lock{m_mutex};
      m_calls.push_back(method);
      m_holding = m_held == method;
      for(int i = 0; i < 300 && m_held == method; i++)
      {
        lock.unlock();
        std::this_thread::sleep_for(10ms);
        lock.lock();
      }
      m_holding = false;
    }

    std::lock_guard lock{m_mutex};
    if(method == m_refused)
    {
      send(dbus_message_new_error(
          &msg, "org.freedesktop.Avahi.TooManyObjectsError", "refused"));
      dbus_connection_flush(m_avahi);
      return;
    }

    auto reply = dbus_message_new_method_return(&msg);
    const char* name = "test";
    const auto object = "/Client/" + method + std::to_string(m_calls.size());
    const char* path = object.c_str();
    const dbus_uint32_t version = 515;
    const bool server = !strcmp(dbus_message_get_path(&msg), "/");
    const dbus_int32_t state = server ? 2 : 0;
    const dbus_bool_t empty = false;
    if(method.ends_with("New"))
      dbus_message_append_args(reply, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID);
    else if(method == "GetVersionString" || method.starts_with("GetHostName"))
      dbus_message_append_args(reply, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
    else if(method == "GetAPIVersion")
      dbus_message_append_args(reply, DBUS_TYPE_UINT32, &version, DBUS_TYPE_INVALID);
    else if(method == "GetState")
      dbus_message_append_args(reply, DBUS_TYPE_INT32, &state, DBUS_TYPE_INVALID);
    else if(method == "IsEmpty")
      dbus_message_append_args(reply, DBUS_TYPE_BOOLEAN, &empty, DBUS_TYPE_INVALID);
    send(reply);

    if(method == "ServiceBrowserNew")
    {
      m_browser = {client, object, {}};
      for(const auto& service : m_services)
        browserEvent("ItemNew", client, object, service);
    }
    else if(method == "ServiceResolverNew")
    {
      dbus_int32_t itf, proto;
      dbus_message_get_args(
          &msg, nullptr, DBUS_TYPE_INT32, &itf, DBUS_TYPE_INT32, &proto,
          DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID);
      if(m_resolved)
        found({client, object, name});
      else
        m_pending.push_back({client, object, name});
    }
    dbus_connection_flush(m_avahi);
  }

  void browserEvent(
      const char* event, const std::string& client, const std::string& path,
      const std::string& service)
  {
    auto msg = dbus_message_new_signal(
        path.c_str(), "org.freedesktop.Avahi.ServiceBrowser", event);
    dbus_message_set_destination(msg, client.c_str());
    const dbus_int32_t itf = 1, proto = 0;
    const dbus_uint32_t flags = 0;
    const char* name = service.c_str();
    const char* domain = "local";
    dbus_message_append_args(
        msg, DBUS_TYPE_INT32, &itf, DBUS_TYPE_INT32, &proto, DBUS_TYPE_STRING, &name,
        DBUS_TYPE_STRING, &type, DBUS_TYPE_STRING, &domain, DBUS_TYPE_UINT32, &flags,
        DBUS_TYPE_INVALID);
    send(msg);
  }

  void found(const Resolver& r)
  {
    auto msg = dbus_message_new_signal(
        r.path.c_str(), "org.freedesktop.Avahi.ServiceResolver", "Found");
    dbus_message_set_destination(msg, r.client.c_str());
    const dbus_int32_t itf = 1, proto = 0;
    const dbus_uint16_t port = 1234;
    const dbus_uint32_t flags = 0;
    const char* name = r.name.c_str();
    const char* domain = "local";
    const char* host = "test.local";
    const char* address = "127.0.0.1";
    dbus_message_append_args(
        msg, DBUS_TYPE_INT32, &itf, DBUS_TYPE_INT32, &proto, DBUS_TYPE_STRING, &name,
        DBUS_TYPE_STRING, &type, DBUS_TYPE_STRING, &domain, DBUS_TYPE_STRING, &host,
        DBUS_TYPE_INT32, &proto, DBUS_TYPE_STRING, &address, DBUS_TYPE_UINT16, &port,
        DBUS_TYPE_INVALID);
    DBusMessageIter it, txt;
    dbus_message_iter_init_append(msg, &it);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "ay", &txt);
    dbus_message_iter_close_container(&it, &txt);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &flags);
    send(msg);
  }

  std::filesystem::path m_dir;
  pid_t m_daemon{-1};
  DBusConnection* m_avahi{};
  std::thread m_thread;
  std::atomic_bool m_stop{};
  std::atomic_bool m_holding{};

  mutable std::mutex m_mutex;
  std::vector<std::string> m_calls;
  std::string m_refused;
  std::string m_held;
  std::vector<std::string> m_services;
  std::vector<Resolver> m_pending;
  Resolver m_browser;
  bool m_resolved{true};
};

//! libdbus reads the address of the bus once: the same one for all the tests
PrivateBus& privateBus()
{
  static PrivateBus bus;
  if(!bus.running())
    SKIP("no dbus-daemon");
  try
  {
    servus::avahi::libavahi::instance();
  }
  catch(const std::exception& e)
  {
    SKIP(e.what());
  }
  bus.refuse({});
  bus.release();
  bus.setServices({});
  return bus;
}

template <typename F>
bool eventually(F f)
{
  for(int i = 0; i < 150; i++)
  {
    if(f())
      return true;
    std::this_thread::sleep_for(20ms);
  }
  return f();
}

//! Bytes that wait in the sockets of this process
int unreadBytes()
{
  int total = 0;
  for(auto& e : std::filesystem::directory_iterator("/proc/self/fd"))
  {
    std::error_code ec;
    if(!std::filesystem::is_socket(e.path(), ec))
      continue;
    int n = 0;
    if(ioctl(std::stoi(e.path().filename().string()), SIOCINQ, &n) == 0)
      total += n;
  }
  return total;
}

struct Listener final : servus::Listener
{
  void instanceAdded(const std::string& name) override
  {
    added++;
    if(onAdded)
      onAdded(name);
  }
  void instanceRemoved(const std::string& name) override
  {
    removed++;
    if(onRemoved)
      onRemoved(name);
  }

  std::function<void(const std::string&)> onAdded, onRemoved;
  std::atomic_int added{}, removed{};
};

bool browseUntil(Servus& s, const std::function<bool()>& done)
{
  for(int i = 0; i < 100 && !done(); i++)
    s.browse(20);
  return done();
}
}

TEST_CASE("test_servus_announced_reads_the_bus", "[zeroconf]")
{
  auto& bus = privateBus();
  const int commits = bus.calls("Commit");
  Servus osc{type};
  Servus ws{"_oscjson._tcp"};
  REQUIRE(osc.announce(5998, "read"));
  REQUIRE(ws.announce(5999, "read"));
  REQUIRE(bus.calls("Commit") == commits + 2);

  bus.traffic(300);
  CHECK(eventually([] { return unreadBytes() == 0; }));

  bus.renameHost();
  CHECK(eventually([&] { return bus.calls("Commit") == commits + 4; }));

  // And after a time of browsing
  REQUIRE(osc.beginBrowsing(servus::Interface::IF_ALL));
  osc.browse(10);
  osc.endBrowsing();
  CHECK(osc.isAnnounced());
  bus.traffic(300);
  CHECK(eventually([] { return unreadBytes() == 0; }));

  const int resets = bus.calls("Reset");
  osc.withdraw();
  CHECK(!osc.isAnnounced());
  CHECK(bus.calls("Reset") == resets + 1);
  ws.withdraw();
  CHECK(bus.calls("Reset") == resets + 2);
}

TEST_CASE("test_servus_in_two_files", "[zeroconf]")
{
  auto& bus = privateBus();
  const int resets = bus.calls("Reset");
  for(int i = 0; i < 5; i++)
  {
    auto here = std::make_unique<Servus>(type);
    here->announce(5998, "here");
    auto there = announceElsewhere(5999);
    CHECK(there->isAnnounced());
    destroyElsewhere(std::move(here));
    there.reset();
  }
  CHECK(bus.calls("Reset") == resets + 10);
}

TEST_CASE("test_servus_browser_refused", "[zeroconf]")
{
  auto& bus = privateBus();
  Servus s{type};
  CHECK(!s.browse(0));
  REQUIRE(s.announce(5998, "refused"));

  bus.refuse("ServiceBrowserNew");
  CHECK(!s.beginBrowsing(servus::Interface::IF_ALL));
  CHECK(!s.isBrowsing());
  for(int i = 0; i < 20; i++)
    CHECK(!s.browse(1));
  CHECK(s.isAnnounced());

  bus.refuse({});
  CHECK(s.beginBrowsing(servus::Interface::IF_ALL));
  CHECK(s.browse(1));
}

TEST_CASE("test_servus_resolvers_end_with_the_browsing", "[zeroconf]")
{
  auto& bus = privateBus();
  bus.setServices({"a", "b"}, false);
  Listener listener;
  Servus s{type};
  s.addListener(&listener);
  REQUIRE(s.announce(5998, "resolvers"));

  const int resolvers = bus.calls("ServiceResolverNew");
  REQUIRE(s.beginBrowsing(servus::Interface::IF_ALL));
  REQUIRE(browseUntil(
      s, [&] { return bus.calls("ServiceResolverNew") == resolvers + 2; }));
  s.endBrowsing();
  bus.resolve();

  // Only what the second search finds
  bus.setServices({"c"});
  REQUIRE(s.beginBrowsing(servus::Interface::IF_ALL));
  CHECK(browseUntil(s, [&] { return s.getInstances() == servus::Strings{"c"}; }));
  s.browse(200);
  CHECK(listener.added == 1);
  CHECK(s.getInstances() == servus::Strings{"c"});
}

TEST_CASE("test_servus_other_hosts_are_not_kept", "[zeroconf]")
{
  auto& bus = privateBus();
  bus.setServices({"a", "b"});
  Servus s{type};
  const int freed = bus.calls("Free");
  REQUIRE(s.beginBrowsing(servus::Interface::IF_LOCAL));
  CHECK(browseUntil(s, [&] { return bus.calls("Free") == freed + 2; }));
  CHECK(s.getInstances().empty());
}

TEST_CASE("test_servus_listener_uses_the_service", "[zeroconf]")
{
  auto& bus = privateBus();
  bus.setServices({"a", "b"});
  Servus s{type};
  REQUIRE(s.announce(5998, "listener"));
  Listener listener;
  s.addListener(&listener);

  SECTION("set")
  {
    const int commits = bus.calls("Commit");
    listener.onAdded = [&](const std::string& name) { s.set("last", name); };
    REQUIRE(s.beginBrowsing(servus::Interface::IF_ALL));
    CHECK(browseUntil(s, [&] { return listener.added == 2; }));
    CHECK(bus.calls("Commit") == commits + 2);
    CHECK(s.get("a", "servus_port") == "1234");
  }
  SECTION("endBrowsing")
  {
    listener.onAdded = [&](const std::string&) { s.endBrowsing(); };
    REQUIRE(s.beginBrowsing(servus::Interface::IF_ALL));
    CHECK(browseUntil(s, [&] { return !s.isBrowsing(); }));
    CHECK(listener.added == 1);
  }
  SECTION("browse")
  {
    int refused = 0;
    listener.onAdded = [&](const std::string&) { refused += !s.browse(0); };
    REQUIRE(s.beginBrowsing(servus::Interface::IF_ALL));
    CHECK(browseUntil(s, [&] { return listener.added == 2; }));
    CHECK(refused == 2);
    CHECK(s.browse(1));
  }
  CHECK(s.isAnnounced());
}

TEST_CASE("test_servus_listener_removes_listeners", "[zeroconf]")
{
  auto& bus = privateBus();
  bus.setServices({"a"});
  Servus s{type};
  Listener listeners[3];
  for(auto& l : listeners)
    s.addListener(&l);
  const auto count = [&](std::atomic_int Listener::*n) {
    int total = 0;
    for(auto& l : listeners)
      total += l.*n;
    return total;
  };
  const bool all = GENERATE(false, true);
  // The first one called removes itself, or everyone
  const auto remove = [&](Listener& self) {
    if(!all)
      s.removeListener(&self);
    else
      for(auto& l : listeners)
        s.removeListener(&l);
  };

  SECTION("added")
  {
    for(auto& l : listeners)
      l.onAdded = [&](const std::string&) { remove(l); };
    REQUIRE(s.beginBrowsing(servus::Interface::IF_ALL));
    CHECK(browseUntil(s, [&] { return !s.getInstances().empty(); }));
    CHECK(count(&Listener::added) == (all ? 1 : 3));
  }
  SECTION("removed")
  {
    for(auto& l : listeners)
      l.onRemoved = [&](const std::string&) { remove(l); };
    REQUIRE(s.beginBrowsing(servus::Interface::IF_ALL));
    REQUIRE(browseUntil(s, [&] { return !s.getInstances().empty(); }));
    bus.removeService("a");
    CHECK(browseUntil(s, [&] { return s.getInstances().empty(); }));
    CHECK(count(&Listener::removed) == (all ? 1 : 3));
  }
}

TEST_CASE("test_servus_daemon_goes_away", "[zeroconf]")
{
  auto& bus = privateBus();
  bus.setServices({"a"});
  Servus s{type};
  REQUIRE(s.beginBrowsing(servus::Interface::IF_ALL));
  REQUIRE(browseUntil(s, [&] { return !s.getInstances().empty(); }));

  bus.setPresent(false);
  CHECK(browseUntil(s, [&] { return !s.isBrowsing(); }));
  // Nothing would end this one
  if(!s.isBrowsing())
    CHECK(!s.browse(-1));

  bus.setPresent(true);
  CHECK(s.beginBrowsing(servus::Interface::IF_ALL));
  CHECK(browseUntil(s, [&] { return !s.getInstances().empty(); }));
}

TEST_CASE("test_servus_withdrawn_during_a_rename", "[zeroconf]")
{
  auto& bus = privateBus();
  Servus s{type};
  REQUIRE(s.announce(5998, "renamed"));
  const int commits = bus.calls("Commit");

  bus.hold("AddService");
  bus.renameHost();
  CHECK(eventually([&] { return bus.holding(); }));
  std::thread withdrawing{[&] { s.withdraw(); }};
  std::this_thread::sleep_for(100ms);
  bus.release();
  withdrawing.join();
  // It waits for the call that was made, not for those that would follow
  CHECK(bus.calls("Commit") == commits);
}

TEST_CASE("test_servus_resolver_refused", "[zeroconf]")
{
  auto& bus = privateBus();
  bus.setServices({"a"});
  bus.refuse("ServiceResolverNew");
  Servus s{type};
  REQUIRE(s.beginBrowsing(servus::Interface::IF_ALL));
  bool refused = false;
  for(int i = 0; i < 100 && !refused; i++)
    refused = !s.browse(10);
  CHECK(refused);
  for(int i = 0; i < 20; i++)
    CHECK(s.browse(1));
}

TEST_CASE("test_servus_slow_call_blocks_nobody_else", "[zeroconf]")
{
  auto& bus = privateBus();
  Servus slow{type};
  REQUIRE(slow.announce(5998, "slow"));
  Servus browser{type};
  REQUIRE(browser.beginBrowsing(servus::Interface::IF_ALL));

  bus.hold("Reset");
  std::thread setter{[&] { slow.set("a", "b"); }};
  const bool held = eventually([&] { return bus.holding(); });
  browser.browse(0);
  const bool stillHeld = bus.holding();
  bus.release();
  setter.join();
  CHECK(held);
  CHECK(stillHeld);
}
