#include "hid_device_win_rawinput.hpp"

#include <ossia/detail/fmt.hpp>
#include <ossia/protocols/hid/hid_report_descriptor.hpp>

#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <future>
#include <iterator>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace ossia::net::detail
{
namespace
{
using hid::report_field;
using hid::report_type;

constexpr uint32_t usage_x = 0x00010030;
constexpr uint32_t usage_y = 0x00010031;
constexpr uint32_t usage_wheel = 0x00010038;
constexpr uint32_t usage_ac_pan = 0x000C0238;
constexpr uint32_t usage_no_event = 0x00070000;
constexpr uint32_t usage_rollover = 0x00070001;

constexpr uint16_t page_of(uint32_t usage) noexcept
{
  return uint16_t(usage >> 16);
}

// Scan code set 1 to HID keyboard usage (USB HID Usage Tables, chapter 10).
constexpr uint8_t scancode_usages[0x80] = {
    0x00, 0x29, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23, // 00
    0x24, 0x25, 0x26, 0x27, 0x2D, 0x2E, 0x2A, 0x2B, // 08
    0x14, 0x1A, 0x08, 0x15, 0x17, 0x1C, 0x18, 0x0C, // 10
    0x12, 0x13, 0x2F, 0x30, 0x28, 0xE0, 0x04, 0x16, // 18
    0x07, 0x09, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F, 0x33, // 20
    0x34, 0x35, 0xE1, 0x31, 0x1D, 0x1B, 0x06, 0x19, // 28
    0x05, 0x11, 0x10, 0x36, 0x37, 0x38, 0xE5, 0x55, // 30
    0xE2, 0x2C, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, // 38
    0x3F, 0x40, 0x41, 0x42, 0x43, 0x53, 0x47, 0x5F, // 40
    0x60, 0x61, 0x56, 0x5C, 0x5D, 0x5E, 0x57, 0x59, // 48
    0x5A, 0x5B, 0x62, 0x63, 0x46, 0x00, 0x64, 0x44, // 50
    0x45, 0x67, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // 58
    0x00, 0x00, 0x00, 0x00, 0x68, 0x69, 0x6A, 0x6B, // 60
    0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x72, 0x00, // 68
    0x88, 0x91, 0x90, 0x87, 0x00, 0x00, 0x73, 0x00, // 70
    0x00, 0x8A, 0x00, 0x8B, 0x00, 0x89, 0x85, 0x00, // 78
};

struct extended_scancode
{
  uint8_t code;
  uint8_t usage;
};

constexpr extended_scancode extended_scancodes[] = {
    {0x1C, 0x58}, {0x1D, 0xE4}, {0x35, 0x54}, {0x37, 0x46}, {0x38, 0xE6},
    {0x46, 0x48}, {0x47, 0x4A}, {0x48, 0x52}, {0x49, 0x4B}, {0x4B, 0x50},
    {0x4D, 0x4F}, {0x4F, 0x4D}, {0x50, 0x51}, {0x51, 0x4E}, {0x52, 0x49},
    {0x53, 0x4C}, {0x5B, 0xE3}, {0x5C, 0xE7}, {0x5D, 0x65}, {0x5E, 0x66},
};

uint32_t keyboard_usage(const RAWKEYBOARD& k) noexcept
{
  if(k.MakeCode == 0xFF || k.VKey == 0xFF)
    return 0;

  unsigned code = k.MakeCode;
  bool e0 = k.Flags & RI_KEY_E0;
  bool e1 = k.Flags & RI_KEY_E1;
  if(code == 0 && k.VKey != 0)
  {
    const UINT sc = ::MapVirtualKeyW(k.VKey, 4 /* MAPVK_VK_TO_VSC_EX */);
    code = sc & 0xFF;
    e0 = (sc >> 8) == 0xE0;
    e1 = (sc >> 8) == 0xE1;
  }

  if(e1)
    return code == 0x1D ? 0x00070048 : 0;
  if(e0)
  {
    for(auto [sc, usage] : extended_scancodes)
      if(sc == code)
        return 0x00070000 | usage;
    return 0;
  }
  if(code < std::size(scancode_usages) && scancode_usages[code] != 0)
    return 0x00070000 | scancode_usages[code];
  return 0;
}

int32_t find_usage(const report_field& f, uint32_t usage) noexcept
{
  auto it = std::find(f.usages.begin(), f.usages.end(), usage);
  return it == f.usages.end() ? -1 : int32_t(it - f.usages.begin());
}

struct report_layout
{
  hid::report_descriptor descriptor;
  std::vector<std::size_t> fields;
  uint8_t id{};
  std::size_t size{};
  bool numbered{};

  template <typename F>
  bool choose(F&& matches)
  {
    numbered = descriptor.uses_report_ids();
    for(const auto& f : descriptor.fields)
    {
      if(f.type != report_type::input || f.is_constant()
         || std::none_of(f.usages.begin(), f.usages.end(), matches))
        continue;
      id = f.report_id;
      size = descriptor.report_size(report_type::input, id);
      for(std::size_t i = 0; i < descriptor.fields.size(); i++)
      {
        const auto& g = descriptor.fields[i];
        if(g.type == report_type::input && g.report_id == id && !g.is_constant())
          fields.push_back(i);
      }
      return true;
    }
    return false;
  }

  std::vector<uint8_t> make() const
  {
    std::vector<uint8_t> r(size + (numbered ? 1 : 0));
    if(numbered)
      r[0] = id;
    return r;
  }

  static std::span<uint8_t> data(std::vector<uint8_t>& r, bool numbered)
  {
    return std::span<uint8_t>{r}.subspan(numbered ? 1 : 0);
  }
};

std::vector<uint8_t>
keyboard_report(const report_layout& layout, const std::vector<uint32_t>& pressed)
{
  auto r = layout.make();
  auto data = report_layout::data(r, layout.numbered);

  std::vector<uint32_t> rest;
  for(uint32_t usage : pressed)
  {
    bool covered = false;
    for(auto idx : layout.fields)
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

  for(auto idx : layout.fields)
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

struct mouse_state
{
  uint32_t buttons{};
  int32_t wheel{};
  int32_t pan{};
  int32_t position[2]{};
  LONG last_absolute[2]{};
  bool has_absolute{};
};

int32_t wheel_steps(int32_t& accumulator, SHORT delta) noexcept
{
  accumulator += delta;
  const int32_t steps = accumulator / WHEEL_DELTA;
  accumulator -= steps * WHEEL_DELTA;
  return steps;
}

std::vector<uint8_t>
mouse_report(const report_layout& layout, mouse_state& state, const RAWMOUSE& m)
{
  const USHORT flags = m.usButtonFlags;
  for(int b = 0; b < 5; b++)
  {
    if(flags & (1u << (2 * b)))
      state.buttons |= 1u << b;
    if(flags & (1u << (2 * b + 1)))
      state.buttons &= ~(1u << b);
  }
  const int32_t wheel
      = (flags & RI_MOUSE_WHEEL) ? wheel_steps(state.wheel, SHORT(m.usButtonData)) : 0;
  const int32_t pan
      = (flags & RI_MOUSE_HWHEEL) ? wheel_steps(state.pan, SHORT(m.usButtonData)) : 0;

  const bool absolute = m.usFlags & MOUSE_MOVE_ABSOLUTE;
  const LONG motion[2]{m.lLastX, m.lLastY};
  LONG delta[2]{};
  for(int a = 0; a < 2; a++)
    delta[a] = absolute ? (state.has_absolute ? motion[a] - state.last_absolute[a] : 0)
                        : motion[a];

  auto r = layout.make();
  auto data = report_layout::data(r, layout.numbered);
  for(auto idx : layout.fields)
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
      else if(usage == usage_x || usage == usage_y)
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
      else if(usage == usage_wheel)
        v = wheel;
      else if(usage == usage_ac_pan)
        v = pan;
      else
        continue;

      hid::insert_field(
          f, i, int32_t(std::clamp<int64_t>(v, f.logical_minimum, f.logical_maximum)),
          data);
    }
  }

  if(absolute)
  {
    state.last_absolute[0] = motion[0];
    state.last_absolute[1] = motion[1];
    state.has_absolute = true;
  }
  return r;
}

struct subscriber
{
  HANDLE device{};
  DWORD type{};
  USHORT usage_page{};
  USHORT usage{};
  report_layout layout;
  bool has_layout{};

  std::vector<uint32_t> pressed;
  mouse_state mouse;

  hid_device::input_callback on_input;
  hid_device::error_callback on_error;
  std::mutex mutex;
  std::atomic_bool active{false};
  bool removed{};

  void handle(const RAWINPUT& ri)
  {
    if(ri.header.dwType != type)
      return;
    switch(ri.header.dwType)
    {
      case RIM_TYPEKEYBOARD: {
        if(!has_layout)
          return;
        const uint32_t usage = keyboard_usage(ri.data.keyboard);
        if(usage == 0)
          return;
        auto it = std::find(pressed.begin(), pressed.end(), usage);
        if(ri.data.keyboard.Flags & RI_KEY_BREAK)
        {
          if(it == pressed.end())
            return;
          pressed.erase(it);
        }
        else
        {
          if(it != pressed.end())
            return;
          pressed.push_back(usage);
        }
        on_input(keyboard_report(layout, pressed));
        break;
      }
      case RIM_TYPEMOUSE: {
        if(!has_layout)
          return;
        on_input(mouse_report(layout, mouse, ri.data.mouse));
        break;
      }
      case RIM_TYPEHID: {
        const auto& h = ri.data.hid;
        const bool numbered = layout.descriptor.uses_report_ids();
        for(DWORD i = 0; i < h.dwCount; i++)
        {
          std::span<const uint8_t> report{h.bRawData + i * h.dwSizeHid, h.dwSizeHid};
          if(!numbered && !report.empty() && report[0] == 0)
            report = report.subspan(1);
          on_input(report);
        }
        break;
      }
    }
  }
};

std::wstring to_wide(std::string_view s)
{
  const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring res(std::max(n, 0), L'\0');
  if(n > 0)
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), res.data(), n);
  return res;
}

