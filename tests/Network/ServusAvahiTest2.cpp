// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "ServusAvahiTest.hpp"

std::unique_ptr<servus::avahi::Servus> announceElsewhere(int port)
{
  auto service = std::make_unique<servus::avahi::Servus>("_osc._udp");
  service->announce(port, "elsewhere");
  return service;
}

void destroyElsewhere(std::unique_ptr<servus::avahi::Servus> service)
{
  service.reset();
}
