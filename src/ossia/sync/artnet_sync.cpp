#include "artnet_sync.hpp"

#include <cstring>

namespace ossia::sync
{
namespace
{
constexpr char artnet_id[8] = {'A', 'r', 't', '-', 'N', 'e', 't', 0};
constexpr uint8_t prot_ver_lo = 14;

void write_header(uint8_t* p, uint16_t op) noexcept
{
  std::memcpy(p, artnet_id, 8);
  p[8] = uint8_t(op & 0xFF);
  p[9] = uint8_t(op >> 8);
  p[10] = 0;
  p[11] = prot_ver_lo;
}
}

std::optional<uint16_t> artnet_opcode(std::span<const uint8_t> p) noexcept
{
  if(p.size() < 10 || std::memcmp(p.data(), artnet_id, 8) != 0)
    return std::nullopt;
  return uint16_t(p[8] | (p[9] << 8));
}

std::array<uint8_t, artnet_timecode_size>
encode_artnet_timecode(const smpte_time& t, uint8_t stream_id) noexcept
{
  std::array<uint8_t, artnet_timecode_size> p{};
  write_header(p.data(), artnet_op_timecode);
  p[12] = 0;
  p[13] = stream_id;
  p[14] = uint8_t(t.frames);
  p[15] = uint8_t(t.seconds);
  p[16] = uint8_t(t.minutes);
  p[17] = uint8_t(t.hours);
  p[18] = uint8_t(mtc_rate_code(t.rate).value_or(3));
  return p;
}

std::optional<smpte_time> decode_artnet_timecode(std::span<const uint8_t> p) noexcept
{
  if(p.size() < artnet_timecode_size || artnet_opcode(p) != artnet_op_timecode)
    return std::nullopt;
  smpte_time t;
  t.rate = rate_from_mtc_code(p[18]);
  t.frames = p[14];
  t.seconds = p[15];
  t.minutes = p[16];
  t.hours = p[17];
  if(t.hours > 23 || t.minutes > 59 || t.seconds > 59 || t.frames >= nominal_fps(t.rate))
    return std::nullopt;
  return t;
}

bool encode_artnet_trigger(
    const message& m, std::array<uint8_t, artnet_trigger_size>& p, uint16_t oem) noexcept
{
  p.fill(0);
  write_header(p.data(), artnet_op_trigger);
  p[14] = uint8_t(oem >> 8);
  p[15] = uint8_t(oem & 0xFF);
  if(auto v = std::get_if<msg::key>(&m))
  {
    p[16] = 0;
    p[17] = uint8_t(v->character);
  }
  else if(auto v = std::get_if<msg::macro>(&m))
  {
    p[16] = 1;
    p[17] = uint8_t(v->number);
  }
  else if(auto v = std::get_if<msg::soft_key>(&m))
  {
    p[16] = 2;
    p[17] = uint8_t(v->number);
  }
  else if(auto v = std::get_if<msg::show_load>(&m))
  {
    p[16] = 3;
    p[17] = uint8_t(v->number);
  }
  else
    return false;
  return true;
}

std::optional<artnet_trigger> decode_artnet_trigger(std::span<const uint8_t> p) noexcept
{
  if(p.size() < 18 || artnet_opcode(p) != artnet_op_trigger)
    return std::nullopt;
  return artnet_trigger{uint16_t((p[14] << 8) | p[15]), p[16], p[17]};
}

std::optional<message> trigger_message(const artnet_trigger& t) noexcept
{
  if(t.oem != artnet_oem_generic)
    return std::nullopt;
  switch(t.key)
  {
    case 0:
      return msg::key{char(t.subkey)};
    case 1:
      return msg::macro{t.subkey};
    case 2:
      return msg::soft_key{t.subkey};
    case 3:
      return msg::show_load{t.subkey};
    default:
      return std::nullopt;
  }
}

}
