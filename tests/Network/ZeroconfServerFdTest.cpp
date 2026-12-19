// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "include_catch.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/network/zeroconf/zeroconf.hpp>

#include <filesystem>

#if defined(__linux__)
static int open_descriptors()
{
  int n = 0;
  for([[maybe_unused]] auto& e : std::filesystem::directory_iterator("/proc/self/fd"))
    n++;
  return n;
}

/**
 * A zeroconf server that cannot be set up leaves no descriptor behind.
 *
 * Without an Avahi daemon to talk to, the Avahi backend failed after it had
 * made its poll object, and the two pipes of that poll stayed open: every
 * OSCQuery server leaked them, until the process ran out of descriptors.
 */
TEST_CASE("test_zeroconf_server_leaves_no_descriptor", "[zeroconf]")
{
  for(int i = 0; i < 2; i++)
  {
    try
    {
      ossia::net::make_zeroconf_server("fd", "_oscjson._tcp", "", 5999, 0);
    }
    catch(...)
    {
    }
  }

  const int before = open_descriptors();
  for(int i = 0; i < 50; i++)
  {
    try
    {
      ossia::net::make_zeroconf_server("fd", "_oscjson._tcp", "", 5999, 0);
    }
    catch(...)
    {
    }
  }
  const int after = open_descriptors();
  INFO("descriptors before: " << before << ", after: " << after);
  CHECK(after <= before + 4);
}
#else
TEST_CASE("test_zeroconf_server_leaves_no_descriptor", "[zeroconf]")
{
  SUCCEED();
}
#endif
