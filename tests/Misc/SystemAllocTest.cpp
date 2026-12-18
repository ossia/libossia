#include <ossia/detail/system_alloc.hpp>
#include <ossia/detail/thread.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <thread>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define OSSIA_TEST_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) \
    || __has_feature(memory_sanitizer)
#define OSSIA_TEST_SANITIZED 1
#endif
#endif

#if defined(__linux__) && defined(__GLIBC__) && !defined(OSSIA_TEST_SANITIZED)
// Like score with SCORE_ALLOCATOR=snmalloc: this executable has an allocator
// of its own, hidden from the other modules. Everything linked into the
// executable -- this file, and libossia when it is a static library --
// allocates from it; the C library and the other shared libraries do not.
#define OSSIA_TEST_HEAP 1
#include <dlfcn.h>

#include <atomic>

namespace test_heap
{
// Never reused: freeing it is a no-op, calloc memory is zero.
alignas(64) static char arena[64 << 20];
static std::atomic<std::size_t> top{};
static thread_local std::size_t allocations{};

static bool owns(const void* p) noexcept
{
  return p >= arena && p < arena + sizeof(arena);
}

static void* alloc(std::size_t n, std::size_t align) noexcept
{
  if(align < 16)
    align = 16;
  const std::size_t need = n + align + 16;
  const std::size_t off = top.fetch_add(need, std::memory_order_relaxed);
  if(off + need > sizeof(arena))
    return nullptr;
  const auto base = reinterpret_cast<std::uintptr_t>(arena + off + 16);
  const auto p = (base + align - 1) & ~std::uintptr_t(align - 1);
  reinterpret_cast<std::size_t*>(p)[-1] = n;
  ++allocations;
  return reinterpret_cast<void*>(p);
}

static std::size_t size(const void* p) noexcept
{
  return static_cast<const std::size_t*>(p)[-1];
}

// The C library's own, for what this executable is handed by it.
template <typename F>
static F* next(const char* name) noexcept
{
  return reinterpret_cast<F*>(dlsym(RTLD_NEXT, name));
}
}

// Hidden: a visibility attribute would conflict with <stdlib.h>.
__asm__(".hidden malloc\n.hidden calloc\n.hidden free\n.hidden realloc\n"
        ".hidden aligned_alloc\n.hidden memalign\n.hidden posix_memalign\n"
        ".hidden valloc\n.hidden malloc_usable_size");
#define OSSIA_TEST_HIDDEN extern "C"
OSSIA_TEST_HIDDEN void* malloc(std::size_t n) noexcept
{
  return test_heap::alloc(n, 16);
}
OSSIA_TEST_HIDDEN void* calloc(std::size_t n, std::size_t s) noexcept
{
  return test_heap::alloc(n * s, 16);
}
OSSIA_TEST_HIDDEN void free(void* p) noexcept
{
  if(p && !test_heap::owns(p))
  {
    static auto* f = test_heap::next<void(void*)>("free");
    f(p);
  }
}
OSSIA_TEST_HIDDEN void* realloc(void* p, std::size_t n) noexcept
{
  if(p && !test_heap::owns(p))
  {
    static auto* f = test_heap::next<void*(void*, std::size_t)>("realloc");
    return f(p, n);
  }
  void* r = test_heap::alloc(n, 16);
  if(r && p)
    std::memcpy(r, p, std::min(n, test_heap::size(p)));
  return r;
}
OSSIA_TEST_HIDDEN void* aligned_alloc(std::size_t a, std::size_t n) noexcept
{
  return test_heap::alloc(n, a);
}
OSSIA_TEST_HIDDEN void* memalign(std::size_t a, std::size_t n) noexcept
{
  return test_heap::alloc(n, a);
}
OSSIA_TEST_HIDDEN int posix_memalign(void** r, std::size_t a, std::size_t n) noexcept
{
  *r = test_heap::alloc(n, a);
  return *r ? 0 : 12;
}
OSSIA_TEST_HIDDEN void* valloc(std::size_t n) noexcept
{
  return test_heap::alloc(n, 4096);
}
OSSIA_TEST_HIDDEN std::size_t malloc_usable_size(void* p) noexcept
{
  if(p && !test_heap::owns(p))
  {
    static auto* f = test_heap::next<std::size_t(void*)>("malloc_usable_size");
    return f(p);
  }
  return p ? test_heap::size(p) : 0;
}

namespace
{
// What a plug-in or a C library gets when it calls malloc / free.
struct c_library
{
  using malloc_fn = void*(std::size_t);
  using free_fn = void(void*);
  malloc_fn* malloc = reinterpret_cast<malloc_fn*>(dlsym(RTLD_DEFAULT, "malloc"));
  free_fn* free = reinterpret_cast<free_fn*>(dlsym(RTLD_DEFAULT, "free"));
};
}
#elif defined(__APPLE__)
#include <malloc/malloc.h>
namespace
{
// Two-level namespace: every image's free() is libSystem's.
struct c_library
{
  void* (*malloc)(std::size_t) = [](std::size_t n) { return std::malloc(n); };
  void (*free)(void*) = [](void* p) { std::free(p); };
};
}
#elif defined(_WIN32)
#include <windows.h>
namespace
{
// Mirrors system_alloc.cpp: the C runtime DLL that release-built DLLs use,
// or this module's own C runtime when it is a debug or static one.
struct c_library
{
  using malloc_fn = void*(std::size_t);
  using free_fn = void(void*);
  malloc_fn* malloc = [](std::size_t n) { return std::malloc(n); };
  free_fn* free = [](void* p) { std::free(p); };
  c_library()
  {
#if (defined(_MSC_VER) && defined(_DLL) && !defined(_DEBUG)) || defined(__MINGW32__)
#if defined(_UCRT) || defined(_MSC_VER)
    HMODULE m = GetModuleHandleW(L"ucrtbase.dll");
#else
    HMODULE m = GetModuleHandleW(L"msvcrt.dll");
#endif
    REQUIRE(m);
    malloc = reinterpret_cast<malloc_fn*>(
        reinterpret_cast<void*>(GetProcAddress(m, "malloc")));
    free = reinterpret_cast<free_fn*>(reinterpret_cast<void*>(GetProcAddress(m, "free")));
    REQUIRE(malloc);
    REQUIRE(free);
#endif
  }
};
}
#else
namespace
{
struct c_library
{
  void* (*malloc)(std::size_t) = [](std::size_t n) { return std::malloc(n); };
  void (*free)(void*) = [](void* p) { std::free(p); };
};
}
#endif

