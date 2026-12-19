#pragma once
#include <cstddef>
#include <ossia/detail/config.hpp>

#include <ossia/detail/flat_map.hpp>

#include <exception>
#include <functional>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(OSSIA_FREESTANDING)
#define OSSIA_THREAD_PTHREAD 1
#include <pthread.h>
#include <sched.h>
#endif

namespace ossia
{
/**
 * A std::thread with a 16 MB stack, like the main thread, instead of the
 * platform default for secondary threads (512 kB on macOS).
 * Windows and WebAssembly use std::thread with its default stack size.
 */
class OSSIA_EXPORT thread
{
public:
  static constexpr std::size_t stack_size = 16 * 1024 * 1024;

#if defined(OSSIA_THREAD_PTHREAD)
  using native_handle_type = pthread_t;
#else
  using native_handle_type = std::thread::native_handle_type;
#endif

  thread() noexcept = default;

  //! As std::thread: f and args are copied (or moved) to the new thread.
  template <typename F, typename... Args>
    requires(!std::is_same_v<std::remove_cvref_t<F>, thread>)
  explicit thread(F&& f, Args&&... args)
  {
    using call_t = std::tuple<std::decay_t<F>, std::decay_t<Args>...>;
    start(
        [](void* p) {
      auto* call = static_cast<call_t*>(p);
      std::apply(
          [](auto& fun, auto&... a) { std::invoke(std::move(fun), std::move(a)...); },
          *call);
      delete call;
    },
        [](void* p) { delete static_cast<call_t*>(p); },
        new call_t(std::forward<F>(f), std::forward<Args>(args)...));
  }

  thread(thread&& other) noexcept;
  thread& operator=(thread&& other) noexcept;
  thread(const thread&) = delete;
  thread& operator=(const thread&) = delete;
  ~thread();

  bool joinable() const noexcept;
  void join();
  void detach();
  native_handle_type native_handle() noexcept;

private:
  //! Runs fun(arg) on the new thread; destroy(arg) if it cannot be created.
  void start(void (*fun)(void*), void (*destroy)(void*), void* arg);

#if defined(OSSIA_THREAD_PTHREAD)
  pthread_t m_handle{};
  bool m_joinable{};
#else
  std::thread m_impl;
#endif
};

//! Requests a real-time policy for the thread. The priority is lowered to
//! what the process may use (RLIMIT_RTPRIO); returns false, and logs why,
//! when the thread keeps its normal priority.
OSSIA_EXPORT
bool set_thread_realtime(std::thread& t, int prio = 95, bool algo_fifo = true);
OSSIA_EXPORT
bool set_thread_realtime(ossia::thread& t, int prio = 95, bool algo_fifo = true);
#if defined(OSSIA_THREAD_PTHREAD)
//! SCHED_FIFO or SCHED_RR. Linux reports a policy set with
//! SCHED_RESET_ON_FORK (rtkit, PipeWire, jack2's fallback) with that flag.
constexpr bool is_realtime_policy(int policy) noexcept
{
#if defined(__linux__)
  policy &= ~0x40000000; // SCHED_RESET_ON_FORK
#endif
  return policy == SCHED_FIFO || policy == SCHED_RR;
}
#endif

//! For threads created by a library, e.g. an audio API's callback thread.
//! A thread that already has a real-time policy keeps it. Audio callbacks
//! pass log = false: logging allocates and locks.
OSSIA_EXPORT
bool set_current_thread_realtime(int prio = 95, bool algo_fifo = true, bool log = true);

//! Allocates and frees one block of each small size (up to 4 KiB), once per
//! thread: an allocator sets up its per-thread state, and its storage for a
//! size, the first time a thread asks for it (microseconds, page faults, and a
//! global lock under contention). For real-time threads only: each warmed
//! thread keeps that storage (a few hundred kB with snmalloc). The audio
//! backends call it where their thread starts, or, when the audio API gives
//! no access to its thread before the first callback, in that callback,
//! which then outputs silence instead of running the engine.
//! Returns true when this call did the work, false when the thread was
//! already warm (or on platforms where it does nothing).
OSSIA_EXPORT
bool warm_up_thread_allocator() noexcept;

//! Keeps the process's memory resident (mlockall), so that a real-time
//! thread never waits for a page to come back from swap. Pages are locked as
//! they are first touched: address space reserved but not used stays free.
//! Needs an unlimited RLIMIT_MEMLOCK, as every later allocation is locked
//! too; returns false, and logs why, when memory is not locked.
OSSIA_EXPORT
bool lock_process_memory(bool lock);

//! Lets the kernel evict this range again: once lock_process_memory() is on,
//! every page read from a mapped file stays in RAM. For data no real-time
//! thread reads, e.g. a waveform cache shown by the GUI.
OSSIA_EXPORT
bool unlock_memory(const void* ptr, std::size_t size);

//! Reads a mapped range in from its file now, so that a real-time thread
//! reading it later does not wait for the disk; with lock_process_memory()
//! on, the pages then stay resident. Blocks until the range is read: call it
//! from a background thread for anything large.
OSSIA_EXPORT
void preload_memory(const void* ptr, std::size_t size);
OSSIA_EXPORT
void set_thread_name(std::thread& t, std::string_view name);
OSSIA_EXPORT
void set_thread_name(ossia::thread& t, std::string_view name);
OSSIA_EXPORT
void set_thread_name(std::string_view name);
OSSIA_EXPORT
void set_thread_pinned(int cpu);

enum class thread_type : unsigned char
{
  Net = 'N',
  Midi = 'M',
  Gpu = 'G',
  GpuTask = 'g',
  Audio = 'A',
  AudioTask = 'a',
  Ui = 'U',
  UiTask = 'u',
  Render = 'R',
  RenderTask = 'r',
};

struct thread_spec
{
  int num_threads{};
  int spin_interval{};
};

using thread_specs = ossia::flat_map<thread_type, thread_spec>;

OSSIA_EXPORT
const thread_specs& get_thread_specs() noexcept;

OSSIA_EXPORT
thread_type get_current_thread_type();

// Schedule e.g. the third net thread on the appropriate CPU
OSSIA_EXPORT
void set_thread_pinned(thread_type kind, int thread_index);

// Allows e.g. Audio and AudioTask
OSSIA_EXPORT
void ensure_current_thread_kind(thread_type kind);

// Request explicitly Audio
OSSIA_EXPORT
void ensure_current_thread(thread_type kind);

#if defined(NDEBUG)
#define OSSIA_ENSURE_CURRENT_THREAD_KIND(a) \
  do                                        \
  {                                         \
  } while(0)
#define OSSIA_ENSURE_CURRENT_THREAD(a) \
  do                                   \
  {                                    \
  } while(0)
#else
#define OSSIA_ENSURE_CURRENT_THREAD_KIND(a) ::ossia::ensure_current_thread_kind(a)
#define OSSIA_ENSURE_CURRENT_THREAD(a) ::ossia::ensure_current_thread(a)
#endif

OSSIA_EXPORT
std::string get_exe_path();

OSSIA_EXPORT
std::string get_exe_folder();

OSSIA_EXPORT
std::string get_module_path();

OSSIA_EXPORT
int get_pid();
}
