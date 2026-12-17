#include <ossia/detail/thread.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <memory>
#include <string>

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
