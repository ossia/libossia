#pragma once
#include <ossia/protocols/hid/hid_report_descriptor.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace ossia::net::detail
{
//! The fields of a Raw Input RAWMOUSE event.
struct rawinput_mouse
{
  static constexpr uint16_t move_absolute = 0x01;
  static constexpr uint16_t wheel = 0x0400;
  static constexpr uint16_t hwheel = 0x0800;
  static constexpr int32_t wheel_delta = 120;

  uint16_t flags{};
  uint16_t button_flags{};
  int16_t button_data{};
  int32_t last_x{};
  int32_t last_y{};
};

struct rawinput_mouse_state
{
  uint32_t buttons{};
  int32_t wheel{};
  int32_t pan{};
  int32_t position[2]{};
  int32_t last_absolute[2]{};
  bool has_absolute{};
};

//! The input reports of a device that Raw Input events are written into.
struct OSSIA_EXPORT rawinput_layout
{
  struct report
  {
    uint8_t id{};
    std::size_t size{};
    std::vector<std::size_t> fields;
  };

  hid::report_descriptor descriptor;
  std::vector<report> reports;
  //! Wheel, or Z when the device has no Wheel: where the vertical wheel goes.
  uint32_t vertical_wheel{};
  bool numbered{};

  //! The report with the keys.
  bool choose_keyboard();

  //! The report with the pointer axes and buttons, then the reports holding
  //! the wheels it lacks.
  bool choose_mouse();

  std::vector<uint8_t> make(const report& r) const;
  static std::span<uint8_t> data(std::vector<uint8_t>& r, bool numbered);
};

OSSIA_EXPORT
std::vector<uint8_t>
rawinput_keyboard_report(const rawinput_layout& layout, const std::vector<uint32_t>& pressed);

//! The reports a mouse event produces: always the first one of the layout,
//! and the others when the event moves a wheel they hold.
OSSIA_EXPORT
std::vector<std::vector<uint8_t>> rawinput_mouse_reports(
    const rawinput_layout& layout, rawinput_mouse_state& state, const rawinput_mouse& m);
}
