// The OSC message of a value is the same over the WebSocket and over UDP
#include <ossia/detail/config.hpp>

#include <ossia/network/base/node_attributes.hpp>
#include <ossia/network/base/osc_address.hpp>
#include <ossia/network/common/extended_types.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/local/local.hpp>
#include <ossia/network/osc/detail/osc_1_1_extended_policy.hpp>
#include <ossia/network/osc/detail/osc_value_write_visitor.hpp>

#include "include_catch.hpp"

#include <cstring>
#include <string>
#include <vector>

using namespace std::literals;

namespace
{
struct copy_writer
{
  std::string& out;
  void operator()(const char* data, std::size_t size) const { out.assign(data, size); }
};

std::string over_udp(const ossia::net::parameter_base& p, const ossia::value& v)
{
  std::string out;
  ossia::net::osc_value_send_visitor<
      ossia::net::parameter_base, ossia::net::osc_extended_policy, copy_writer>
      vis{p, ossia::net::osc_address(p), {out}};
  v.apply(vis);
  return out;
}

std::string over_websocket(const ossia::net::parameter_base& p, const ossia::value& v)
{
  auto& pool = ossia::buffer_pool::instance();
  auto buf = pool.acquire();
  ossia::net::osc_value_write_visitor<
      ossia::net::parameter_base, ossia::net::osc_extended_policy>
      vis{p, ossia::net::osc_address(p), buf};
  v.apply(vis);
  std::string out(buf.data(), buf.size());
  pool.release(std::move(buf));
  return out;
}
}

namespace
{
// An OSC string with its padding
std::string osc_string(std::string_view s)
{
  std::string out{s};
  out.append(4 - s.size() % 4, '\0');
  return out;
}

std::string be32(uint32_t v)
{
  return {char(v >> 24), char(v >> 16), char(v >> 8), char(v)};
}

std::string be_float(float f)
{
  uint32_t bits;
  std::memcpy(&bits, &f, 4);
  return be32(bits);
}
}

TEST_CASE("osc_value_same_message_over_websocket_and_udp", "[osc]")
{
  ossia::net::generic_device dev{
      std::make_unique<ossia::net::multiplex_protocol>(), "encoding"};
  auto& root = dev.get_root_node();

  struct encoding_case
  {
    const char* name;
    ossia::val_type type;
    std::optional<ossia::extended_type> ext;
    ossia::value value;
    std::string arguments; // type tags and arguments
  };
  const std::string tags_only = ",\0\0\0"s;
  const std::vector<encoding_case> cases{
      {"impulse", ossia::val_type::IMPULSE, {}, ossia::impulse{}, tags_only},
      {"impulse_nil", ossia::val_type::IMPULSE, ossia::nil_type(), ossia::impulse{},
       ",N\0\0"s},
      {"impulse_empty", ossia::val_type::IMPULSE, ossia::empty_type(),
       ossia::impulse{}, tags_only},
      {"impulse_other", ossia::val_type::IMPULSE, ossia::extended_type{"other"},
       ossia::impulse{}, tags_only},
      {"list", ossia::val_type::LIST, {}, std::vector<ossia::value>{1, 2, 255},
       osc_string(",iii") + be32(1) + be32(2) + be32(255)},
      {"float", ossia::val_type::FLOAT, {}, 0.5f, osc_string(",f") + be_float(0.5f)},
      {"int", ossia::val_type::INT, {}, 3, osc_string(",i") + be32(3)},
      {"bool", ossia::val_type::BOOL, {}, true, osc_string(",T")},
      {"string", ossia::val_type::STRING, {}, std::string{"text"},
       osc_string(",s") + osc_string("text")},
      {"vec3f", ossia::val_type::VEC3F, {}, ossia::vec3f{1.f, 2.f, 3.f},
       osc_string(",fff") + be_float(1.f) + be_float(2.f) + be_float(3.f)},
  };

  for(const auto& c : cases)
  {
    INFO(c.name);
    auto& p = *ossia::net::create_node(root, std::string{"/"} + c.name)
                   .create_parameter(c.type);
    if(c.ext)
      ossia::net::set_extended_type(p.get_node(), *c.ext);
    const auto expected = osc_string(std::string{"/"} + c.name) + c.arguments;
    // The buffers of the pool are reused: a byte left from an earlier message
    // must not show
    over_websocket(p, std::string(256, '\xff'));
    CHECK(over_websocket(p, c.value) == expected);
    CHECK(over_udp(p, c.value) == expected);
  }

  // A buffer is written without its size, as an OSC string with the b tag;
  // both writers do the same
  auto& blob = *ossia::net::create_node(root, "/blob")
                    .create_parameter(ossia::val_type::STRING);
  ossia::net::set_extended_type(blob.get_node(), ossia::generic_buffer_type());
  const ossia::value bytes = std::string{"\x01\x02", 2};
  CHECK(over_websocket(blob, bytes) == over_udp(blob, bytes));
}

TEST_CASE("osc_value_u8_blob_keeps_its_integers_over_websocket", "[osc]")
{
  // UDP sends a u8Blob list as a blob, which libossia reads as one string:
  // the WebSocket keeps the integers
  ossia::net::generic_device dev{
      std::make_unique<ossia::net::multiplex_protocol>(), "encoding"};
  auto& p = *ossia::net::create_node(dev.get_root_node(), "/bytes")
                 .create_parameter(ossia::val_type::LIST);
  ossia::net::set_extended_type(p.get_node(), ossia::u8_blob_type());
  const std::vector<ossia::value> bytes{1, 2, 255};
  CHECK(
      over_websocket(p, bytes)
      == osc_string("/bytes") + osc_string(",iii") + be32(1) + be32(2) + be32(255));
}
