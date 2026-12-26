// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/detail/flat_map.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/detail/pod_vector.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/detail/thread.hpp>

#include <boost/predef.h>

#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <system_error>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>

namespace ossia
{
static bool set_thread_realtime(HANDLE hdl)
{
  if(SetThreadPriority(hdl, THREAD_PRIORITY_TIME_CRITICAL))
    return true;
  return SetThreadPriority(hdl, THREAD_PRIORITY_HIGHEST);
}

bool set_thread_realtime(std::thread& t, int prio, bool algo_fifo)
{
  return set_thread_realtime(reinterpret_cast<HANDLE>(t.native_handle()));
}

bool set_current_thread_realtime(int prio, bool algo_fifo, bool log)
{
  return set_thread_realtime(GetCurrentThread());
}

bool lock_process_memory(bool lock)
{
  return false;
}

bool unlock_memory(const void* ptr, std::size_t size)
{
  return false;
}

static void touch_pages(const void* ptr, std::size_t size)
{
  constexpr std::size_t page = 4096;
  auto p = static_cast<const volatile unsigned char*>(ptr);
  for(std::size_t i = 0; i < size; i += page)
    (void)p[i];
}

void preload_memory(const void* ptr, std::size_t size)
{
  if(!ptr || size == 0)
    return;
#if _WIN32_WINNT >= 0x0602
  WIN32_MEMORY_RANGE_ENTRY range{const_cast<void*>(ptr), size};
  if(PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0))
    return;
#endif
  touch_pages(ptr, size);
}

// No allocation: an audio callback names its thread on its first call.
static void set_thread_description(HANDLE hdl, std::string_view name)
{
  if(!hdl)
    return;
  wchar_t wname[64]{};
  name = name.substr(0, std::size(wname) - 1);
  if(!name.empty())
  {
    const int n = MultiByteToWideChar(
        CP_UTF8, 0, name.data(), (int)name.size(), wname, (int)std::size(wname) - 1);
    wname[n > 0 ? n : 0] = 0;
  }
  SetThreadDescription(hdl, wname);
}

void set_thread_name(std::thread& t, std::string_view name)
{
  set_thread_description(reinterpret_cast<HANDLE>(t.native_handle()), name);
}

void set_thread_name(std::string_view name)
{
  set_thread_description(GetCurrentThread(), name);
}
bool set_thread_realtime(ossia::thread& t, int prio, bool algo_fifo)
{
  return set_thread_realtime(reinterpret_cast<HANDLE>(t.native_handle()));
}

void set_thread_name(ossia::thread& t, std::string_view name)
{
  set_thread_description(reinterpret_cast<HANDLE>(t.native_handle()), name);
}

void set_thread_pinned(std::thread& t, int cpu) { }
void set_thread_pinned(int cpu) { }

int get_pid()
{
  return GetCurrentProcessId();
}
}
#else

#include <pthread.h>

// BSD
#if __has_include(<pthread_np.h>)
#include <pthread_np.h>
#endif

