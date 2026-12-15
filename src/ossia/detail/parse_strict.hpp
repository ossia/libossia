#pragma once
#include <ossia/detail/config.hpp>
#include <ossia/detail/from_chars.hpp>

#include <optional>
#include <string_view>

namespace ossia
{
// parse_strict:
// "123" => 123
// "123x" => nullopt
// " 123" => nullopt
// "123 " => nullopt

template <typename T>
static std::optional<T> parse_strict(std::string_view v) noexcept
{
  if(v.empty())
    return std::nullopt;
  T n{};
  const auto end = v.data() + v.size();
  const auto [ptr, ec] = ossia::from_chars(v.data(), end, n);
  return (ec == std::errc{} && ptr == end) ? std::optional<T>{n} : std::nullopt;
}
}
