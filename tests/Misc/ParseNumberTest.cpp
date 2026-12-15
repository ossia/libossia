#include <ossia/detail/parse_relax.hpp>
#include <ossia/detail/parse_strict.hpp>
#include <ossia/math/safe_math.hpp>

#include "include_catch.hpp"

TEST_CASE("Strict parsing requires a whole number; relaxed parsing accepts a prefix")
{
  CHECK(ossia::parse_strict<float>("57.120003") == 57.120003f);
  CHECK(ossia::parse_strict<double>("-.25e+1") == -2.5);
  CHECK(ossia::parse_relax<double>("-.25e+1ms") == -2.5);
  CHECK(ossia::parse_relax<int>("-42px") == -42);
  CHECK_FALSE(ossia::parse_strict<int>("-42px"));
  CHECK_FALSE(ossia::parse_strict<float>({}));
  CHECK_FALSE(ossia::parse_relax<float>({}));
  for(auto s : {" 1", "+1", "1,5", "1.5 ", "1e", "1e-50", "1e40"})
    CHECK_FALSE(ossia::parse_strict<float>(s));
  for(auto s : {" 1", "+1", "1e-50", "1e40"})
    CHECK_FALSE(ossia::parse_relax<float>(s));
}

TEMPLATE_TEST_CASE(
    "Floating from_chars preserves the destination and stopping pointer on errors",
    "[from_chars]", float, double)
{
  TestType value = 42;
  for(std::string_view s : {"1e999ms", "1e-999ms", "-1e999ms", "-1e-999ms"})
  {
    const auto r = ossia::from_chars(s.data(), s.data() + s.size(), value);
    CHECK(r.ec == std::errc::result_out_of_range);
    CHECK(r.ptr == s.data() + s.size() - 2);
    CHECK(value == 42.);
  }
  constexpr std::string_view bad{"+1"};
  const auto r = ossia::from_chars(bad.data(), bad.data() + bad.size(), value);
  CHECK(r.ec == std::errc::invalid_argument);
  CHECK(r.ptr == bad.data());
  CHECK(value == 42.);
}

TEST_CASE("Special floating values are not silently parsed as zero under fast-math")
{
  const auto nan = ossia::parse_strict<double>("NaN(payload)");
  const auto inf = ossia::parse_strict<double>("-Infinity");
  REQUIRE(nan);
  REQUIRE(inf);
  CHECK(ossia::safe_isnan(*nan));
  CHECK(ossia::safe_isinf(*inf));
}