TEST_CASE("system allocator round trip", "[detail]")
{
  auto* p = static_cast<char*>(ossia::system_malloc(100));
  REQUIRE(p);
  std::memset(p, 'a', 100);
  CHECK(ossia::system_usable_size(p) >= 100);
  p = static_cast<char*>(ossia::system_realloc(p, 1 << 20));
  REQUIRE(p);
  CHECK(p[99] == 'a');
  ossia::system_free(p);

  auto* z = static_cast<unsigned char*>(ossia::system_calloc(1000, 4));
  REQUIRE(z);
  bool zero = true;
  for(int i = 0; i < 4000; i++)
    zero = zero && z[i] == 0;
  CHECK(zero);
  ossia::system_free(z);

  char* s = ossia::system_strdup("hello");
  REQUIRE(s);
  CHECK(std::strcmp(s, "hello") == 0);
  ossia::system_free(s);

  CHECK(ossia::system_strdup(nullptr) == nullptr);
  CHECK(ossia::system_usable_size(nullptr) == 0);
  ossia::system_free(nullptr);
  void* r = ossia::system_realloc(nullptr, 10);
  CHECK(r);
  ossia::system_free(r);
}

TEST_CASE("system allocator memory is the C library's", "[detail]")
{
  const c_library c;

  // What a plug-in or a C library would do with it.
  void* p = ossia::system_malloc(64);
  REQUIRE(p);
  char* s = ossia::system_strdup("freed by the C library");
  REQUIRE(s);
#if defined(OSSIA_TEST_HEAP)
  {
    // Otherwise this test proves nothing.
    void* volatile own = std::malloc(16);
    REQUIRE(test_heap::owns(own));
    std::free(own);
  }
  CHECK(!test_heap::owns(p));
  CHECK(!test_heap::owns(s));
#endif
#if defined(__APPLE__)
  void* same_size = c.malloc(64);
  CHECK(malloc_zone_from_ptr(p) == malloc_zone_from_ptr(same_size));
  c.free(same_size);
#endif
  c.free(p);
  c.free(s);

  // And the other way round.
  auto* q = static_cast<char*>(c.malloc(32));
  REQUIRE(q);
  std::memcpy(q, "allocated by the C library", 27);
  CHECK(ossia::system_usable_size(q) >= 32);
  q = static_cast<char*>(ossia::system_realloc(q, 4096));
  REQUIRE(q);
#if defined(OSSIA_TEST_HEAP)
  CHECK(!test_heap::owns(q));
#endif
  CHECK(std::strcmp(q, "allocated by the C library") == 0);
  ossia::system_free(q);
}

#if defined(__APPLE__)
TEST_CASE("system allocator frees and resizes in the zone of the block", "[detail]")
{
  // Like score's zone: registered, not the default one.
  malloc_zone_t* zone = malloc_create_zone(0, 0);
  REQUIRE(zone);
  auto* p = static_cast<char*>(malloc_zone_malloc(zone, 32));
  REQUIRE(p);
  std::memcpy(p, "zone", 5);
  p = static_cast<char*>(ossia::system_realloc(p, 4096));
  REQUIRE(p);
  CHECK(malloc_zone_from_ptr(p) == zone);
  CHECK(std::strcmp(p, "zone") == 0);
  CHECK(ossia::system_usable_size(p) >= 4096);
  ossia::system_free(p);
  malloc_destroy_zone(zone);
}
#endif

TEST_CASE("the allocator warm-up runs once per thread", "[thread]")
{
  bool first{}, second{};
  std::size_t allocations{};
  std::thread{[&] {
#if defined(OSSIA_TEST_HEAP)
    const auto before = test_heap::allocations;
#endif
    first = ossia::warm_up_thread_allocator();
#if defined(OSSIA_TEST_HEAP)
    allocations = test_heap::allocations - before;
#endif
    second = ossia::warm_up_thread_allocator();
  }}.join();

#if defined(__EMSCRIPTEN__)
  CHECK(!first);
#else
  CHECK(first);
#endif
  CHECK(!second);

#if defined(OSSIA_TEST_HEAP)
  // Only seen when libossia is linked into this executable.
  if(allocations == 0)
    SKIP("libossia is a shared library: its malloc is not this executable's");
  CHECK(allocations >= 28);
#endif
}

#if !defined(__EMSCRIPTEN__)
TEST_CASE("libossia's threads are not warmed up unless real-time", "[thread]")
{
  bool warmed_here{};
  ossia::thread t{[&] { warmed_here = ossia::warm_up_thread_allocator(); }};
  t.join();
  // The warm-up keeps memory per thread: ossia::thread leaves it to the
  // audio backends.
  CHECK(warmed_here);
}
#endif