std::wstring device_instance(std::wstring_view path)
{
  if(path.size() >= 4 && (path.starts_with(L"\\\\?\\") || path.starts_with(L"\\??\\")))
    path.remove_prefix(4);
  if(auto pos = path.rfind(L"#{"); pos != std::wstring_view::npos)
    path = path.substr(0, pos);
  std::wstring res{path};
  for(auto& c : res)
    c = std::towlower(c);
  return res;
}

std::wstring rawinput_device_name(HANDLE dev)
{
  UINT len = 0;
  if(::GetRawInputDeviceInfoW(dev, RIDI_DEVICENAME, nullptr, &len) != 0 || len == 0)
    return {};
  std::wstring name(len, L'\0');
  if(::GetRawInputDeviceInfoW(dev, RIDI_DEVICENAME, name.data(), &len) == UINT(-1))
    return {};
  name.resize(std::wcslen(name.c_str()));
  return name;
}

HANDLE find_rawinput_device(std::string_view hid_path, RID_DEVICE_INFO& info)
{
  const auto wanted = device_instance(to_wide(hid_path));
  if(wanted.empty())
    return nullptr;

  UINT count = 0;
  if(::GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) != 0)
    return nullptr;
  std::vector<RAWINPUTDEVICELIST> list(count + 8);
  count = UINT(list.size());
  const UINT n = ::GetRawInputDeviceList(list.data(), &count, sizeof(RAWINPUTDEVICELIST));
  if(n == UINT(-1))
    return nullptr;

  for(UINT i = 0; i < n; i++)
  {
    if(device_instance(rawinput_device_name(list[i].hDevice)) != wanted)
      continue;
    info = {};
    info.cbSize = sizeof(info);
    UINT size = sizeof(info);
    if(::GetRawInputDeviceInfoW(list[i].hDevice, RIDI_DEVICEINFO, &info, &size)
       == UINT(-1))
      continue;
    return list[i].hDevice;
  }
  return nullptr;
}

