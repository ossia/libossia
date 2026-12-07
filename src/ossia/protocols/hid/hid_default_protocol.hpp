#pragma once
#include <ossia/network/base/protocol.hpp>
#include <ossia/network/context_functions.hpp>
#include <ossia/protocols/hid/hid_default_input.hpp>
#include <ossia/protocols/hid/hid_device.hpp>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace ossia::net
{
class device_base;
class parameter_base;

/**
 * Every keyboard, or every mouse, connected to the computer as one device.
 *
 * The parameters do not depend on the devices read, and have the names and
 * addresses those of a single keyboard or mouse have:
 * - keyboard: /input/key/<name> for the keys of a boot keyboard and the
 *   modifiers, /input/key_pressed and /input/key_released;
 * - mouse: /input/button/1 to 5, /input/x, /input/y, /input/wheel and
 *   /input/horizontal_wheel, relative.
 *
 * A key or button is held while any device holds it; motions are added up.
 * No device is read until rescan(), which opens the devices that appeared
 * and lets go of those that went away.
 */
class OSSIA_EXPORT hid_default_protocol final : public ossia::net::protocol_base
{
public:
  hid_default_protocol(ossia::net::network_context_ptr ctx, hid_default_kind kind);
  hid_default_protocol(const hid_default_protocol&) = delete;
  hid_default_protocol& operator=(const hid_default_protocol&) = delete;
  ~hid_default_protocol() override;

  void set_device(ossia::net::device_base& dev) override;

  void rescan();
  void rescan(std::span<const hid_device_info> collections);

  //! Reads input reports given here instead of from a device; returns its id.
  int add_source(hid::report_descriptor descriptor);
  void remove_source(int id);
  //! `report` starts with the report id when the descriptor numbers its reports.
  void receive(int id, std::span<const uint8_t> report);

  std::size_t source_count() const;

  //! Why the last device that could not be opened was not, and its path;
  //! empty if all were.
  std::string last_error() const;
  std::string last_error_path() const;

  hid_default_kind kind() const noexcept { return m_kind; }

  bool pull(ossia::net::parameter_base&) override;
  bool push(const ossia::net::parameter_base&, const ossia::value& v) override;
  bool push_raw(const ossia::net::full_parameter_data&) override;
  bool observe(ossia::net::parameter_base&, bool) override;
  bool update(ossia::net::node_base&) override;
  bool connected() const noexcept override;
  void stop() override;

private:
  struct source
  {
    int id{};
    std::string path;
    std::unique_ptr<hid_device> hid;
    hid::report_descriptor descriptor;
    hid::key_tracker keys;
    hid::mouse_reader mouse;
    std::atomic_bool failed{false};
  };

  std::unique_ptr<source> make_source(hid::report_descriptor descriptor);
  void open_source(const hid_device_info& info);
  void start(source& s);
  void close(std::vector<std::unique_ptr<source>> gone);
  void on_input(source& s, std::span<const uint8_t> report);
  void emit_keys(const std::vector<hid::key_change>& changes);
  void emit_mouse(const hid::mouse_change& c);
  void emit(ossia::net::parameter_base* p, ossia::value v);

  ossia::net::network_context_ptr m_ctx;
  hid_default_kind m_kind{};
  ossia::net::device_base* m_device{};

  std::vector<std::unique_ptr<source>> m_sources;
  int m_next_id{};
  std::vector<std::string> m_failed;
  std::string m_error;
  std::string m_error_path;

  mutable std::mutex m_mutex;
  hid::keyboard_merger m_keyboard;
  hid::mouse_merger m_mouse;
  std::map<uint32_t, ossia::net::parameter_base*> m_keys;
  ossia::net::parameter_base* m_key_pressed{};
  ossia::net::parameter_base* m_key_released{};
  std::vector<ossia::net::parameter_base*> m_buttons;
  ossia::net::parameter_base* m_axes[4]{};
  int32_t m_last_axes[4]{};

  std::atomic_bool m_connected{true};
};
}
