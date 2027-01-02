#pragma once
#include <ossia/network/sockets/encoding.hpp>

#include <cstddef>
#include <string>
#include <string_view>

namespace ossia
{
inline std::string base64_encode(unsigned char const* input, std::size_t len)
{
  std::string ret;
  ret.resize(net::max_encoded_size(net::encoding::base64, len));
  ret.resize(net::detail::base64_encode(
      reinterpret_cast<const char*>(input), len, ret.data()));
  return ret;
}

inline std::string base64_encode(std::string const& input)
{
  return base64_encode(
      reinterpret_cast<const unsigned char*>(input.data()), input.size());
}

//! Decodes up to the first '=' or character outside the alphabet
inline std::string base64_decode(std::string const& input)
{
  std::string_view in{input};
  in = in.substr(
      0, in.find_first_not_of(
             "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"));
  std::string ret;
  ret.resize(net::max_decoded_size(net::encoding::base64, in.size()));
  ret.resize(net::detail::base64_decode(in.data(), in.size(), ret.data()));
  return ret;
}
}
