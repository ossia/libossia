// libjack asks for a 512 KiB stack for the thread that runs our process
// callback; the thread creator libossia installs gives it the stack of the
// other libossia threads, keeps libjack's scheduling attributes, and warms the
// thread's allocator up before libjack's code runs on it.
#include <ossia/detail/config.hpp>

#include <catch2/catch_test_macros.hpp>

#if defined(OSSIA_ENABLE_JACK) && __has_include(<jack/jack.h>) && !defined(_WIN32)
#include <ossia/audio/jack_protocol.hpp>

#include <pthread.h>
#include <sched.h>
#if defined(__linux__)
#include <sys/mman.h>
#endif

#include <atomic>
#include <chrono>
#include <thread>

namespace
{
constexpr std::size_t libjack_stack = 524288;

std::size_t current_stack_size()
{
#if defined(__linux__)
  std::size_t size{};
  pthread_attr_t attr;
  if(pthread_getattr_np(pthread_self(), &attr) == 0)
  {
    pthread_attr_getstacksize(&attr, &size);
    pthread_attr_destroy(&attr);
  }
  return size;
#elif defined(__APPLE__)
  return pthread_get_stacksize_np(pthread_self());
#else
  return 0;
#endif
}

struct observed
{
  std::size_t stack_size{};
  int policy{-1};
  int priority{-1};
  int detach_state{-1};
  bool was_warm{};
  void* arg{};
  std::atomic_bool done{};
};

void* record(void* p)
{
  auto& o = *static_cast<observed*>(p);
  o.arg = p;
  // False: the creator's entry point has warmed this thread up already.
  o.was_warm = !ossia::warm_up_thread_allocator();
  o.stack_size = current_stack_size();
  sched_param param{};
  pthread_getschedparam(pthread_self(), &o.policy, &param);
  o.priority = param.sched_priority;
#if defined(__linux__)
  pthread_attr_t attr;
  if(pthread_getattr_np(pthread_self(), &attr) == 0)
  {
    pthread_attr_getdetachstate(&attr, &o.detach_state);
    pthread_attr_destroy(&attr);
  }
#endif
  o.done.store(true, std::memory_order_release);
  return p;
}

// What libjack does: jack2's JackPosixThread::StartImp, jack1's
// jack_client_create_thread.
struct libjack_attr
{
  pthread_attr_t attr;
  libjack_attr(int policy, int priority)
  {
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, libjack_stack);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, policy);
    sched_param param{};
    param.sched_priority = priority;
    pthread_attr_setschedparam(&attr, &param);
  }
  ~libjack_attr() { pthread_attr_destroy(&attr); }
};
}

TEST_CASE("libjack's threads get the libossia stack and a warm allocator", "[jack][thread]")
{
  libjack_attr a{SCHED_OTHER, 0};
#if defined(__APPLE__)
  // macOS's SCHED_OTHER has priorities; keep the default one.
  sched_param def{};
  int pol{};
  pthread_getschedparam(pthread_self(), &pol, &def);
  pthread_attr_setschedparam(&a.attr, &def);
#endif

  observed o;
  pthread_t t{};
  REQUIRE(ossia::detail::jack_thread_creator(&t, &a.attr, record, &o) == 0);
  void* ret{};
  pthread_join(t, &ret);

  CHECK(ret == &o);
  CHECK(o.arg == &o);
  CHECK(o.was_warm);
  CHECK(o.policy == SCHED_OTHER);
#if defined(__linux__) || defined(__APPLE__)
  CHECK(o.stack_size >= ossia::thread::stack_size);
#endif
}

