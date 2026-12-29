// Windows. libossia in a DLL (WinsockDll.cpp) that a host loads, uses and
// unloads, three times. The host has no libossia, and does not start Winsock.
//
// - loading the DLL does not start Winsock, nor blocks
// - its server opens and answers, and still does once the host has started
//   and cleaned up Winsock on its own account
// - unloading it does not block, and leaves Winsock to the rest of the program
#include "WinsockTools.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>

namespace
{
int failures = 0;
void check(bool ok, const char* what)
{
  std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
  std::fflush(stdout);
  failures += !ok;
}
std::atomic<const char*> step{"start"};
}

int main(int argc, char** argv)
{
  if(argc < 3)
    return 2;
  const int classic = std::string{argv[2]} == "classic";
  // A blocked load or unload cannot be left: the program says which, and ends
  std::thread{[] {
    std::this_thread::sleep_for(std::chrono::seconds(60));
    std::printf("BLOCKED: %s\n", step.load());
    std::fflush(stdout);
    std::_Exit(3);
  }}.detach();

  for(int round = 0; round < 3; round++)
  {
    std::printf("round %d\n", round);
    step = "load";
    const HMODULE dll = ::LoadLibraryA(argv[1]);
    if(!dll)
    {
      std::printf("LoadLibrary: %lu\n", ::GetLastError());
      return 1;
    }
    if(round == 0)
      check(!winsock_tools::started(), "Winsock not started by the load");

    const auto open = (int (*)(int))::GetProcAddress(dll, "plugin_open");
    const auto close = (void (*)())::GetProcAddress(dll, "plugin_close");
    if(!open || !close)
      return 1;

    step = "open";
    const int port = open(classic);
    check(port != 0, "the server opens");
    if(port != 0)
    {
      check(winsock_tools::answers(uint16_t(port)), "the server answers");
      WSADATA data;
      ::WSAStartup(MAKEWORD(2, 2), &data);
      ::WSACleanup();
      check(
          winsock_tools::answers(uint16_t(port)),
          "the server answers after the WSACleanup of the host");
      step = "close";
      close();
    }

    step = "unload";
    check(::FreeLibrary(dll) != 0, "the DLL unloads");
    check(::GetModuleHandleA(argv[1]) == nullptr, "the DLL is gone");
    check(winsock_tools::started(), "Winsock still there after the unload");
  }
  std::fflush(stdout);
  return failures == 0 ? 0 : 1;
}
