#include "hid_device.hpp"

#include <ossia/detail/fmt.hpp>

#include <hidapi.h>
#if defined(__APPLE__)
#include <IOKit/hidsystem/IOHIDLib.h>
#include <hidapi_darwin.h>
#endif
#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "hid_device_win_rawinput.hpp"
#endif

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <stdexcept>

namespace ossia::net
{
namespace
{
bool hid_initialized()
{
  static const bool ok = [] {
    if(::hid_init() != 0)
      return false;
#if defined(__APPLE__)
    hid_darwin_set_open_exclusive(0);
#endif
    return true;
  }();
  return ok;
}

std::string to_utf8(const wchar_t* str)
{
  std::string res;
  if(!str)
    return res;

  auto append = [&res](char32_t c) {
    if(c < 0x80)
    {
      res += char(c);
    }
    else if(c < 0x800)
    {
      res += char(0xC0 | (c >> 6));
      res += char(0x80 | (c & 0x3F));
    }
    else if(c < 0x10000)
    {
      res += char(0xE0 | (c >> 12));
      res += char(0x80 | ((c >> 6) & 0x3F));
      res += char(0x80 | (c & 0x3F));
    }
    else
    {
      res += char(0xF0 | (c >> 18));
      res += char(0x80 | ((c >> 12) & 0x3F));
      res += char(0x80 | ((c >> 6) & 0x3F));
      res += char(0x80 | (c & 0x3F));
    }
  };

  for(; *str; ++str)
  {
    char32_t c = static_cast<char32_t>(*str);
    if constexpr(sizeof(wchar_t) == 2)
    {
      if(c >= 0xD800 && c < 0xDC00 && str[1] >= 0xDC00 && str[1] < 0xE000)
      {
        c = 0x10000 + ((c - 0xD800) << 10) + (static_cast<char32_t>(str[1]) - 0xDC00);
        ++str;
      }
    }
    append(c);
  }
  return res;
}

std::string trimmed(std::string s)
{
  const auto first = s.find_first_not_of(" \t\r\n");
  if(first == std::string::npos)
    return {};
  s.erase(s.find_last_not_of(" \t\r\n") + 1);
  s.erase(0, first);
  return s;
}

hid_device_info to_info(const ::hid_device_info& d)
{
  hid_device_info info;
  info.path = d.path ? d.path : "";
  info.serial = trimmed(to_utf8(d.serial_number));
  info.manufacturer = trimmed(to_utf8(d.manufacturer_string));
  info.product = trimmed(to_utf8(d.product_string));
  info.vendor_id = d.vendor_id;
  info.product_id = d.product_id;
  info.release = d.release_number;
  info.usage_page = d.usage_page;
  info.usage = d.usage;
  info.interface_number = d.interface_number;
  return info;
}

std::string hid_error_string(::hid_device* dev)
{
  const wchar_t* err = ::hid_error(dev);
  auto str = to_utf8(err);
  return str.empty() ? "unknown error" : str;
}

std::vector<hid_device_info> enumerate_collections(uint16_t vendor_id, uint16_t product_id)
{
  std::vector<hid_device_info> res;
  if(!hid_initialized())
    return res;

  auto* list = ::hid_enumerate(vendor_id, product_id);
  for(auto* d = list; d; d = d->next)
    res.push_back(to_info(*d));
  ::hid_free_enumeration(list);
  return res;
}

#if defined(_WIN32)
bool hid_input_readable(const std::string& path)
{
  const int n = ::MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
  if(n <= 0)
    return true;
  std::wstring wpath(n, L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wpath.data(), n);
  HANDLE h = ::CreateFileW(
      wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
      OPEN_EXISTING, 0, nullptr);
  if(h == INVALID_HANDLE_VALUE)
    return ::GetLastError() != ERROR_ACCESS_DENIED;
  ::CloseHandle(h);
  return true;
}
#endif
}

std::string hid_device_info::kind() const
{
  if(usage_page >= 0xFF00)
    return fmt::format("vendor {:04x}", usage_page);

  switch(usage_page)
  {
    case 0x01:
      switch(usage)
      {
        case 0x01:
          return "pointer";
        case 0x02:
          return "mouse";
        case 0x04:
          return "joystick";
        case 0x05:
          return "gamepad";
        case 0x06:
          return "keyboard";
        case 0x07:
          return "keypad";
        case 0x08:
          return "multi-axis controller";
        case 0x80:
          return "system control";
      }
      break;
    case 0x0C:
      if(usage == 0x01)
        return "consumer control";
      break;
    case 0x0D:
      switch(usage)
      {
        case 0x01:
          return "digitizer";
        case 0x02:
          return "pen";
        case 0x04:
          return "touch screen";
        case 0x05:
          return "touch pad";
      }
      break;
    case 0x59:
      if(usage == 0x01)
        return "lamp array";
      break;
    case 0xF1D0:
      return "FIDO";
  }
  return {};
}

std::string hid_device_info::display_name() const
{
  if(product.empty() && vendor_id == 0 && product_id == 0)
    return fmt::format("HID ({})", path);

  std::string name = product.empty() ? fmt::format("{:04x}:{:04x}", vendor_id, product_id)
                                     : product;
  const auto k = kind();
  if(!k.empty() && !serial.empty())
    name += fmt::format(" ({}, {})", k, serial);
  else if(!k.empty())
    name += fmt::format(" ({})", k);
  else if(!serial.empty())
    name += fmt::format(" ({})", serial);
  if(k.empty() && interface_number > 0)
    name += fmt::format(" #{}", interface_number);
  return name;
}

std::vector<hid_device_info> hid_enumerate(uint16_t vendor_id, uint16_t product_id)
{
  std::vector<hid_device_info> res;
  for(auto& d : enumerate_collections(vendor_id, product_id))
  {
    if(std::none_of(res.begin(), res.end(), [&](const hid_device_info& i) {
         return i.path == d.path;
       }))
      res.push_back(std::move(d));
  }
  return res;
}

std::vector<hid_device_info> hid_enumerate_collections()
{
  return enumerate_collections(0, 0);
}

std::vector<hid_device_info>
hid_default_sources(hid_default_kind kind, std::span<const hid_device_info> collections)
{
  std::vector<hid_device_info> res;
  for(const auto& d : collections)
  {
    if(d.usage_page != 0x01)
      continue;
    const bool wanted = kind == hid_default_kind::keyboard
                            ? (d.usage == 0x06 || d.usage == 0x07)
                            : (d.usage == 0x01 || d.usage == 0x02);
    if(!wanted)
      continue;
    if(std::none_of(res.begin(), res.end(), [&](const hid_device_info& i) {
         return i.path == d.path;
       }))
      res.push_back(d);
  }
  return res;
}

uint32_t hid_device_change_count()
{
  if(!hid_initialized())
    return 0;

  static std::mutex mutex;
  static std::vector<std::string> last;
  static uint32_t count = 0;

  std::vector<std::string> paths;
  for(auto& d : hid_enumerate())
    paths.push_back(std::move(d.path));
  std::sort(paths.begin(), paths.end());

  std::lock_guard lock{mutex};
  if(count == 0 || paths != last)
  {
    last = std::move(paths);
    ++count;
  }
  return count;
}

std::vector<uint8_t> hid_read_report_descriptor(std::string_view path)
{
#if defined(__linux__)
  constexpr std::string_view prefix = "/dev/";
  if(!path.starts_with(prefix))
    return {};
  const auto node = path.substr(prefix.size());
  if(node.find('/') != std::string_view::npos)
    return {};

  std::ifstream f{
      fmt::format("/sys/class/hidraw/{}/device/report_descriptor", node),
      std::ios::binary};
  if(!f)
    return {};
  return {std::istreambuf_iterator<char>{f}, std::istreambuf_iterator<char>{}};
#else
  if(path.empty() || !hid_initialized())
    return {};
  auto* h = ::hid_open_path(std::string{path}.c_str());
  if(!h)
    return {};
  std::vector<uint8_t> res(HID_API_MAX_REPORT_DESCRIPTOR_SIZE);
  const int r = ::hid_get_report_descriptor(h, res.data(), res.size());
  ::hid_close(h);
  if(r <= 0)
    return {};
  res.resize(r);
  return res;
#endif
}

std::optional<hid_device_info> hid_match_device(
    std::span<const hid_device_info> devices, const hid_device_configuration& conf)
{
  const auto same_device = [&conf](const hid_device_info& d) {
    return (conf.vendor_id == 0 || d.vendor_id == conf.vendor_id)
           && (conf.product_id == 0 || d.product_id == conf.product_id);
  };
  const auto same_collection = [&conf](const hid_device_info& d) {
    if(d.usage_page == 0)
      return true;
    return (conf.usage_page == 0 || d.usage_page == conf.usage_page)
           && (conf.usage == 0 || d.usage == conf.usage);
  };

  if(!conf.path.empty())
  {
    for(const auto& d : devices)
      if(d.path == conf.path && same_device(d) && same_collection(d))
        return d;
  }

  if(conf.vendor_id == 0 && conf.product_id == 0 && conf.serial.empty())
    return std::nullopt;

  for(const auto& d : devices)
  {
    if(!same_device(d) || !same_collection(d))
      continue;
    if(!conf.serial.empty() && d.serial != conf.serial)
      continue;
    if(conf.interface_number >= 0 && d.interface_number != conf.interface_number)
      continue;
    return d;
  }
  return std::nullopt;
}

std::optional<hid_device_info> hid_find_device(const hid_device_configuration& conf)
{
  return hid_match_device(enumerate_collections(conf.vendor_id, conf.product_id), conf);
}

hid_device::hid_device() = default;

hid_device::~hid_device()
{
  close();
}

void hid_device::open(const hid_device_configuration& conf)
{
  close();
  if(!hid_initialized())
    throw std::runtime_error("HID: could not initialize HID support");

  auto info = hid_find_device(conf);
  if(!info)
    throw std::runtime_error(fmt::format(
        "HID: no device {:04x}:{:04x} {}", conf.vendor_id, conf.product_id, conf.serial));

  auto* h = ::hid_open_path(info->path.c_str());
  if(!h)
  {
#if defined(__APPLE__)
    if(::IOHIDCheckAccess(kIOHIDRequestTypeListenEvent) != kIOHIDAccessTypeGranted)
    {
      static const bool requested
          = (::IOHIDRequestAccess(kIOHIDRequestTypeListenEvent), true);
      (void)requested;
      throw std::runtime_error(fmt::format(
          "HID: could not open {}: allow Input Monitoring in System Settings > "
          "Privacy & Security, then restart",
          info->display_name()));
    }
#endif
    throw std::runtime_error(
        fmt::format("HID: could not open {}: {}", info->path, hid_error_string(nullptr)));
  }

#if defined(_WIN32)
  if(!hid_input_readable(info->path))
  {
    try
    {
      m_rawinput = detail::hid_rawinput_open(*info);
    }
    catch(...)
    {
      ::hid_close(h);
      throw;
    }
  }
#endif

  m_handle = h;
  m_info = std::move(*info);
}

void hid_device::start(
    input_callback on_input, error_callback on_error, std::size_t max_report_size)
{
  if(!m_handle || m_running)
    return;

  m_on_input = std::move(on_input);
  m_on_error = std::move(on_error);
  m_running = true;
#if defined(_WIN32)
  if(m_rawinput)
  {
    detail::hid_rawinput_start(
        m_rawinput,
        [this](std::span<const uint8_t> report) {
      if(m_on_input)
        m_on_input(report);
    }, [this](std::string_view err) {
      if(m_running && m_on_error)
        m_on_error(err);
    });
    return;
  }
#endif
  m_reader = std::thread{[this, max_report_size] { reader_loop(max_report_size); }};
}

void hid_device::reader_loop(std::size_t max_report_size)
{
  auto* h = static_cast<::hid_device*>(m_handle);
  std::vector<uint8_t> buf(max_report_size);
  while(m_running)
  {
    const int r = ::hid_read_timeout(h, buf.data(), buf.size(), 100);
    if(r > 0)
    {
      if(m_on_input)
        m_on_input(std::span<const uint8_t>{buf.data(), std::size_t(r)});
    }
    else if(r < 0)
    {
      if(m_running && m_on_error)
        m_on_error(to_utf8(::hid_read_error(h)));
      break;
    }
  }
}

void hid_device::close()
{
  m_running = false;
  m_rawinput.reset();
  if(m_reader.joinable())
  {
    if(m_reader.get_id() == std::this_thread::get_id())
      m_reader.detach();
    else
      m_reader.join();
  }

  std::lock_guard lock{m_io_mutex};
  if(m_handle)
  {
    ::hid_close(static_cast<::hid_device*>(m_handle));
    m_handle = nullptr;
  }
}

int hid_device::write(std::span<const uint8_t> report)
{
  std::lock_guard lock{m_io_mutex};
  if(!m_handle || report.empty())
    return -1;
  return ::hid_write(static_cast<::hid_device*>(m_handle), report.data(), report.size());
}

int hid_device::send_feature_report(std::span<const uint8_t> report)
{
  std::lock_guard lock{m_io_mutex};
  if(!m_handle || report.empty())
    return -1;
  return ::hid_send_feature_report(
      static_cast<::hid_device*>(m_handle), report.data(), report.size());
}

int hid_device::get_feature_report(std::span<uint8_t> report)
{
  std::lock_guard lock{m_io_mutex};
  if(!m_handle || report.empty())
    return -1;
  return ::hid_get_feature_report(
      static_cast<::hid_device*>(m_handle), report.data(), report.size());
}

std::string hid_device::last_error() const
{
  return hid_error_string(static_cast<::hid_device*>(m_handle));
}

}
