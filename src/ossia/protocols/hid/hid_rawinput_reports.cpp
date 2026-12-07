#include "hid_rawinput_reports.hpp"

#include <algorithm>

namespace ossia::net::detail
{
namespace
{
using hid::report_field;
using hid::report_type;

constexpr uint32_t usage_x = 0x00010030;
constexpr uint32_t usage_y = 0x00010031;
constexpr uint32_t usage_z = 0x00010032;
constexpr uint32_t usage_wheel = 0x00010038;
constexpr uint32_t usage_ac_pan = 0x000C0238;
constexpr uint32_t usage_no_event = 0x00070000;
constexpr uint32_t usage_rollover = 0x00070001;

constexpr uint16_t page_of(uint32_t usage) noexcept
{
  return uint16_t(usage >> 16);
}

bool is_input(const report_field& f) noexcept
{
  return f.type == report_type::input && !f.is_constant();
}

bool has_usage(const report_field& f, uint32_t usage) noexcept
{
  return std::find(f.usages.begin(), f.usages.end(), usage) != f.usages.end();
}

int32_t find_usage(const report_field& f, uint32_t usage) noexcept
{
  auto it = std::find(f.usages.begin(), f.usages.end(), usage);
  return it == f.usages.end() ? -1 : int32_t(it - f.usages.begin());
}

rawinput_layout::report make_report(const hid::report_descriptor& d, uint8_t id)
{
  rawinput_layout::report r{.id = id, .size = d.report_size(report_type::input, id)};
  for(std::size_t i = 0; i < d.fields.size(); i++)
    if(is_input(d.fields[i]) && d.fields[i].report_id == id)
      r.fields.push_back(i);
  return r;
}

template <typename F>
bool add_first_report(rawinput_layout& l, F&& matches)
{
  for(const auto& f : l.descriptor.fields)
  {
    if(!is_input(f) || std::none_of(f.usages.begin(), f.usages.end(), matches))
      continue;
    if(std::none_of(l.reports.begin(), l.reports.end(), [&](const auto& r) {
         return r.id == f.report_id;
       }))
      l.reports.push_back(make_report(l.descriptor, f.report_id));
    return true;
  }
  return false;
}

bool holds(const rawinput_layout& l, const rawinput_layout::report& r, uint32_t usage)
{
  return std::any_of(r.fields.begin(), r.fields.end(), [&](std::size_t i) {
    return l.descriptor.fields[i].is_variable() && has_usage(l.descriptor.fields[i], usage);
  });
}

int32_t wheel_steps(int32_t& accumulator, int16_t delta) noexcept
{
  accumulator += delta;
  const int32_t steps = accumulator / rawinput_mouse::wheel_delta;
  accumulator -= steps * rawinput_mouse::wheel_delta;
  return steps;
}
}

bool rawinput_layout::choose_keyboard()
{
  numbered = descriptor.uses_report_ids();
  reports.clear();
  return add_first_report(*this, [](uint32_t u) { return page_of(u) == 0x07; });
}

bool rawinput_layout::choose_mouse()
{
  numbered = descriptor.uses_report_ids();
  reports.clear();

  vertical_wheel = 0;
  for(const auto& f : descriptor.fields)
    if(is_input(f) && f.is_variable() && has_usage(f, usage_wheel))
      vertical_wheel = usage_wheel;
  if(vertical_wheel == 0)
    for(const auto& f : descriptor.fields)
      if(is_input(f) && f.is_variable() && f.is_relative() && has_usage(f, usage_z))
        vertical_wheel = usage_z;

  if(!add_first_report(*this, [](uint32_t u) {
       return u == usage_x || u == usage_y || page_of(u) == 0x09;
     }))
    return false;

  for(uint32_t wheel : {vertical_wheel, usage_ac_pan})
  {
    if(wheel == 0 || holds(*this, reports.front(), wheel))
      continue;
    add_first_report(*this, [wheel](uint32_t u) { return u == wheel; });
  }
  return true;
}

std::vector<uint8_t> rawinput_layout::make(const report& rep) const
{
  std::vector<uint8_t> r(rep.size + (numbered ? 1 : 0));
  if(numbered)
    r[0] = rep.id;
  return r;
}

std::span<uint8_t> rawinput_layout::data(std::vector<uint8_t>& r, bool numbered)
{
  return std::span<uint8_t>{r}.subspan(numbered ? 1 : 0);
}

std::vector<uint8_t>
rawinput_keyboard_report(const rawinput_layout& layout, const std::vector<uint32_t>& pressed)
{
  if(layout.reports.empty())
    return {};
  const auto& rep = layout.reports.front();
  auto r = layout.make(rep);
  auto data = rawinput_layout::data(r, layout.numbered);

  std::vector<uint32_t> rest;
  for(uint32_t usage : pressed)
  {
    bool covered = false;
    for(auto idx : rep.fields)
    {
      const auto& f = layout.descriptor.fields[idx];
      if(!f.is_variable())
        continue;
      const auto n = std::min<std::size_t>(f.usages.size(), f.report_count);
      for(std::size_t i = 0; i < n; i++)
      {
        if(f.usages[i] == usage)
        {
          hid::insert_field(f, i, f.report_size == 1 ? 1 : f.logical_maximum, data);
          covered = true;
        }
      }
    }
    if(!covered)
      rest.push_back(usage);
  }

  for(auto idx : rep.fields)
  {
    const auto& f = layout.descriptor.fields[idx];
    if(f.is_variable()
       || std::none_of(f.usages.begin(), f.usages.end(), [](uint32_t u) {
      return page_of(u) == 0x07;
    }))
      continue;

    std::vector<int32_t> values;
    for(uint32_t usage : rest)
      if(auto i = find_usage(f, usage); i >= 0)
        values.push_back(f.logical_minimum + i);

    if(values.size() > f.report_count)
    {
      values.clear();
      if(auto i = find_usage(f, usage_rollover); i >= 0)
        values.assign(f.report_count, f.logical_minimum + i);
    }

    int32_t empty = 0;
    if(auto i = find_usage(f, usage_no_event); i >= 0)
      empty = f.logical_minimum + i;
    else if(f.logical_minimum <= 0)
      empty = f.logical_maximum + 1;

    for(uint32_t i = 0; i < f.report_count; i++)
      hid::insert_field(f, i, i < values.size() ? values[i] : empty, data);
  }
  return r;
}

std::vector<std::vector<uint8_t>> rawinput_mouse_reports(
    const rawinput_layout& layout, rawinput_mouse_state& state, const rawinput_mouse& m)
{
  const uint16_t flags = m.button_flags;
  for(int b = 0; b < 5; b++)
  {
    if(flags & (1u << (2 * b)))
      state.buttons |= 1u << b;
    if(flags & (1u << (2 * b + 1)))
      state.buttons &= ~(1u << b);
  }
  const int32_t wheel
      = (flags & rawinput_mouse::wheel) ? wheel_steps(state.wheel, m.button_data) : 0;
  const int32_t pan
      = (flags & rawinput_mouse::hwheel) ? wheel_steps(state.pan, m.button_data) : 0;

  const bool absolute = m.flags & rawinput_mouse::move_absolute;
  const int32_t motion[2]{m.last_x, m.last_y};
  int64_t delta[2]{};
  for(int a = 0; a < 2; a++)
    delta[a] = absolute ? (state.has_absolute
                               ? int64_t(motion[a]) - state.last_absolute[a]
                               : 0)
                        : motion[a];

  std::vector<std::vector<uint8_t>> res;
  for(std::size_t ri = 0; ri < layout.reports.size(); ri++)
  {
    const auto& rep = layout.reports[ri];
    const bool primary = ri == 0;
    auto r = layout.make(rep);
    auto data = rawinput_layout::data(r, layout.numbered);
    bool moved = false;
    for(auto idx : rep.fields)
    {
      const auto& f = layout.descriptor.fields[idx];
      if(!f.is_variable())
        continue;
      const auto n = std::min<std::size_t>(f.usages.size(), f.report_count);
      for(std::size_t i = 0; i < n; i++)
      {
        const uint32_t usage = f.usages[i];
        int64_t v = 0;
        if(page_of(usage) == 0x09)
        {
          const uint32_t button = usage & 0xFFFF;
          v = button >= 1 && button <= 32 && (state.buttons >> (button - 1)) & 1;
        }
        else if(layout.vertical_wheel != 0 && usage == layout.vertical_wheel)
        {
          v = wheel;
          moved |= wheel != 0;
        }
        else if(usage == usage_ac_pan)
        {
          v = pan;
          moved |= pan != 0;
        }
        else if(primary && (usage == usage_x || usage == usage_y))
        {
          const int a = usage == usage_x ? 0 : 1;
          if(f.is_relative())
          {
            v = delta[a];
          }
          else if(absolute)
          {
            v = f.logical_minimum
                + int64_t(motion[a]) * (int64_t(f.logical_maximum) - f.logical_minimum)
                      / 65535;
          }
          else
          {
            state.position[a] = int32_t(std::clamp<int64_t>(
                int64_t(state.position[a]) + delta[a], f.logical_minimum,
                f.logical_maximum));
            v = state.position[a];
          }
        }
        else
          continue;

        hid::insert_field(
            f, i, int32_t(std::clamp<int64_t>(v, f.logical_minimum, f.logical_maximum)),
            data);
      }
    }
    if(primary || moved)
      res.push_back(std::move(r));
  }

  if(absolute)
  {
    state.last_absolute[0] = motion[0];
    state.last_absolute[1] = motion[1];
    state.has_absolute = true;
  }
  return res;
}
}
