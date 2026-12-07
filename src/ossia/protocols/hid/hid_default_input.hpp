#pragma once
#include <ossia/protocols/hid/hid_report_descriptor.hpp>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace ossia::net::hid
{
//! The keys of a default keyboard, as usages of the Keyboard/Keypad page:
//! those of a boot keyboard, then the modifiers.
OSSIA_EXPORT
std::vector<uint32_t> standard_keys();

constexpr uint32_t standard_mouse_buttons = 5;

struct key_change
{
  uint32_t usage{};
  bool pressed{};

  bool operator==(const key_change&) const noexcept = default;
};

//! The keys held on several keyboards, as one keyboard: a key is down while
//! any of them holds it.
class OSSIA_EXPORT keyboard_merger
{
public:
  //! `down`: every key the source holds now. Releases first, then presses.
  std::vector<key_change> update(int source, std::vector<uint32_t> down);

  //! Releases what the source held.
  std::vector<key_change> remove(int source);

  bool is_down(uint32_t usage) const noexcept;

private:
  std::map<int, std::vector<uint32_t>> m_sources;
  std::map<uint32_t, int> m_held;
};

//! What one input report of a mouse says.
struct mouse_input
{
  //! Bit i is button i + 1; empty when the report has no buttons.
  std::optional<uint32_t> buttons;
  int32_t x{};
  int32_t y{};
  int32_t wheel{};
  int32_t horizontal_wheel{};
};

//! Reads the buttons and relative axes of a mouse from its input reports.
class OSSIA_EXPORT mouse_reader
{
public:
  mouse_reader() = default;
  explicit mouse_reader(const report_descriptor& d);

  bool empty() const noexcept { return m_axes.empty() && m_buttons.empty(); }

  //! `data` excludes the report id. Empty when the report holds nothing of a mouse.
  std::optional<mouse_input> read(uint8_t report_id, std::span<const uint8_t> data) const;

private:
  struct axis
  {
    const report_field* field{};
    uint32_t index{};
    int32_t mouse_input::* target{};
  };
  struct button
  {
    const report_field* field{};
    uint32_t index{};
    uint32_t bit{};
  };
  std::vector<axis> m_axes;
  std::vector<button> m_buttons;
};

struct mouse_change
{
  //! (button number from 1, held)
  std::vector<std::pair<uint32_t, bool>> buttons;
  int32_t x{};
  int32_t y{};
  int32_t wheel{};
  int32_t horizontal_wheel{};
};

//! Several mice as one: a button is held while any of them holds it, and
//! every motion is added up.
class OSSIA_EXPORT mouse_merger
{
public:
  mouse_change update(int source, const mouse_input& in);

  //! Releases the buttons the source held.
  mouse_change remove(int source);

  uint32_t buttons() const noexcept { return m_buttons; }

private:
  std::vector<std::pair<uint32_t, bool>> set_source(int source, uint32_t buttons);

  std::map<int, uint32_t> m_sources;
  uint32_t m_buttons{};
};
}
