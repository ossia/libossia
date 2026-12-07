#include "hid_default_input.hpp"

#include <algorithm>

namespace ossia::net::hid
{
std::vector<uint32_t> standard_keys()
{
  std::vector<uint32_t> res;
  for(uint32_t id = 0x04; id <= 0x65; id++)
    res.push_back(0x00070000 | id);
  for(uint32_t id = 0xE0; id <= 0xE7; id++)
    res.push_back(0x00070000 | id);
  return res;
}

std::vector<key_change> keyboard_merger::update(int source, std::vector<uint32_t> down)
{
  std::vector<key_change> res;
  auto& held = m_sources[source];
  for(auto u : held)
  {
    if(std::find(down.begin(), down.end(), u) != down.end())
      continue;
    if(--m_held[u] == 0)
    {
      m_held.erase(u);
      res.push_back({u, false});
    }
  }
  for(auto u : down)
  {
    if(std::find(held.begin(), held.end(), u) != held.end())
      continue;
    if(++m_held[u] == 1)
      res.push_back({u, true});
  }
  held = std::move(down);
  return res;
}

std::vector<key_change> keyboard_merger::remove(int source)
{
  auto res = update(source, {});
  m_sources.erase(source);
  return res;
}

bool keyboard_merger::is_down(uint32_t usage) const noexcept
{
  return m_held.contains(usage);
}

namespace
{
bool in_mouse_collection(const report_field& f)
{
  return f.collections.empty() || f.collections.front() == 0x00010001
         || f.collections.front() == 0x00010002;
}
}

mouse_reader::mouse_reader(const report_descriptor& d)
{
  bool has_wheel = false;
  for(const auto& f : d.fields)
    if(f.type == report_type::input && !f.is_constant() && f.is_variable())
      for(uint32_t i = 0; i < f.report_count; i++)
        has_wheel |= f.usage_for(i) == 0x00010038;

  for(const auto& f : d.fields)
  {
    if(f.type != report_type::input || f.is_constant() || !f.is_variable()
       || !in_mouse_collection(f))
      continue;

    for(uint32_t i = 0; i < f.report_count; i++)
    {
      const uint32_t usage = f.usage_for(i);
      if((usage >> 16) == 0x09)
      {
        const uint32_t n = usage & 0xFFFF;
        if(n >= 1 && n <= 32)
          m_buttons.push_back({&f, i, n - 1});
        continue;
      }

      if(!f.is_relative())
        continue;
      int32_t mouse_input::* target{};
      switch(usage)
      {
        case 0x00010030:
          target = &mouse_input::x;
          break;
        case 0x00010031:
          target = &mouse_input::y;
          break;
        case 0x00010038:
          target = &mouse_input::wheel;
          break;
        case 0x00010032:
          if(!has_wheel)
            target = &mouse_input::wheel;
          break;
        case 0x000C0238:
          target = &mouse_input::horizontal_wheel;
          break;
      }
      if(target)
        m_axes.push_back({&f, i, target});
    }
  }
}

std::optional<mouse_input>
mouse_reader::read(uint8_t report_id, std::span<const uint8_t> data) const
{
  mouse_input res;
  bool any = false;
  for(const auto& b : m_buttons)
  {
    if(b.field->report_id != report_id)
      continue;
    any = true;
    if(!res.buttons)
      res.buttons = 0;
    if(extract_field(*b.field, b.index, data) != 0)
      *res.buttons |= 1u << b.bit;
  }
  for(const auto& a : m_axes)
  {
    if(a.field->report_id != report_id)
      continue;
    any = true;
    res.*a.target += extract_field(*a.field, a.index, data);
  }
  if(!any)
    return std::nullopt;
  return res;
}

std::vector<std::pair<uint32_t, bool>> mouse_merger::set_source(int source, uint32_t buttons)
{
  m_sources[source] = buttons;
  uint32_t merged = 0;
  for(auto& [id, b] : m_sources)
    merged |= b;

  std::vector<std::pair<uint32_t, bool>> res;
  const uint32_t changed = merged ^ m_buttons;
  for(uint32_t bit = 0; bit < 32; bit++)
    if(changed & (1u << bit))
      res.emplace_back(bit + 1, bool(merged & (1u << bit)));
  m_buttons = merged;
  return res;
}

mouse_change mouse_merger::update(int source, const mouse_input& in)
{
  mouse_change res;
  if(in.buttons)
    res.buttons = set_source(source, *in.buttons);
  res.x = in.x;
  res.y = in.y;
  res.wheel = in.wheel;
  res.horizontal_wheel = in.horizontal_wheel;
  return res;
}

mouse_change mouse_merger::remove(int source)
{
  mouse_change res;
  res.buttons = set_source(source, 0);
  m_sources.erase(source);
  return res;
}
}