// A creator that ignored libjack's attributes would pass the test above, and
// the SCHED_FIFO one below is skipped wherever real-time scheduling is not
// permitted (most CI): check attributes anyone may ask for.
TEST_CASE("libjack's thread attributes are kept", "[jack][thread]")
{
  libjack_attr a{SCHED_OTHER, 0};
#if defined(__linux__)
  // glibc takes only SCHED_OTHER, FIFO and RR in attributes, and SCHED_OTHER
  // has a single priority: observe the detach state instead.
  pthread_attr_setdetachstate(&a.attr, PTHREAD_CREATE_DETACHED);
#elif defined(__APPLE__)
  // Lowering the priority within SCHED_OTHER needs no privilege.
  const int low = sched_get_priority_min(SCHED_OTHER);
  {
    sched_param def{};
    int pol{};
    pthread_getschedparam(pthread_self(), &pol, &def);
    REQUIRE(def.sched_priority != low);
  }
  sched_param param{};
  param.sched_priority = low;
  pthread_attr_setschedparam(&a.attr, &param);
#else
  SKIP("No unprivileged thread attribute to observe here");
#endif

  observed o;
  pthread_t t{};
  REQUIRE(ossia::detail::jack_thread_creator(&t, &a.attr, record, &o) == 0);
#if defined(__linux__)
  for(int i = 0; i < 500 && !o.done.load(std::memory_order_acquire); i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  REQUIRE(o.done.load(std::memory_order_acquire));
  CHECK(o.detach_state == PTHREAD_CREATE_DETACHED);
#elif defined(__APPLE__)
  pthread_join(t, nullptr);
  CHECK(o.policy == SCHED_OTHER);
  CHECK(o.priority == low);
#endif
}

TEST_CASE("libjack's real-time attributes are kept", "[jack][thread]")
{
  libjack_attr a{SCHED_FIFO, sched_get_priority_min(SCHED_FIFO)};

  observed o;
  pthread_t t{};
  const int err = ossia::detail::jack_thread_creator(&t, &a.attr, record, &o);
  if(err != 0)
    SKIP("SCHED_FIFO not permitted here");
  pthread_join(t, nullptr);
  CHECK(o.policy == SCHED_FIFO);
#if defined(__linux__) || defined(__APPLE__)
  CHECK(o.stack_size >= ossia::thread::stack_size);
#endif
}

TEST_CASE("libjack's stack is kept when memory is locked as it is mapped", "[jack][thread]")
{
  libjack_attr a{SCHED_OTHER, 0};
  CHECK(ossia::detail::jack_thread_stack_size(&a.attr) == ossia::thread::stack_size);

#if defined(__linux__)
  // What jack1 does before it creates its threads, without MCL_CURRENT,
  // which the default memlock limit would refuse for the whole test.
  if(mlockall(MCL_FUTURE) != 0)
    SKIP("mlockall not permitted here");
  const auto locked = ossia::detail::jack_thread_stack_size(&a.attr);
  // Locks on fault only: mapping a large stack costs nothing.
  mlockall(MCL_FUTURE | MCL_ONFAULT);
  const auto on_fault = ossia::detail::jack_thread_stack_size(&a.attr);
  munlockall();

  CHECK(locked == libjack_stack);
  CHECK(on_fault == ossia::thread::stack_size);
#endif
}

// Through libjack itself: needs a running server, e.g.
//   jackd -n ossia-test -d dummy &  JACK_DEFAULT_SERVER=ossia-test
TEST_CASE("libjack runs the process callback on a thread from the creator", "[jack][thread]")
{
  struct state
  {
    std::atomic<std::size_t> stack_size{};
    std::atomic_bool was_warm{};
    std::atomic_bool called{};
  } st;

  {
    ossia::jack_client client{"ossia-jack-creator-test"};
    if(!client.client)
      SKIP("No JACK server");

    jack_set_process_callback(
        client,
        [](jack_nframes_t, void* p) -> int {
      auto& st = *static_cast<state*>(p);
      if(!st.called.load(std::memory_order_relaxed))
      {
        st.was_warm = !ossia::warm_up_thread_allocator();
        st.stack_size = current_stack_size();
        st.called.store(true, std::memory_order_release);
      }
      return 0;
    }, &st);
    REQUIRE(jack_activate(client) == 0);
    for(int i = 0; i < 200 && !st.called.load(std::memory_order_acquire); i++)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    jack_deactivate(client);
  }

  REQUIRE(st.called);
  CHECK(st.was_warm);
#if defined(__linux__) || defined(__APPLE__)
  CHECK(st.stack_size >= ossia::thread::stack_size);
#endif
}
#endif
