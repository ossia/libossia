#pragma once
#include <ossia/detail/config.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace ossia::net
{
//! Gets the messages of a protocol that its parameters do not expose, e.g.
//! MIDI system messages or non-DMX Art-Net packets, on the thread that
//! received them.
struct raw_message_listener
{
  virtual ~raw_message_listener() = default;
  virtual void on_raw_message(std::span<const uint8_t> bytes, int64_t host_ns) noexcept
      = 0;
};

class raw_listener_set
{
public:
  void add(std::shared_ptr<raw_message_listener> l)
  {
    std::lock_guard lock{m_mutex};
    m_listeners.push_back(std::move(l));
    m_count.store(int(m_listeners.size()), std::memory_order_release);
  }

  void remove(const raw_message_listener* l)
  {
    std::lock_guard lock{m_mutex};
    std::erase_if(m_listeners, [l](const auto& p) { return p.get() == l; });
    m_count.store(int(m_listeners.size()), std::memory_order_release);
  }

  bool empty() const noexcept { return m_count.load(std::memory_order_acquire) == 0; }

  void dispatch(std::span<const uint8_t> bytes, int64_t host_ns)
  {
    if(empty())
      return;
    std::lock_guard lock{m_mutex};
    for(auto& l : m_listeners)
      l->on_raw_message(bytes, host_ns);
  }

private:
  std::mutex m_mutex;
  std::vector<std::shared_ptr<raw_message_listener>> m_listeners;
  std::atomic_int m_count{};
};
}
