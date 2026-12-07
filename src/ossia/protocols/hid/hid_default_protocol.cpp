#include "hid_default_protocol.hpp"

#include <ossia/network/base/device.hpp>
#include <ossia/network/base/node.hpp>
#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/base/parameter.hpp>
#include <ossia/network/value/value.hpp>

#include <algorithm>
#include <stdexcept>

namespace ossia::net
{
namespace
{
constexpr uint32_t mouse_axes[4]{0x00010030, 0x00010031, 0x00010038, 0x000C0238};

std::string key_name(uint32_t usage)
{
  auto name = hid::usage_name(usage);
  constexpr std::string_view prefix = "key/";
  if(name.starts_with(prefix))
    name.erase(0, prefix.size());
  return name;
}

bool contains(const std::vector<std::string>& v, const std::string& s)
{
  return std::find(v.begin(), v.end(), s) != v.end();
}
}

hid_default_protocol::hid_default_protocol(
    ossia::net::network_context_ptr ctx, hid_default_kind kind)
    : protocol_base{flags{}}
    , m_ctx{std::move(ctx)}
    , m_kind{kind}
{
}

hid_default_protocol::~hid_default_protocol()
{
  {
    std::lock_guard lock{m_mutex};
    m_device = nullptr;
  }
  stop();
}

void hid_default_protocol::stop()
{
  close(std::move(m_sources));
  m_sources.clear();
  m_connected = false;
}

bool hid_default_protocol::connected() const noexcept
{
  return m_connected;
}

void hid_default_protocol::set_device(ossia::net::device_base& dev)
{
  auto& root = dev.get_root_node();
  auto make = [&](const std::string& address, val_type t) {
    auto p = create_node(root, address).create_parameter(t);
    p->set_access(access_mode::GET);
    return p;
  };

  {
    std::lock_guard lock{m_mutex};
    if(m_kind == hid_default_kind::keyboard)
    {
      for(auto usage : hid::standard_keys())
        m_keys[usage] = make("input/" + hid::usage_name(usage), val_type::BOOL);
      m_key_pressed = make("input/key_pressed", val_type::STRING);
      m_key_released = make("input/key_released", val_type::STRING);
    }
    else
    {
      for(uint32_t n = 1; n <= hid::standard_mouse_buttons; n++)
        m_buttons.push_back(make("input/" + hid::usage_name(0x00090000 | n), val_type::BOOL));
      for(int i = 0; i < 4; i++)
        m_axes[i] = make("input/" + hid::usage_name(mouse_axes[i]), val_type::INT);
    }
    m_device = &dev;
  }

  for(auto& s : m_sources)
    start(*s);
}

void hid_default_protocol::rescan()
{
  rescan(hid_enumerate_collections());
}

void hid_default_protocol::rescan(std::span<const hid_device_info> collections)
{
  const auto wanted = hid_default_sources(m_kind, collections);
  auto listed = [&](const std::string& path) {
    return std::any_of(wanted.begin(), wanted.end(), [&](const hid_device_info& d) {
      return d.path == path;
    });
  };

  std::vector<std::unique_ptr<source>> gone;
  for(auto it = m_sources.begin(); it != m_sources.end();)
  {
    auto& s = **it;
    if(s.hid && (s.failed || !listed(s.path)))
    {
      gone.push_back(std::move(*it));
      it = m_sources.erase(it);
    }
    else
    {
      ++it;
    }
  }
  close(std::move(gone));

  std::erase_if(m_failed, [&](const std::string& p) { return !listed(p); });
  if(!listed(m_error_path))
  {
    m_error.clear();
    m_error_path.clear();
  }

  for(const auto& d : wanted)
  {
    if(contains(m_failed, d.path))
      continue;
    if(std::any_of(m_sources.begin(), m_sources.end(), [&](const auto& s) {
         return s->path == d.path;
       }))
      continue;
    open_source(d);
  }
}

std::unique_ptr<hid_default_protocol::source>
hid_default_protocol::make_source(hid::report_descriptor descriptor)
{
  auto s = std::make_unique<source>();
  s->id = m_next_id++;
  s->descriptor = std::move(descriptor);
  s->keys = hid::key_tracker{s->descriptor};
  s->mouse = hid::mouse_reader{s->descriptor};
  return s;
}

void hid_default_protocol::open_source(const hid_device_info& info)
{
  auto dev = std::make_unique<hid_device>();
  try
  {
    dev->open(
        {.path = info.path, .usage_page = info.usage_page, .usage = info.usage});
  }
  catch(const std::exception& e)
  {
    m_failed.push_back(info.path);
    m_error = e.what();
    m_error_path = info.path;
    return;
  }

  auto s = make_source(
      hid::parse_report_descriptor(hid_read_report_descriptor(dev->info().path)));
  const bool readable
      = m_kind == hid_default_kind::keyboard ? !s->keys.empty() : !s->mouse.empty();
  if(!readable)
  {
    m_failed.push_back(info.path);
    return;
  }

  s->path = info.path;
  s->hid = std::move(dev);
  if(m_device)
    start(*s);
  m_sources.push_back(std::move(s));
}

void hid_default_protocol::start(source& s)
{
  if(!s.hid)
    return;
  s.hid->start(
      [this, &s](std::span<const uint8_t> report) { on_input(s, report); },
      [&s](std::string_view) { s.failed = true; });
}

void hid_default_protocol::close(std::vector<std::unique_ptr<source>> gone)
{
  for(auto& s : gone)
    if(s->hid)
      s->hid->close();

  std::lock_guard lock{m_mutex};
  for(auto& s : gone)
  {
    if(m_kind == hid_default_kind::keyboard)
      emit_keys(m_keyboard.remove(s->id));
    else
      emit_mouse(m_mouse.remove(s->id));
  }
}

int hid_default_protocol::add_source(hid::report_descriptor descriptor)
{
  auto s = make_source(std::move(descriptor));
  const int id = s->id;
  m_sources.push_back(std::move(s));
  return id;
}

void hid_default_protocol::remove_source(int id)
{
  auto it = std::find_if(m_sources.begin(), m_sources.end(), [id](const auto& s) {
    return s->id == id;
  });
  if(it == m_sources.end())
    return;
  std::vector<std::unique_ptr<source>> gone;
  gone.push_back(std::move(*it));
  m_sources.erase(it);
  close(std::move(gone));
}

void hid_default_protocol::receive(int id, std::span<const uint8_t> report)
{
  auto it = std::find_if(m_sources.begin(), m_sources.end(), [id](const auto& s) {
    return s->id == id;
  });
  if(it != m_sources.end())
    on_input(**it, report);
}

std::size_t hid_default_protocol::source_count() const
{
  return m_sources.size();
}

std::string hid_default_protocol::last_error() const
{
  return m_error;
}

std::string hid_default_protocol::last_error_path() const
{
  return m_error_path;
}

void hid_default_protocol::on_input(source& s, std::span<const uint8_t> report)
{
  uint8_t id = 0;
  auto data = report;
  if(s.descriptor.uses_report_ids())
  {
    if(report.empty())
      return;
    id = report[0];
    data = report.subspan(1);
  }

  std::lock_guard lock{m_mutex};
  if(m_kind == hid_default_kind::keyboard)
  {
    if(s.keys.empty())
      return;
    s.keys.update(id, data);
    emit_keys(m_keyboard.update(s.id, s.keys.pressed()));
  }
  else
  {
    if(auto in = s.mouse.read(id, data))
      emit_mouse(m_mouse.update(s.id, *in));
  }
}

void hid_default_protocol::emit(ossia::net::parameter_base* p, ossia::value v)
{
  if(!p || !m_device)
    return;
  p->set_value(std::move(v));
  m_device->on_message(*p);
}

void hid_default_protocol::emit_keys(const std::vector<hid::key_change>& changes)
{
  for(const auto& c : changes)
  {
    if(auto it = m_keys.find(c.usage); it != m_keys.end())
      emit(it->second, c.pressed);
    emit(c.pressed ? m_key_pressed : m_key_released, key_name(c.usage));
  }
}

void hid_default_protocol::emit_mouse(const hid::mouse_change& c)
{
  for(auto [n, held] : c.buttons)
    if(n >= 1 && n <= m_buttons.size())
      emit(m_buttons[n - 1], held);

  const int32_t values[4]{c.x, c.y, c.wheel, c.horizontal_wheel};
  for(int i = 0; i < 4; i++)
  {
    if(values[i] == 0 && m_last_axes[i] == 0)
      continue;
    m_last_axes[i] = values[i];
    emit(m_axes[i], values[i]);
  }
}

bool hid_default_protocol::pull(ossia::net::parameter_base&)
{
  return false;
}

bool hid_default_protocol::push(const ossia::net::parameter_base&, const ossia::value&)
{
  return false;
}

bool hid_default_protocol::push_raw(const ossia::net::full_parameter_data&)
{
  return false;
}

bool hid_default_protocol::observe(ossia::net::parameter_base&, bool)
{
  return false;
}

bool hid_default_protocol::update(ossia::net::node_base&)
{
  return false;
}
}