class rawinput_thread
{
public:
  static rawinput_thread& instance()
  {
    static auto* self = new rawinput_thread;
    return *self;
  }

  void subscribe(const std::shared_ptr<subscriber>& s)
  {
    HWND hwnd = start();
    if(!hwnd)
      throw std::runtime_error("could not create the Raw Input window");

    {
      std::lock_guard lock{m_mutex};
      m_subscribers.push_back(s);
    }
    if(!::SendMessageW(hwnd, update_message, 0, 0))
    {
      {
        std::lock_guard lock{m_mutex};
        std::erase(m_subscribers, s);
      }
      ::SendMessageW(hwnd, update_message, 0, 0);
      throw std::runtime_error(m_error);
    }
  }

  void unsubscribe(const std::shared_ptr<subscriber>& s)
  {
    const bool on_thread = std::this_thread::get_id() == m_thread_id;
    if(on_thread)
    {
      s->active = false;
    }
    else
    {
      std::lock_guard lock{s->mutex};
      s->active = false;
    }

    {
      std::lock_guard lock{m_mutex};
      std::erase(m_subscribers, s);
    }
    if(on_thread)
      update_registrations();
    else
      ::SendMessageW(m_hwnd, update_message, 0, 0);
  }

private:
  static constexpr UINT update_message = WM_APP + 0x4f1;
  static constexpr UINT_PTR refresh_timer = 1;

