#include "include_catch.hpp"

#include <ossia/detail/call_gate.hpp>

#include <atomic>
#include <chrono>
#include <thread>

using namespace std::chrono_literals;

TEST_CASE("call_gate: no call enters once it is closed", "[call_gate]")
{
  ossia::call_gate g;
  {
    ossia::call_gate::scope s{g};
    CHECK(bool(s));
    CHECK(!g.idle());
  }
  CHECK(g.idle());
  CHECK(g.close());
  CHECK(!g.close());
  CHECK(g.closed());
  ossia::call_gate::scope s{g};
  CHECK(!s);
  CHECK(g.idle());
}

TEST_CASE("call_gate: wait() returns once a call on another thread leaves", "[call_gate]")
{
  ossia::call_gate g;
  std::atomic_bool inside{false};
  std::atomic_bool left{false};
  std::thread t{[&] {
    ossia::call_gate::scope s{g};
    inside = true;
    std::this_thread::sleep_for(200ms);
    left = true;
  }};
  while(!inside)
    std::this_thread::yield();
  g.close();
  CHECK(g.wait());
  CHECK(left);
  t.join();
}

TEST_CASE("call_gate: wait() does not wait for the calls of its own thread", "[call_gate]")
{
  ossia::call_gate g;
  ossia::call_gate other;
  ossia::call_gate::scope outer{g};
  ossia::call_gate::scope nested{other};
  ossia::call_gate::scope inner{g};
  g.close();
  CHECK(g.wait(100ms));
  CHECK(!g.idle());
}

TEST_CASE("call_gate: wait() gives up at its timeout", "[call_gate]")
{
  ossia::call_gate g;
  std::atomic_bool inside{false};
  std::atomic_bool release{false};
  std::thread t{[&] {
    ossia::call_gate::scope s{g};
    inside = true;
    while(!release)
      std::this_thread::sleep_for(1ms);
  }};
  while(!inside)
    std::this_thread::yield();
  g.close();
  CHECK(!g.wait(50ms));
  release = true;
  CHECK(g.wait());
  t.join();
}

TEST_CASE("call_gate: a call and a close from many threads", "[call_gate]")
{
  for(int round = 0; round < 50; round++)
  {
    ossia::call_gate g;
    std::atomic_int entered{0};
    std::atomic_int running_after_close{0};
    std::atomic_bool closed_and_waited{false};
    std::thread threads[4];
    for(auto& t : threads)
      t = std::thread{[&] {
        for(int i = 0; i < 1'000'000; i++)
        {
          ossia::call_gate::scope s{g};
          if(!s)
            break;
          entered++;
          if(closed_and_waited)
            running_after_close++;
          std::this_thread::yield();
          if(closed_and_waited)
            running_after_close++;
        }
      }};
    while(entered < 40)
      std::this_thread::yield();
    g.close();
    g.wait();
    closed_and_waited = true;
    for(auto& t : threads)
      t.join();
    CHECK(running_after_close == 0);
  }
}
