#include <ossia/detail/thread.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <memory>
#include <string>
#include <thread>

#if defined(OSSIA_THREAD_PTHREAD)
#include <pthread.h>

static std::size_t current_stack_size()
{
#if defined(__APPLE__)
  return pthread_get_stacksize_np(pthread_self());
#else
  pthread_attr_t attr;
  std::size_t size{};
  if(pthread_getattr_np(pthread_self(), &attr) == 0)
  {
    pthread_attr_getstacksize(&attr, &size);
    pthread_attr_destroy(&attr);
  }
  return size;
#endif
}

TEST_CASE("ossia::thread has a 16 MB stack", "[thread]")
{
  std::size_t size{};
  ossia::thread t{[&] { size = current_stack_size(); }};
  t.join();
  CHECK(size >= ossia::thread::stack_size);
}

TEST_CASE("ossia::thread uses that stack", "[thread]")
{
  // Far past macOS's 512 kB default; touches every page.
  std::atomic_int sum{-1};
  ossia::thread t{[&] {
    volatile char buf[4 * 1024 * 1024];
    for(std::size_t i = 0; i < sizeof(buf); i += 4096)
      buf[i] = char(i >> 12);
    sum = buf[4096 * 3];
  }};
  t.join();
  CHECK(sum == 3);
}

TEST_CASE("a real-time policy is recognised with SCHED_RESET_ON_FORK", "[thread]")
{
  CHECK(ossia::is_realtime_policy(SCHED_FIFO));
  CHECK(ossia::is_realtime_policy(SCHED_RR));
  CHECK(!ossia::is_realtime_policy(SCHED_OTHER));
#if defined(__linux__)
  CHECK(ossia::is_realtime_policy(SCHED_FIFO | 0x40000000));
  CHECK(ossia::is_realtime_policy(SCHED_RR | 0x40000000));
  CHECK(!ossia::is_realtime_policy(SCHED_OTHER | 0x40000000));
#endif
}

#if defined(__linux__)
TEST_CASE("a thread made real-time by rtkit or PipeWire keeps its policy", "[thread]")
{
  // PipeWire and jack2 give their threads SCHED_FIFO | SCHED_RESET_ON_FORK.
  // Without privilege the flag cannot be dropped: asking for plain
  // SCHED_FIFO again would fail.
  constexpr int reset_on_fork = 0x40000000;
  int set_err{-1}, policy{-1}, priority{-1};
  bool kept{};
  std::thread{[&] {
    sched_param p{};
    p.sched_priority = sched_get_priority_min(SCHED_FIFO);
    set_err = pthread_setschedparam(pthread_self(), SCHED_FIFO | reset_on_fork, &p);
    if(set_err != 0)
      return;
    kept = ossia::set_current_thread_realtime(95, true, false);
    sched_param now{};
    pthread_getschedparam(pthread_self(), &policy, &now);
    priority = now.sched_priority;
  }}.join();
  if(set_err != 0)
    SKIP("SCHED_FIFO not permitted here");
  CHECK(kept);
  CHECK(policy == (SCHED_FIFO | reset_on_fork));
  CHECK(priority == sched_get_priority_min(SCHED_FIFO));
}
#endif
#endif

TEST_CASE("ossia::thread moves, joins, detaches like std::thread", "[thread]")
{
  std::atomic_int runs{};
  ossia::thread a{[&] { runs++; }};
  CHECK(a.joinable());
  ossia::thread b = std::move(a);
  CHECK(!a.joinable());
  CHECK(b.joinable());
  b.join();
  CHECK(!b.joinable());

  auto owned = std::make_unique<int>(3);
  ossia::thread c{[p = std::move(owned), &runs] { runs += *p; }};
  c.join();
  CHECK(runs == 4);

  ossia::thread d{[] {}};
  d.detach();
  CHECK(!d.joinable());
}

#if defined(_WIN32)
#include <windows.h>
TEST_CASE("a thread is named without allocating, long names truncated", "[thread]")
{
  std::wstring got_short, got_long;
  std::thread{[&] {
    ossia::set_thread_name("ossia audio 0");
    PWSTR desc{};
    if(SUCCEEDED(GetThreadDescription(GetCurrentThread(), &desc)))
    {
      got_short = desc;
      LocalFree(desc);
    }
    ossia::set_thread_name(std::string(100, 'x'));
    if(SUCCEEDED(GetThreadDescription(GetCurrentThread(), &desc)))
    {
      got_long = desc;
      LocalFree(desc);
    }
  }}.join();
  CHECK(got_short == L"ossia audio 0");
  CHECK(got_long == std::wstring(63, L'x'));
}
#endif
