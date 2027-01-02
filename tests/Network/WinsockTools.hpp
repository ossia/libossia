#pragma once
// Windows. What the tests of Winsock's start look at, without starting it.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <string>

#pragma comment(lib, "ws2_32.lib")

namespace winsock_tools
{
// Below the ports the system gives, another one for each process
inline uint16_t some_port()
{
  return uint16_t(20000 + ::GetCurrentProcessId() % 20000);
}

inline bool started()
{
  const SOCKET s = ::socket(AF_INET, SOCK_STREAM, 0);
  if(s == INVALID_SOCKET)
    return ::WSAGetLastError() != WSANOTINITIALISED;
  ::closesocket(s);
  return true;
}

// Whether the OSCQuery server at this port of the loopback gives the value of /p
inline bool answers(uint16_t port)
{
  const SOCKET s = ::socket(AF_INET, SOCK_STREAM, 0);
  if(s == INVALID_SOCKET)
  {
    std::printf("no socket: %d\n", ::WSAGetLastError());
    return false;
  }
  const DWORD ms = 5000;
  ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&ms, sizeof(ms));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  std::string reply;
  if(::connect(s, (sockaddr*)&a, sizeof(a)) == 0)
  {
    const std::string get = "GET /p?VALUE HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(port)
                            + "\r\nConnection: close\r\n\r\n";
    ::send(s, get.data(), int(get.size()), 0);
    char buf[4096];
    for(int n; (n = ::recv(s, buf, sizeof(buf), 0)) > 0;)
      reply.append(buf, std::size_t(n));
  }
  ::closesocket(s);
  const bool ok = reply.find("0.5") != std::string::npos;
  if(!ok)
    std::printf("port %d: \"%s\"\n", int(port), reply.c_str());
  return ok;
}
}
