#include "include_catch.hpp"

#include <ossia/network/sockets/websocket_write_queue.hpp>

#include <atomic>
#include <cstdlib>
#include <new>
#include <string>
#include <thread>
#include <vector>

#if defined(__SANITIZE_THREAD__)
#define OSSIA_TEST_COUNTS_ALLOCATIONS 0
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define OSSIA_TEST_COUNTS_ALLOCATIONS 0
#endif
#endif
#if !defined(OSSIA_TEST_COUNTS_ALLOCATIONS)
#define OSSIA_TEST_COUNTS_ALLOCATIONS 1
#endif

namespace
{
std::atomic_bool g_counting{false};
std::atomic_int g_allocations{0};
}

#if OSSIA_TEST_COUNTS_ALLOCATIONS
void* operator new(std::size_t n)
{
  if(g_counting.load(std::memory_order_relaxed))
    g_allocations.fetch_add(1, std::memory_order_relaxed);
  if(void* p = std::malloc(n ? n : 1))
    return p;
  throw std::bad_alloc{};
}
void operator delete(void* p) noexcept
{
  std::free(p);
}
void operator delete(void* p, std::size_t) noexcept
{
  std::free(p);
}
#endif

using ossia::net::detail::ws_frame;
using ossia::net::detail::ws_send_queue;

namespace
{
std::vector<std::string> drain(ws_send_queue& q)
{
  std::vector<std::string> out;
  while(ws_frame* f = q.pop())
  {
    out.push_back(f->data);
    q.recycle(f);
  }
  return out;
}
}

TEST_CASE("ws send queue: frames come out in the order of their push", "[ws][queue]")
{
  ws_send_queue q{4, 64};
  CHECK(q.pop() == nullptr);
  for(int i = 0; i < 10; i++)
    REQUIRE(q.push("h", std::to_string(i)));
  const auto out = drain(q);
  REQUIRE(out.size() == 10);
  for(int i = 0; i < 10; i++)
    CHECK(out[i] == "h" + std::to_string(i));
  CHECK(q.pop() == nullptr);
}

TEST_CASE("ws send queue: a push that ends before another starts comes out first", "[ws][queue]")
{
  ws_send_queue q{16, 1024};
  for(int round = 0; round < 200; round++)
  {
    std::atomic_bool first_done{false};
    std::thread a{[&] {
      q.push("", "a");
      first_done.store(true, std::memory_order_release);
    }};
    std::thread b{[&] {
      while(!first_done.load(std::memory_order_acquire))
        std::this_thread::yield();
      q.push("", "b");
    }};
    a.join();
    b.join();
    CHECK(drain(q) == std::vector<std::string>{"a", "b"});
  }
}

TEST_CASE("ws send queue: concurrent producers lose nothing, each in order", "[ws][queue]")
{
  constexpr int producers = 4;
  constexpr int per_producer = 20000;
  ws_send_queue q{64, producers * per_producer};
  std::atomic_int running{producers};
  std::atomic_int refused{0};
  std::vector<std::thread> threads;
  for(int p = 0; p < producers; p++)
    threads.emplace_back([&, p] {
      for(int i = 0; i < per_producer; i++)
        if(!q.push(std::string(1, char('a' + p)), std::to_string(i)))
          refused++;
      running--;
    });

  std::vector<int> next(producers, 0);
  int total = 0;
  int out_of_order = 0;
  for(;;)
  {
    const bool done = running == 0;
    ws_frame* f = q.pop();
    if(!f)
    {
      if(done)
        break;
      std::this_thread::yield();
      continue;
    }
    const int p = f->data[0] - 'a';
    if(std::stoi(f->data.substr(1)) != next[p])
      out_of_order++;
    next[p]++;
    total++;
    q.recycle(f);
  }
  for(auto& t : threads)
    t.join();
  CHECK(refused == 0);
  CHECK(out_of_order == 0);
  CHECK(total == producers * per_producer);
  CHECK(q.pop() == nullptr);
}

TEST_CASE("ws send queue: holds at most max_frames frames", "[ws][queue]")
{
  ws_send_queue q{2, 3};
  CHECK(q.push("", "1"));
  CHECK(q.push("", "2"));
  CHECK(q.push("", "3"));
  CHECK(!q.push("", "4"));

  ws_frame* f = q.pop();
  REQUIRE(f);
  CHECK(f->data == "1");
  CHECK(!q.push("", "4"));
  q.recycle(f);
  CHECK(q.push("", "4"));
  CHECK(drain(q) == std::vector<std::string>{"2", "3", "4"});
}