  HWND start()
  {
    std::lock_guard lock{m_start_mutex};
    if(m_hwnd)
      return m_hwnd;

    std::promise<HWND> created;
    auto future = created.get_future();
    std::thread{[this, &created] { run(created); }}.detach();
    m_hwnd = future.get();
    return m_hwnd;
  }

  void run(std::promise<HWND>& created)
  {
    m_thread_id = std::this_thread::get_id();

    HMODULE module{};
    ::GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&rawinput_thread::window_proc), &module);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &rawinput_thread::window_proc;
    wc.hInstance = module;
    wc.lpszClassName = L"ossia_hid_rawinput";
    ::RegisterClassExW(&wc);

    HWND hwnd = ::CreateWindowExW(
        0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, module, nullptr);
    if(hwnd)
      ::SetTimer(hwnd, refresh_timer, 500, nullptr);
    created.set_value(hwnd);
    if(!hwnd)
      return;

    MSG msg;
    while(::GetMessageW(&msg, nullptr, 0, 0) > 0)
      ::DispatchMessageW(&msg);
  }

  static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
  {
    auto& self = instance();
    switch(msg)
    {
      case WM_INPUT:
        self.on_input(reinterpret_cast<HRAWINPUT>(lp));
        break;
      case WM_INPUT_DEVICE_CHANGE:
        if(wp == GIDC_REMOVAL)
          self.on_removal(reinterpret_cast<HANDLE>(lp));
        return 0;
      case WM_TIMER:
        if(wp == refresh_timer)
          self.update_registrations();
        return 0;
      case update_message:
        return self.update_registrations();
    }
    return ::DefWindowProcW(hwnd, msg, wp, lp);
  }

  std::vector<std::shared_ptr<subscriber>> subscribers_of(HANDLE dev)
  {
    std::vector<std::shared_ptr<subscriber>> res;
    std::lock_guard lock{m_mutex};
    for(auto& s : m_subscribers)
      if(s->device == dev)
        res.push_back(s);
    return res;
  }

  void on_input(HRAWINPUT h)
  {
    UINT size = 0;
    if(::GetRawInputData(h, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0)
      return;
    m_buffer.resize(size / sizeof(uint64_t) + 1);
    if(::GetRawInputData(h, RID_INPUT, m_buffer.data(), &size, sizeof(RAWINPUTHEADER))
       == UINT(-1))
      return;

    const auto& ri = *reinterpret_cast<const RAWINPUT*>(m_buffer.data());
    for(auto& s : subscribers_of(ri.header.hDevice))
    {
      std::lock_guard lock{s->mutex};
      if(s->active && !s->removed && s->on_input)
        s->handle(ri);
    }
  }

  void on_removal(HANDLE dev)
  {
    for(auto& s : subscribers_of(dev))
    {
      std::lock_guard lock{s->mutex};
      if(!s->active || s->removed)
        continue;
      s->removed = true;
      if(s->on_error)
        s->on_error("the device was disconnected");
    }
  }

  BOOL update_registrations()
  {
    std::vector<std::pair<USHORT, USHORT>> wanted;
    {
      std::lock_guard lock{m_mutex};
      for(auto& s : m_subscribers)
      {
        std::pair u{s->usage_page, s->usage};
        if(std::find(wanted.begin(), wanted.end(), u) == wanted.end())
          wanted.push_back(u);
      }
    }

    UINT count = 0;
    ::GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE));
    std::vector<RAWINPUTDEVICE> current(count);
    if(count > 0)
    {
      const UINT n
          = ::GetRegisteredRawInputDevices(current.data(), &count, sizeof(RAWINPUTDEVICE));
      current.resize(n == UINT(-1) ? 0 : n);
    }

    BOOL ok = TRUE;
    for(auto [page, usage] : wanted)
    {
      if(std::any_of(current.begin(), current.end(), [&](const RAWINPUTDEVICE& d) {
           return d.usUsagePage == page && d.usUsage == usage;
         }))
        continue;
      RAWINPUTDEVICE d{page, usage, RIDEV_INPUTSINK | RIDEV_DEVNOTIFY, m_hwnd};
      if(!::RegisterRawInputDevices(&d, 1, sizeof(d)))
      {
        ok = FALSE;
        m_error = fmt::format(
            "could not register for Raw Input {:04x}:{:04x} (error {})", page, usage,
            ::GetLastError());
      }
    }

    for(const auto& d : current)
    {
      if(d.hwndTarget != m_hwnd
         || std::find(wanted.begin(), wanted.end(), std::pair{d.usUsagePage, d.usUsage})
                != wanted.end())
        continue;
      RAWINPUTDEVICE r{d.usUsagePage, d.usUsage, RIDEV_REMOVE, nullptr};
      ::RegisterRawInputDevices(&r, 1, sizeof(r));
    }
    return ok;
  }

  std::mutex m_start_mutex;
  std::mutex m_mutex;
  std::vector<std::shared_ptr<subscriber>> m_subscribers;
  std::atomic<HWND> m_hwnd{};
  std::thread::id m_thread_id;
  std::vector<uint64_t> m_buffer;
  std::string m_error;
};

