#pragma once
#include <ossia/detail/config.hpp>
#include <ossia/detail/from_chars.hpp>

#include <optional>
#include <string_view>

namespace ossia
{
// parse_relax:
// "123" => 123
// "123x" => 123
// " 123" => std::nullopt
// "123 " => 123

template <typename T>
static std::optional<T> parse_relax(std::string_view v) noexcept
{
  if(v.empty())
    return std::nullopt;
  T n{};
  const auto end = v.data() + v.size();
  const auto [ptr, ec] = ossia::from_chars(v.data(), end, n);
  return (ec == std::errc{}) ? std::optional<T>{n} : std::nullopt;
}
}
