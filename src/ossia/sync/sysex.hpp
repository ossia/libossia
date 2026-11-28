#pragma once
#include <ossia/sync/messages.hpp>

#include <ossia_export.h>

#include <cstdint>
#include <optional>
#include <span>

namespace ossia::sync
{
//! A system exclusive message built without allocating. MSC caps them at 128.
struct sysex_buffer
{
  uint8_t data[128]{};
  int size{};

  bool push(uint8_t b) noexcept
  {
    if(size >= int(sizeof(data)))
      return false;
    data[size++] = b;
    return true;
  }
  std::span<const uint8_t> span() const noexcept { return {data, std::size_t(size)}; }
};

//! The 5 bytes of the MSC / MMC standard time: hr mn sc fr ff
OSSIA_EXPORT void write_standard_time(sysex_buffer& out, const smpte_time& t) noexcept;
OSSIA_EXPORT std::optional<smpte_time>
read_standard_time(std::span<const uint8_t> five) noexcept;

// MIDI Machine Control, sub-ID 06
//! Decodes every command of an MMC message, in order; false if it is not one.
template <typename F>
bool decode_mmc(std::span<const uint8_t> sysex, F&& on_command);
OSSIA_EXPORT bool
encode_mmc(const message& m, uint8_t device, sysex_buffer& out) noexcept;

// MIDI Show Control, sub-ID 02
struct msc_message
{
  uint8_t device{0x7F};
  uint8_t command_format{0x7F};
  message msg;
};
OSSIA_EXPORT std::optional<msc_message> decode_msc(std::span<const uint8_t> sysex) noexcept;
OSSIA_EXPORT bool encode_msc(const msc_message& m, sysex_buffer& out) noexcept;

//! Decodes one MMC command at the start of cmd; returns the bytes it used, 0 if
//! the command is unknown or truncated.
OSSIA_EXPORT int decode_mmc_command(std::span<const uint8_t> cmd, message& out) noexcept;

template <typename F>
bool decode_mmc(std::span<const uint8_t> m, F&& on_command)
{
  if(m.size() < 6 || m[0] != 0xF0 || m[1] != 0x7F || m[3] != 0x06 || m.back() != 0xF7)
    return false;
  const uint8_t device = m[2];
  auto cmds = m.subspan(4, m.size() - 5);
  while(!cmds.empty())
  {
    message msg;
    const int used = decode_mmc_command(cmds, msg);
    if(used <= 0)
      break;
    on_command(addressed_message{device, msg});
    cmds = cmds.subspan(std::size_t(used));
  }
  return true;
}
}
