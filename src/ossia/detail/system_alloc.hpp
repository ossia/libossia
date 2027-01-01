#pragma once
#include <ossia/detail/config.hpp>

#include <cstddef>

/**
 * The C library's allocator, whatever allocator the executable links.
 *
 * score built with SCORE_ALLOCATOR=snmalloc defines malloc/free inside the
 * executable, and so does any code linked into it, libossia included. Memory
 * that is handed to code which will free() it with the C library -- a
 * plug-in, a C library, a scripting runtime -- or that such code allocated
 * and expects back, must come from and go to the heap that code's free()
 * uses: these functions. Elsewhere they are plain malloc/free.
 *
 * - ELF platforms: malloc and friends as the dynamic linker resolves them for
 *   every other module (dlsym(RTLD_DEFAULT)): the C library's, or an
 *   allocator interposed on it (LD_PRELOAD, sanitizers);
 * - macOS: the default malloc zone (free/realloc look the zone up);
 * - Windows: the functions of the C runtime DLL release-built DLLs use
 *   (ucrtbase.dll, or msvcrt.dll for MinGW without UCRT); a module built
 *   with a debug or static C runtime keeps its own.
 *
 * The functions are looked up when libossia is loaded. ossia_system_usable_size
 * returns 0 where the C library cannot tell.
 */
extern "C" {
OSSIA_EXPORT void* ossia_system_malloc(std::size_t size) noexcept;
OSSIA_EXPORT void* ossia_system_calloc(std::size_t n, std::size_t size) noexcept;
OSSIA_EXPORT void* ossia_system_realloc(void* p, std::size_t size) noexcept;
OSSIA_EXPORT void ossia_system_free(void* p) noexcept;
OSSIA_EXPORT char* ossia_system_strdup(const char* s) noexcept;
//! Usable size of a block from ossia_system_malloc; 0 for nullptr.
OSSIA_EXPORT std::size_t ossia_system_usable_size(const void* p) noexcept;
}

namespace ossia
{
inline void* system_malloc(std::size_t size) noexcept
{
  return ossia_system_malloc(size);
}
inline void* system_calloc(std::size_t n, std::size_t size) noexcept
{
  return ossia_system_calloc(n, size);
}
inline void* system_realloc(void* p, std::size_t size) noexcept
{
  return ossia_system_realloc(p, size);
}
inline void system_free(void* p) noexcept
{
  ossia_system_free(p);
}
inline char* system_strdup(const char* s) noexcept
{
  return ossia_system_strdup(s);
}
inline std::size_t system_usable_size(const void* p) noexcept
{
  return ossia_system_usable_size(p);
}
}
