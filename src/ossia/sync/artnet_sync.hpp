#pragma once
#include <ossia/sync/messages.hpp>

#include <ossia_export.h>

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace ossia::sync
{
inline constexpr uint16_t artnet_op_timecode = 0x9700;
inline constexpr uint16_t artnet_op_trigger = 0x9900;
inline constexpr std::size_t artnet_timecode_size = 19;
inline constexpr std::size_t artnet_trigger_size = 18 + 512;
inline constexpr uint16_t artnet_oem_generic = 0xFFFF;

//! ArtTimeCode: 24, 25, 29.97 drop-frame and 30 fps only
OSSIA_EXPORT std::array<uint8_t, artnet_timecode_size>
encode_artnet_timecode(const smpte_time& t, uint8_t stream_id = 0) noexcept;
OSSIA_EXPORT std::optional<smpte_time>
decode_artnet_timecode(std::span<const uint8_t> packet) noexcept;

//! ArtTrigger with the generic OEM code: macro, soft key, show, ASCII key
OSSIA_EXPORT bool encode_artnet_trigger(
    const message& m, std::array<uint8_t, artnet_trigger_size>& out,
    uint16_t oem = artnet_oem_generic) noexcept;

struct artnet_trigger
{
  uint16_t oem{};
  uint8_t key{};
  uint8_t subkey{};
};
OSSIA_EXPORT std::optional<artnet_trigger>
decode_artnet_trigger(std::span<const uint8_t> packet) noexcept;

//! The message a generic-OEM trigger stands for; other OEMs' keys are theirs.
OSSIA_EXPORT std::optional<message> trigger_message(const artnet_trigger& t) noexcept;

//! The opcode of an Art-Net packet, if it is one.
OSSIA_EXPORT std::optional<uint16_t> artnet_opcode(std::span<const uint8_t> packet) noexcept;
}