TEST_CASE("ws send queue: a push does not allocate once its frames are warm", "[ws][queue]")
{
  if(!OSSIA_TEST_COUNTS_ALLOCATIONS)
    SKIP("the sanitizer runtime provides operator new");
  ws_send_queue q{8, 8};
  const std::string payload(100, 'x');
  for(int i = 0; i < 8; i++)
    q.push("hdr", payload);
  drain(q);

  g_allocations = 0;
  g_counting = true;
  bool pushed = true;
  for(int round = 0; round < 100; round++)
  {
    for(int i = 0; i < 8; i++)
      pushed = q.push("hdr", payload) && pushed;
    while(ws_frame* f = q.pop())
      q.recycle(f);
  }
  g_counting = false;
  CHECK(pushed);
  CHECK(g_allocations == 0);
}

TEST_CASE("ws send queue: drop_all counts the cost of what it drops", "[ws][queue]")
{
  ws_send_queue q{4, 16};
  q.push("hh", "abc");
  q.push("hh", "de");
  CHECK(q.drop_all() == 5 + 2 * ws_send_queue::frame_overhead);
  CHECK(q.pop() == nullptr);
  CHECK(q.push("", "again"));
  CHECK(drain(q) == std::vector<std::string>{"again"});
}

TEST_CASE("ws send queue: a second burst reuses the frames of the first", "[ws][queue]")
{
  ws_send_queue q{16, 4096};
  for(int round = 0; round < 3; round++)
  {
    for(int i = 0; i < 3000; i++)
      REQUIRE(q.push("", std::to_string(i)));
    int n = 0;
    while(ws_frame* f = q.pop())
    {
      CHECK(f->data == std::to_string(n));
      n++;
      q.recycle(f);
    }
    CHECK(n == 3000);
  }
}

TEST_CASE("ws send queue: the frames keep at most max_kept_bytes", "[ws][queue]")
{
  ws_send_queue q{16, 1 << 20};
  for(int i = 0; i < 20000; i++)
    REQUIRE(q.push("", "small"));
  drain(q);

  const std::string large(60000, 'x');
  for(int i = 0; i < 20000; i++)
  {
    REQUIRE(q.push("hh", large));
    ws_frame* f = q.pop();
    REQUIRE(f);
    CHECK(f->data.size() == large.size() + 2);
    q.recycle(f);
  }
  CHECK(q.kept_bytes() <= ws_send_queue::max_kept_bytes);
  CHECK(q.kept_bytes() > 0);
}

TEST_CASE("ws send queue: the frames of a burst are freed once it is sent", "[ws][queue]")
{
  ws_send_queue q{16, 1 << 20};
  for(int i = 0; i < 100000; i++)
    REQUIRE(q.push("", "x"));
  CHECK(q.frames() == 100000);
  CHECK(drain(q).size() == 100000);
  CHECK(q.frames() <= ws_send_queue::keep_frames);

  for(int i = 0; i < 100; i++)
    REQUIRE(q.push("", std::to_string(i)));
  auto out = drain(q);
  REQUIRE(out.size() == 100);
  CHECK(out.back() == "99");
}

TEST_CASE("ws send queue: frames taken, recycled or still waiting are freed at the end", "[ws][queue]")
{
  // Under AddressSanitizer: nothing leaks and nothing is freed twice. The
  // queue owns every frame, including those the consumer still holds.
  for(int waiting : {0, 1, 5, 40})
  {
    ws_send_queue q{4, 1024};
    for(int i = 0; i < 20 + waiting; i++)
      REQUIRE(q.push("", std::to_string(i)));
    std::vector<ossia::net::detail::ws_frame*> held;
    for(int i = 0; i < 20; i++)
    {
      auto* f = q.pop();
      REQUIRE(f);
      if(i % 2 == 0)
        q.recycle(f);
      else
        held.push_back(f);
    }
    CHECK(held.size() == 10);
    CHECK(q.frames() == std::size_t(std::max(4, 20 + waiting)));
  }
}

TEST_CASE("ws send queue: a frame made by a push is reused once recycled", "[ws][queue]")
{
  ws_send_queue q{1, 1024};
  REQUIRE(q.push("", "a"));
  REQUIRE(q.push("", "b"));
  CHECK(q.frames() == 2);
  for(int round = 0; round < 3; round++)
  {
    for(int i = 0; i < 2; i++)
    {
      auto* f = q.pop();
      REQUIRE(f);
      q.recycle(f);
    }
    REQUIRE(q.push("", "c"));
    REQUIRE(q.push("", "d"));
    CHECK(q.frames() == 2);
  }
}