struct rawinput_reader
{
  std::shared_ptr<subscriber> sub;
  ~rawinput_reader() { rawinput_thread::instance().unsubscribe(sub); }
};
}

std::shared_ptr<void> hid_rawinput_open(const hid_device_info& info)
{
  RID_DEVICE_INFO dev_info{};
  HANDLE dev = find_rawinput_device(info.path, dev_info);
  if(!dev)
    throw std::runtime_error(fmt::format(
        "HID: cannot read {}: Windows does not let applications read it directly and "
        "Raw Input does not list it",
        info.display_name()));

  auto s = std::make_shared<subscriber>();
  s->device = dev;
  s->type = dev_info.dwType;
  switch(dev_info.dwType)
  {
    case RIM_TYPEMOUSE:
      s->usage_page = 0x01;
      s->usage = 0x02;
      break;
    case RIM_TYPEKEYBOARD:
      s->usage_page = 0x01;
      s->usage = 0x06;
      break;
    default:
      s->usage_page = dev_info.hid.usUsagePage;
      s->usage = dev_info.hid.usUsage;
      break;
  }

  const auto raw = hid_read_report_descriptor(info.path);
  s->layout.descriptor = hid::parse_report_descriptor(raw);
  switch(dev_info.dwType)
  {
    case RIM_TYPEKEYBOARD:
      s->has_layout = s->layout.choose([](uint32_t u) { return page_of(u) == 0x07; });
      break;
    case RIM_TYPEMOUSE:
      s->has_layout = s->layout.choose([](uint32_t u) {
        return u == usage_x || u == usage_y || page_of(u) == 0x09;
      });
      break;
  }

  try
  {
    rawinput_thread::instance().subscribe(s);
  }
  catch(const std::exception& e)
  {
    throw std::runtime_error(
        fmt::format("HID: cannot read {}: {}", info.display_name(), e.what()));
  }

  auto reader = std::make_shared<rawinput_reader>();
  reader->sub = std::move(s);
  return reader;
}

void hid_rawinput_start(
    const std::shared_ptr<void>& reader, hid_device::input_callback on_input,
    hid_device::error_callback on_error)
{
  auto& s = *static_cast<rawinput_reader*>(reader.get())->sub;
  std::lock_guard lock{s.mutex};
  s.on_input = std::move(on_input);
  s.on_error = std::move(on_error);
  s.active = true;
}
}
