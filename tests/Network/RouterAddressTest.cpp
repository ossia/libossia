// The addresses ossia.router takes, and what it leaves of them, without Max
#include <router_address.hpp>

#include "include_catch.hpp"

static std::string route(const std::string& router, std::string_view message)
{
  ossia::max_binding::router_address a;
  a.set(router);
  auto rest = a.match(message);
  return rest ? "[" + std::string(*rest) + "]" : "no match";
}

TEST_CASE("an address without wildcard", "[router]")
{
  // The rest comes out without its '/': the default of ossia.router
  CHECK(route("/fruit", "/fruit/apple") == "[apple]");
  CHECK(route("/fruit", "fruit/apple") == "[apple]");
  CHECK(route("fruit", "/fruit/apple/red") == "[apple/red]");
  CHECK(route("/vegetable/potato", "/vegetable/potato") == "[]");

  // Whole levels only
  CHECK(route("/apple", "/apples") == "no match");
  CHECK(route("/apple", "/fruit/apple") == "no match");
  CHECK(route("/sampler", "/sample/start") == "no match");

  CHECK(route("//fruit", "/fruit/apple") == "[apple]");
}

TEST_CASE("the characters of a regular expression are those of the address", "[router]")
{
  CHECK(route("/track.1", "/track.1/play") == "[play]");
  CHECK(route("/track.1", "/trackx1/play") == "no match");
  CHECK(route("/a+b", "/a+b/play") == "[play]");
  CHECK(route("/mix(2)", "/mix(2)/play") == "[play]");
}

TEST_CASE("an address with wildcards", "[router]")
{
  // The help of the object, and unit-test/test-patchers/652-route_wildcard
  CHECK(route("/track.*", "/track.1/play") == "[play]");
  CHECK(route("/track.*", "track.1/play") == "[play]");
  CHECK(route("track.*", "/track.1/play") == "[play]");
  CHECK(route("/track.*", "ztrack.1/play") == "no match");
  CHECK(route("/track.*", "/track.12") == "[]");
  CHECK(route("/track.{1..3}", "/track.2/play") == "[play]");
  CHECK(route("/track.{1..3}", "/track.4/play") == "no match");
  CHECK(route("/track.{1,3}", "/track.3/play") == "[play]");
  CHECK(route("/track.{1,3}", "/track.2/play") == "no match");
  CHECK(route("/t?rack.{1..2}", "/trrack.2/play") == "[play]");
  CHECK(route("/t?rack.{1..2}", "/track.3/play") == "no match");

  // As in the addresses of ossia.remote, "." is any character here
  CHECK(route("/track.*", "/tracks/play") == "[play]");

  // One level at a time
  CHECK(route("/*/gain", "/synth/gain") == "[]");
  CHECK(route("/*/gain", "/synth/osc/gain") == "no match");
}

TEST_CASE("an address not set, or not valid, takes nothing", "[router]")
{
  ossia::max_binding::router_address a;
  CHECK(!a.match("/fruit"));
  CHECK(!a.match(""));

  a.set("/fruit");
  CHECK(a.match("/fruit"));
  CHECK_THROWS(a.set("/track.[1"));
  CHECK(!a.match("/fruit"));
  CHECK(!a.match("/track.1"));

  a.set("/track.*");
  CHECK(a.match("/track.1"));
}