#if __has_include(<sys/mman.h>)
#include <sys/mman.h>
#endif
#if __has_include(<sys/resource.h>)
#include <sys/resource.h>
#endif
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
namespace ossia
{
#if !defined(__EMSCRIPTEN__) && !defined(OSSIA_FREESTANDING)              \
    && (BOOST_OS_UNIX || BOOST_OS_LINUX || BOOST_OS_BSD || BOOST_OS_MACOS \
        || BOOST_LIB_C_GNU)
#define OSSIA_PTHREAD_REALTIME 1
static bool set_thread_realtime(pthread_t t, int prio, bool algo_fifo, bool log)
{
  const int policy = algo_fifo ? SCHED_FIFO : SCHED_RR;
#if defined(__linux__) && defined(RLIMIT_RTPRIO)
  // Without CAP_SYS_NICE the kernel refuses any priority above RLIMIT_RTPRIO,
  // and refuses it entirely rather than lowering it: ask for what is allowed.
  const int lo = sched_get_priority_min(policy);
  int hi = sched_get_priority_max(policy);
  if(rlimit rl; getrlimit(RLIMIT_RTPRIO, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY
                && rl.rlim_cur >= (rlim_t)lo && rl.rlim_cur < (rlim_t)hi)
    hi = (int)rl.rlim_cur;
  prio = std::clamp(prio, lo, hi);
#endif
  sched_param sch_params{};
  sch_params.sched_priority = prio;
  if(int err = pthread_setschedparam(t, policy, &sch_params); err != 0)
  {
    static std::atomic_bool warned{};
    if(log && !warned.exchange(true))
      ossia::logger().warn(
          "Could not give threads real-time priority {}: {}. They run at normal "
          "priority, audio may drop out. On Linux, raise the rtprio limit "
          "(/etc/security/limits.d).",
          prio, std::strerror(err));
    return false;
  }
  return true;
}
#endif

bool set_thread_realtime(std::thread& t, int prio, bool algo_fifo)
{
#if OSSIA_PTHREAD_REALTIME
  return set_thread_realtime(t.native_handle(), prio, algo_fifo, true);
#else
  return false;
#endif
}

bool set_current_thread_realtime(int prio, bool algo_fifo, bool log)
{
#if OSSIA_PTHREAD_REALTIME
  // A thread created by an audio server (JACK, PipeWire) already has the
  // priority it chose.
  int policy{};
  sched_param current{};
  if(pthread_getschedparam(pthread_self(), &policy, &current) == 0
     && is_realtime_policy(policy))
    return true;
  return set_thread_realtime(pthread_self(), prio, algo_fifo, log);
#else
  return false;
#endif
}

bool unlock_memory(const void* ptr, std::size_t size)
{
#if defined(__linux__) && defined(MCL_ONFAULT)
  return munlock(ptr, size) == 0;
#else
  return false;
#endif
}

void preload_memory(const void* ptr, std::size_t size)
{
  if(!ptr || size == 0)
    return;
  const auto page = (uintptr_t)sysconf(_SC_PAGESIZE);
#if defined(__linux__)
  // MADV_WILLNEED only reads the readahead window (256 kB here), not the
  // range. MADV_POPULATE_READ (Linux 5.14) faults the whole range in.
#if !defined(MADV_POPULATE_READ)
#define MADV_POPULATE_READ 22
#endif
  // madvise wants a page-aligned start.
  const auto begin = (uintptr_t)ptr & ~(page - 1);
  if(madvise((void*)begin, size + ((uintptr_t)ptr - begin), MADV_POPULATE_READ) == 0)
    return;
  if(errno != EINVAL)
    return;
#endif
  auto p = static_cast<const volatile unsigned char*>(ptr);
  for(std::size_t i = 0; i < size; i += page)
    (void)p[i];
}

bool lock_process_memory(bool lock)
{
#if defined(__linux__) && defined(MCL_ONFAULT)
  if(!lock)
    return munlockall() == 0;

  if(rlimit rl; getrlimit(RLIMIT_MEMLOCK, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY)
  {
    ossia::logger().warn(
        "Memory not locked: the memlock limit is {} kB. Set it to unlimited "
        "(/etc/security/limits.d) to keep audio from waiting on swapped pages.",
        rl.rlim_cur / 1024);
    return false;
  }
  if(mlockall(MCL_CURRENT | MCL_FUTURE | MCL_ONFAULT) != 0)
  {
    ossia::logger().warn("Memory not locked: {}", std::strerror(errno));
    return false;
  }
  return true;
#else
  return false;
#endif
}

void set_thread_name(std::thread& t, std::string_view name)
{
#if BOOST_OS_MACOS
  pthread_setname_np(name.data());
#elif (BOOST_OS_UNIX || BOOST_OS_LINUX || BOOST_OS_BSD || BOOST_LIB_C_GNU) \
    && !defined(__EMSCRIPTEN__) && !defined(OSSIA_FREESTANDING)
  pthread_setname_np(t.native_handle(), name.data());
#endif
}

void set_thread_name(std::string_view name)
{
#if BOOST_OS_MACOS
  pthread_setname_np(name.data());
#elif (BOOST_OS_UNIX || BOOST_OS_LINUX || BOOST_OS_BSD || BOOST_LIB_C_GNU) \
    && !defined(__EMSCRIPTEN__) && !defined(OSSIA_FREESTANDING)
  pthread_setname_np(pthread_self(), name.data());
#endif
}

bool set_thread_realtime(ossia::thread& t, int prio, bool algo_fifo)
{
#if OSSIA_PTHREAD_REALTIME
  return set_thread_realtime(t.native_handle(), prio, algo_fifo, true);
#else
  return false;
#endif
}

void set_thread_name(ossia::thread& t, std::string_view name)
{
#if BOOST_OS_MACOS
  // macOS only names the calling thread.
  pthread_setname_np(name.data());
#elif (BOOST_OS_UNIX || BOOST_OS_LINUX || BOOST_OS_BSD || BOOST_LIB_C_GNU) \
    && !defined(__EMSCRIPTEN__) && !defined(OSSIA_FREESTANDING)
  pthread_setname_np(t.native_handle(), name.data());
#endif
}

void set_thread_pinned(int cpu)
{
#if !defined(__EMSCRIPTEN__) && !defined(OSSIA_FREESTANDING) && (!BOOST_OS_APPLE) \
    && (BOOST_OS_UNIX || BOOST_OS_LINUX || BOOST_OS_BSD || BOOST_LIB_C_GNU)

#if(BOOST_LIB_C_GNU)
  cpu_set_t cpus{};
#else // FreeBSD, NetBSD
  cpuset_t cpus{};
#endif

  CPU_ZERO(&cpus);
  CPU_SET(cpu, &cpus);

  pthread_setaffinity_np(pthread_self(), sizeof(cpus), &cpus);
#endif
}

int get_pid()
{
#if defined(OSSIA_FREESTANDING)
  return 1; // hehe PID 1 is ossia now
#else
  return getpid();
#endif
}

}

#endif

#if defined(__EMSCRIPTEN__) || defined(OSSIA_FREESTANDING)                   \
    || !(                                                                    \
        BOOST_OS_LINUX || BOOST_OS_BSD || BOOST_OS_MACOS || BOOST_OS_WINDOWS \
        || BOOST_OS_CYGWIN)
namespace ossia
{
std::string get_exe_path()
{
  return "";
}
std::string get_exe_folder()
{
  return "";
}
std::string get_module_path()
{
  return "";
}
}
#elif __has_include(<ossia/../../3rdparty/whereami/src/whereami.c>)
#include <ossia/../../3rdparty/whereami/src/whereami.h>

#include <ossia/../../3rdparty/whereami/src/whereami.c>
namespace ossia
{
std::string get_exe_path()
{
  static const std::string path = [] {
    std::string path;
    int length{};
    int dirname_length{};

    length = wai_getExecutablePath(NULL, 0, &dirname_length);
    if(length > 0)
    {
      path.resize(length);
      wai_getExecutablePath(&path[0], length, &dirname_length);
    }

    return path;
  }();
  return path;
}

std::string get_exe_folder()
{
  static const std::string path = []() -> std::string {
    std::string path = get_exe_path();
    auto last_slash =
#if defined(_WIN32)
        path.find_last_of('\\');
#else
        path.find_last_of('/');
#endif
    if(last_slash == std::string::npos)
      return "";

    path = path.substr(0, last_slash);
    return path;
  }();
  return path;
}

std::string get_module_path()
{
  static const std::string path = [] {
    std::string path;
    int length{};
    int dirname_length{};

    length = wai_getModulePath(NULL, 0, &dirname_length);
    if(length > 0)
    {
      path.resize(length);
      wai_getModulePath(&path[0], length, &dirname_length);
    }

    return path;
  }();
  return path;
}
}
#else
namespace ossia
{
std::string get_exe_path()
{
  std::string path;
  return path;
}

std::string get_module_path()
{
  std::string path;
  return path;
}
}
#endif

#include <boost/unordered/concurrent_flat_map.hpp>

namespace ossia
{
struct cpu_pin
{
  uint8_t Net : 1 = 0;       //'N',
  uint8_t Midi : 1 = 0;      //'M',
  uint8_t Gpu : 1 = 0;       //'G',
  uint8_t GpuTask : 1 = 0;   // 'g',
  uint8_t Audio : 1 = 0;     // 'A',
  uint8_t AudioTask : 1 = 0; // = 'a',
  uint8_t Ui : 1 = 0;        // = 'U',
  uint8_t UiTask : 1 = 0;    // = 'u',
  uint8_t Render: 1 = 0;        // = 'R',
  uint8_t RenderTask : 1 = 0;    // = 'r'
};

static const ossia::small_vector<cpu_pin, 32>& parse_pins()
{
  static const auto p = [] {
    ossia::small_vector<cpu_pin, 32> vec;
    auto pins = getenv("SCORE_THREAD_PINS");
    if(!pins)
      return vec;

    cpu_pin core{};
    for(unsigned char c : std::string_view(pins))
    {
      switch(c)
      {
        case ',':
        case ';':
          vec.push_back(core);
          core = {};
          break;
        case 'N':
          core.Net = 1;
          break;
        case 'M':
          core.Midi = 1;
          break;
        case 'G':
          core.Gpu = 1;
          break;
        case 'g':
          core.GpuTask = 1;
          break;
        case 'A':
          core.Audio = 1;
          break;
        case 'a':
          core.AudioTask = 1;
          break;
        case 'U':
          core.Ui = 1;
          break;
        case 'u':
          core.UiTask = 1;
          break;
        case 'R':
          core.Render = 1;
          break;
        case 'r':
          core.RenderTask = 1;
          break;
      }
    }
    vec.push_back(core);

    return vec;
  }();
  return p;
}

static thread_local thread_type g_current_thread_type{255};

thread_type get_current_thread_type()
{
  return g_current_thread_type;
}

boost::unordered::concurrent_flat_map<
    std::thread::id, thread_type, std::hash<std::thread::id>>
    g_thread_types;

void ensure_current_thread(thread_type kind)
{
  assert((unsigned char)g_current_thread_type != 255);
  if((unsigned char)kind != (unsigned char)g_current_thread_type)
  {
    fprintf(
        stderr, "!! Current thread type: %c, requires: %c\n",
        (char)g_current_thread_type, (char)kind);
    //std::terminate();
  }
}

void ensure_current_thread_kind(thread_type kind)
{
  assert((unsigned char)g_current_thread_type != 255);
  if((unsigned char)kind != (unsigned char)g_current_thread_type)
  {
    if((kind == thread_type::Audio || kind == thread_type::AudioTask)
       && (g_current_thread_type == thread_type::Audio
           || g_current_thread_type == thread_type::AudioTask))
      return;
    else if(
        (kind == thread_type::Gpu || kind == thread_type::GpuTask)
        && (g_current_thread_type == thread_type::Gpu
            || g_current_thread_type == thread_type::GpuTask))
      return;
    else if(
        (kind == thread_type::Ui || kind == thread_type::UiTask)
        && (g_current_thread_type == thread_type::Ui
            || g_current_thread_type == thread_type::UiTask))
      return;
    else if(
        (kind == thread_type::Render || kind == thread_type::RenderTask)
        && (g_current_thread_type == thread_type::Render
            || g_current_thread_type == thread_type::RenderTask))
      return;
    else
    {
      fprintf(
          stderr, "!! Current thread type: %c, requires: %c\n",
          (char)g_current_thread_type, (char)kind);
      //std::terminate();
    }
  }
  return;
}

void set_thread_pinned(thread_type spec, int thread_index)
{
  static const auto& pins = parse_pins();
  // A string such as "N,M,A,Uu,uN,uN,,a"

  g_thread_types.emplace(std::this_thread::get_id(), spec);
  g_current_thread_type = spec;

  int k = 0;
  for(std::size_t c = 0; c < pins.size(); c++)
  {
#define try_pin(F)                                                           \
  if(F)                                                                      \
  {                                                                          \
    if(k == thread_index)                                                    \
    {                                                                        \
      printf("Pinning %c %d on core %d\n", (int)spec, thread_index, (int)c); \
      return set_thread_pinned(c);                                           \
    }                                                                        \
    else                                                                     \
    {                                                                        \
      k++;                                                                   \
    }                                                                        \
  }

    auto& core = pins[c];
    switch((unsigned char)spec)
    {
      case 'N':
        try_pin(core.Net);
        break;
      case 'M':
        try_pin(core.Midi);
        break;
      case 'G':
        try_pin(core.Gpu);
        break;
      case 'g':
        try_pin(core.GpuTask);
        break;
      case 'A':
        try_pin(core.Audio);
        break;
      case 'a':
        try_pin(core.AudioTask);
        break;
      case 'U':
        try_pin(core.Ui);
        break;
      case 'u':
        try_pin(core.UiTask);
        break;
      case 'R':
        try_pin(core.Render);
        break;
      case 'r':
        try_pin(core.RenderTask);
        break;
    }
#undef try_pin
  }
}

const thread_specs& get_thread_specs() noexcept
{
  // Built before the threads of a pool: when one of them registers the
  // destructor of a static while exit() joins it, both wait forever on Windows.
  parse_pins();

  static const thread_specs specs = [] {
    auto pins = getenv("SCORE_THREAD_PINS");

    ossia::flat_map<thread_type, thread_spec> map;
    const auto check = [&map] {
      if(map[thread_type::Net].num_threads == 0)
        map[thread_type::Net].num_threads = 1;
      if(map[thread_type::Midi].num_threads == 0)
        map[thread_type::Midi].num_threads = 1;
      if(map[thread_type::Gpu].num_threads == 0)
        map[thread_type::Gpu].num_threads = 1;

      if(map[thread_type::GpuTask].num_threads == 0)
        map[thread_type::GpuTask].num_threads = 1;

      if(map[thread_type::Audio].num_threads == 0)
        map[thread_type::Audio].num_threads = 1;
      if(map[thread_type::AudioTask].num_threads == 0)
        map[thread_type::AudioTask].num_threads = 1;

      if(map[thread_type::Ui].num_threads == 0)
        map[thread_type::Ui].num_threads = 1;
      if(map[thread_type::UiTask].num_threads == 0)
        map[thread_type::UiTask].num_threads = 1;

      if(map[thread_type::Render].num_threads == 0)
        map[thread_type::Render].num_threads = 1;
      if(map[thread_type::RenderTask].num_threads == 0)
        map[thread_type::RenderTask].num_threads = 1;
    };
    if(!pins)
    {
      check();
      return map;
    }
    auto userspecs = getenv("SCORE_THREAD_SPECS");

    for(unsigned char c : std::string_view(pins))
    {
      switch(c)
      {
        case ',':
        case ';':
          break;
        case 'N':
          map[thread_type::Net].num_threads++;
          break;
        case 'M':
          map[thread_type::Midi].num_threads++;
          break;
        case 'G':
          map[thread_type::Gpu].num_threads++;
          break;
        case 'g':
          map[thread_type::GpuTask].num_threads++;
          break;
        case 'A':
          map[thread_type::Audio].num_threads++;
          break;
        case 'a':
          map[thread_type::AudioTask].num_threads++;
          break;
        case 'U':
          map[thread_type::Ui].num_threads++;
          break;
        case 'u':
          map[thread_type::UiTask].num_threads++;
          break;
        case 'R':
          map[thread_type::Render].num_threads++;
          break;
        case 'r':
          map[thread_type::RenderTask].num_threads++;
          break;
      }
    }

    // A:100,u:1000
    if(userspecs)
    {
      std::optional<thread_type> cur{};
      std::string cur_num;
      for(unsigned char c : std::string_view(userspecs))
      {
        switch(c)
        {
          case ',':
          case ';':
            if(auto i = std::stoi(cur_num); cur && i >= 0 && i < 1000000)
              map[*cur].spin_interval = i;
            cur.reset();
            cur_num.clear();
            break;
          case ':':
            cur_num.clear();
            break;

          case 'N':
            cur = thread_type::Net;
            break;
          case 'M':
            cur = thread_type::Midi;
            break;
          case 'G':
            cur = thread_type::Gpu;
            break;
          case 'g':
            cur = thread_type::GpuTask;
            break;
          case 'A':
            cur = thread_type::Audio;
            break;
          case 'a':
            cur = thread_type::AudioTask;
            break;
          case 'U':
            cur = thread_type::Ui;
            break;
          case 'u':
            cur = thread_type::UiTask;
            break;
          case 'R':
            cur = thread_type::Render;
            break;
          case 'r':
            cur = thread_type::RenderTask;
            break;
          default:
            cur_num += c;
            break;
        }
      }
    }

    check();

    return map;
  }();
  return specs;
}
}

namespace ossia
{
bool warm_up_thread_allocator() noexcept
{
#if defined(__EMSCRIPTEN__) || defined(OSSIA_FREESTANDING)
  return false;
#else
  static thread_local bool done = false;
  if(done)
    return false;
  done = true;

  // The small size classes of the common allocators. Each one warmed keeps
  // a slab or a run of pages resident for the thread: up to 4 KiB that is
  // about 430 kB per thread with snmalloc as score configures it (2.4 MB up
  // to 64 KiB), 40 kB with glibc. Larger blocks are rare on a real-time
  // thread and are not worth keeping around for every one.
  static constexpr std::size_t sizes[]
      = {16,  32,  48,  64,  80,   96,   112,  128,  160,  192,  224,  256,  320,  384,
         448, 512, 640, 768, 896, 1024, 1280, 1536, 1792, 2048, 2560, 3072, 3584, 4096};
  // volatile: a malloc / free pair whose result is unused may be elided.
  void* volatile blocks[std::size(sizes)];
  for(std::size_t i = 0; i < std::size(sizes); i++)
    blocks[i] = std::malloc(sizes[i]);
  for(std::size_t i = 0; i < std::size(sizes); i++)
    std::free(blocks[i]);
  return true;
#endif
}

#if defined(OSSIA_THREAD_PTHREAD)
namespace
{
struct thread_start
{
  void (*fun)(void*);
  void* arg;
};

void* thread_entry(void* p)
{
  const thread_start s = *static_cast<thread_start*>(p);
  delete static_cast<thread_start*>(p);
  s.fun(s.arg);
  return nullptr;
}
}

void thread::start(void (*fun)(void*), void (*destroy)(void*), void* arg)
{
  std::size_t size = stack_size;
#if defined(PTHREAD_STACK_MIN)
  if(size < std::size_t(PTHREAD_STACK_MIN))
    size = PTHREAD_STACK_MIN;
#endif

  pthread_attr_t attr;
  pthread_attr_init(&attr);
  const bool sized = pthread_attr_setstacksize(&attr, size) == 0;

  auto* s = new thread_start{fun, arg};
  int err = pthread_create(&m_handle, sized ? &attr : nullptr, thread_entry, s);
  // If that stack size is refused, fall back to the default one.
  if(err != 0 && sized)
    err = pthread_create(&m_handle, nullptr, thread_entry, s);
  pthread_attr_destroy(&attr);

  if(err != 0)
  {
    delete s;
    destroy(arg);
    throw std::system_error(err, std::generic_category(), "ossia::thread");
  }
  m_joinable = true;
}

thread::thread(thread&& other) noexcept
    : m_handle{other.m_handle}
    , m_joinable{std::exchange(other.m_joinable, false)}
{
}

thread& thread::operator=(thread&& other) noexcept
{
  if(m_joinable)
    std::terminate();
  m_handle = other.m_handle;
  m_joinable = std::exchange(other.m_joinable, false);
  return *this;
}

thread::~thread()
{
  if(m_joinable)
    std::terminate();
}

bool thread::joinable() const noexcept
{
  return m_joinable;
}

void thread::join()
{
  if(!m_joinable)
    throw std::system_error(std::make_error_code(std::errc::invalid_argument));
  if(int err = pthread_join(m_handle, nullptr))
    throw std::system_error(err, std::generic_category());
  m_joinable = false;
}

void thread::detach()
{
  if(!m_joinable)
    throw std::system_error(std::make_error_code(std::errc::invalid_argument));
  if(int err = pthread_detach(m_handle))
    throw std::system_error(err, std::generic_category());
  m_joinable = false;
}

thread::native_handle_type thread::native_handle() noexcept
{
  return m_handle;
}
#else
void thread::start(void (*fun)(void*), void (*destroy)(void*), void* arg)
{
  try
  {
    m_impl = std::thread{[fun, arg] { fun(arg); }};
  }
  catch(...)
  {
    destroy(arg);
    throw;
  }
}

thread::thread(thread&& other) noexcept = default;
thread& thread::operator=(thread&& other) noexcept = default;
thread::~thread() = default;

bool thread::joinable() const noexcept
{
  return m_impl.joinable();
}

void thread::join()
{
  m_impl.join();
}

void thread::detach()
{
  m_impl.detach();
}

thread::native_handle_type thread::native_handle() noexcept
{
  return m_impl.native_handle();
}
#endif
}
