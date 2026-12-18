#include "system_alloc.hpp"

#include <cstdlib>
#include <cstring>

#if defined(_WIN32) || (!defined(__APPLE__) && !defined(__EMSCRIPTEN__) && __has_include(<malloc.h>))
#include <malloc.h>
#define OSSIA_SYSTEM_ALLOC_CRT_SIZE 1
#endif

namespace
{
// This module's own C runtime: where nothing more specific is found.
void* crt_malloc(std::size_t n) noexcept
{
  return std::malloc(n);
}
void* crt_calloc(std::size_t n, std::size_t s) noexcept
{
  return std::calloc(n, s);
}
void* crt_realloc(void* p, std::size_t n) noexcept
{
  return std::realloc(p, n);
}
void crt_free(void* p) noexcept
{
  std::free(p);
}
[[maybe_unused]] std::size_t crt_size(void* p) noexcept
{
#if defined(_WIN32)
  return ::_msize(p);
#elif defined(OSSIA_SYSTEM_ALLOC_CRT_SIZE)
  return ::malloc_usable_size(p);
#else
  (void)p;
  return 0;
#endif
}
}

#if defined(__APPLE__)
#include <malloc/malloc.h>

// Two-level namespace: another image's free() is libSystem's, which finds the
// zone of the pointer. Allocate in the default zone; free and resize in the
// zone that owns the block. A pointer no zone owns goes to the default zone,
// which reports it ("pointer being freed was not allocated").
static malloc_zone_t* zone_of(const void* p) noexcept
{
  malloc_zone_t* z = malloc_zone_from_ptr(p);
  return z ? z : malloc_default_zone();
}
static void* sys_malloc(std::size_t n) noexcept
{
  return malloc_zone_malloc(malloc_default_zone(), n);
}
static void* sys_calloc(std::size_t n, std::size_t s) noexcept
{
  return malloc_zone_calloc(malloc_default_zone(), n, s);
}
static void* sys_realloc(void* p, std::size_t n) noexcept
{
  if(!p)
    return sys_malloc(n);
  return malloc_zone_realloc(zone_of(p), p, n);
}
static void sys_free(void* p) noexcept
{
  if(p)
    malloc_zone_free(zone_of(p), p);
}
static std::size_t sys_size(const void* p) noexcept
{
  malloc_zone_t* z = malloc_zone_from_ptr(p);
  return z ? z->size(z, p) : 0;
}

#else
#if defined(_WIN32)
#include <windows.h>
#elif !defined(__EMSCRIPTEN__) && __has_include(<dlfcn.h>)
#define OSSIA_SYSTEM_ALLOC_DLSYM 1
#include <dlfcn.h>
#endif

namespace
{
struct c_heap
{
  void* (*malloc)(std::size_t) = crt_malloc;
  void* (*calloc)(std::size_t, std::size_t) = crt_calloc;
  void* (*realloc)(void*, std::size_t) = crt_realloc;
  void (*free)(void*) = crt_free;
  std::size_t (*size)(void*) = crt_size;

  template <typename F>
  static F* get(void* lib, const char* name) noexcept
  {
#if defined(_WIN32)
    return reinterpret_cast<F*>(
        reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(lib), name)));
#elif defined(OSSIA_SYSTEM_ALLOC_DLSYM)
    return reinterpret_cast<F*>(::dlsym(lib, name));
#else
    return nullptr;
#endif
  }

  c_heap() noexcept
  {
    void* lib{};
#if defined(_WIN32)
    // The C runtime DLL that other release-built DLLs free with. A module
    // built against it imports it, so it is loaded already: no LoadLibrary
    // (this may run under the loader lock). A debug (ucrtbased) or static C
    // runtime has its own heap, which nothing else in the process frees
    // from: it keeps the module's own functions.
#if (defined(_MSC_VER) && defined(_DLL) && !defined(_DEBUG)) || defined(__MINGW32__)
#if defined(_UCRT) || defined(_MSC_VER)
    lib = GetModuleHandleW(L"ucrtbase.dll");
#else
    // MinGW without UCRT: msvcrt.dll, which has a heap of its own.
    lib = GetModuleHandleW(L"msvcrt.dll");
#endif
#endif
    if(!lib)
      return;
    using size_fn = std::size_t(void*);
    auto* f_size = get<size_fn>(lib, "_msize");
#elif defined(OSSIA_SYSTEM_ALLOC_DLSYM)
    // What free() resolves to for every other module: the C library's, or an
    // allocator interposed on it (LD_PRELOAD, sanitizers). Not this image's
    // own malloc when the executable defines one and keeps it hidden.
    lib = RTLD_DEFAULT;
    using size_fn = std::size_t(void*);
    auto* f_size = get<size_fn>(lib, "malloc_usable_size");
#else
    return;
#endif

#if defined(_WIN32) || defined(OSSIA_SYSTEM_ALLOC_DLSYM)
    using malloc_fn = void*(std::size_t);
    using calloc_fn = void*(std::size_t, std::size_t);
    using realloc_fn = void*(void*, std::size_t);
    using free_fn = void(void*);
    auto* f_malloc = get<malloc_fn>(lib, "malloc");
    auto* f_calloc = get<calloc_fn>(lib, "calloc");
    auto* f_realloc = get<realloc_fn>(lib, "realloc");
    auto* f_free = get<free_fn>(lib, "free");
    // All or nothing: never allocate in one heap and free in another.
    if(f_malloc && f_calloc && f_realloc && f_free)
    {
      malloc = f_malloc;
      calloc = f_calloc;
      realloc = f_realloc;
      free = f_free;
      size = f_size ? f_size : [](void*) -> std::size_t { return 0; };
    }
#endif
  }
};

const c_heap& heap() noexcept
{
  static const c_heap h;
  return h;
}
// Looked up when the library is loaded, not on first use, which may be on a
// real-time thread.
[[maybe_unused]] const c_heap& heap_at_load = heap();
}

static void* sys_malloc(std::size_t n) noexcept
{
  return heap().malloc(n);
}
static void* sys_calloc(std::size_t n, std::size_t s) noexcept
{
  return heap().calloc(n, s);
}
static void* sys_realloc(void* p, std::size_t n) noexcept
{
  return heap().realloc(p, n);
}
static void sys_free(void* p) noexcept
{
  heap().free(p);
}
static std::size_t sys_size(const void* p) noexcept
{
  return heap().size(const_cast<void*>(p));
}
#endif

extern "C" {
void* ossia_system_malloc(std::size_t size) noexcept
{
  return sys_malloc(size);
}
void* ossia_system_calloc(std::size_t n, std::size_t size) noexcept
{
  return sys_calloc(n, size);
}
void* ossia_system_realloc(void* p, std::size_t size) noexcept
{
  return sys_realloc(p, size);
}
void ossia_system_free(void* p) noexcept
{
  sys_free(p);
}
char* ossia_system_strdup(const char* s) noexcept
{
  if(!s)
    return nullptr;
  const std::size_t n = std::strlen(s) + 1;
  auto* r = static_cast<char*>(sys_malloc(n));
  return r ? static_cast<char*>(std::memcpy(r, s, n)) : nullptr;
}
std::size_t ossia_system_usable_size(const void* p) noexcept
{
  return p ? sys_size(p) : 0;
}
}
