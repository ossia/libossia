#pragma once
#include <ossia/detail/config.hpp>
#include <ossia/detail/thread.hpp>

#include <memory>
#include <thread>

namespace ossia::net
{
struct network_context;
using network_context_ptr = std::shared_ptr<network_context>;

OSSIA_EXPORT
std::shared_ptr<ossia::net::network_context> create_network_context();

OSSIA_EXPORT
void run_network_context(ossia::net::network_context&);

OSSIA_EXPORT
void poll_network_context(ossia::net::network_context&);

OSSIA_EXPORT
ossia::thread run_threaded_network_context(ossia::net::network_context&);

OSSIA_EXPORT
void stop_network_context(ossia::net::network_context&);

//! On Windows, starts Winsock, once per process and per copy of libossia, on
//! the thread of the first call; elsewhere, nothing. libossia calls it where it
//! makes what opens a socket: a program does not have to call WSAStartup.
//!
//! Never at load: in a DLL that would be under the loader lock, where
//! WSAStartup may block the host (see ossia/context.cpp). Never undone: Windows
//! counts the starts and takes everything back at the end of the process, and
//! an unloaded DLL must not call WSACleanup from DllMain.
OSSIA_EXPORT
void start_winsock() noexcept;
}
