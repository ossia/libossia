#pragma once
#include <ossia/detail/buffer_pool.hpp>

#include <cstddef>
#include <cstring>
#include <span>
#include <vector>

namespace ossia::oscquery
{
//! The OSC packets held for a client while its UDP stream starts, in their
//! order. Its slots are taken from buffer_pool when the stream starts, on the
//! network thread, and given back once they are sent: push(), on the thread
//! that pushes values, neither allocates nor frees, and fails when every slot
//! is taken or a packet does not fit one.
class stream_queue
{
public:
  static constexpr std::size_t slot_count = 128;
  static constexpr std::size_t slot_size = 1024;
  //! The default receive buffer of Linux, and what it is charged for a
  //! datagram: measured, 964 bytes for a small one, 2304 for 900 to 1024 bytes
  static constexpr std::size_t receive_buffer = 212992;
  static constexpr std::size_t charge(std::size_t n) noexcept
  {
    return n <= 128 ? 1024 : 2304;
  }

  stream_queue() = default;
  stream_queue(const stream_queue&) = delete;
  stream_queue& operator=(const stream_queue&) = delete;
  ~stream_queue() { release(); }

  //! Network thread
  void prepare()
  {
    if(!m_slots.empty())
      return;
    auto& pool = ossia::buffer_pool::instance();
    m_slots.reserve(slot_count);
    for(std::size_t i = 0; i < slot_count; i++)
      m_slots.push_back(pool.acquire(slot_size));
    m_sizes.assign(slot_count, 0);
    m_head = 0;
    m_count = 0;
    m_charge = 0;
  }

  //! Network thread; what is held is dropped
  void release()
  {
    auto& pool = ossia::buffer_pool::instance();
    for(auto& s : m_slots)
      pool.release(std::move(s));
    m_slots.clear();
    m_sizes.clear();
    m_head = 0;
    m_count = 0;
    m_charge = 0;
  }

  bool prepared() const noexcept { return !m_slots.empty(); }
  bool empty() const noexcept { return m_count == 0; }
  std::size_t size() const noexcept { return m_count; }

  //! The next free slot, empty if there is none; then commit() what was written
  std::span<char> next_slot() noexcept
  {
    if(m_count == m_slots.size())
      return {};
    auto& s = m_slots[index(m_count)];
    return {s.data(), s.size()};
  }

  //! False if the packets held would no longer fit a receive buffer
  [[nodiscard]] bool commit(std::size_t n) noexcept
  {
    if(m_charge + charge(n) > receive_buffer)
      return false;
    m_sizes[index(m_count)] = n;
    m_count++;
    m_charge += charge(n);
    return true;
  }

  bool push(const char* data, std::size_t n) noexcept
  {
    auto slot = next_slot();
    if(slot.size() < n)
      return false;
    std::memcpy(slot.data(), data, n);
    return commit(n);
  }

  //! Hands each packet, oldest first, to f(const char*, std::size_t), then
  //! keeps the slots for later packets
  template <typename F>
  void drain(F&& f)
  {
    for(std::size_t i = 0; i < m_count; i++)
    {
      const auto k = index(i);
      f(m_slots[k].data(), m_sizes[k]);
    }
    m_head = 0;
    m_count = 0;
    m_charge = 0;
  }

private:
  std::size_t index(std::size_t i) const noexcept
  {
    return (m_head + i) % m_slots.size();
  }

  std::vector<ossia::buffer_pool::buffer> m_slots;
  std::vector<std::size_t> m_sizes;
  std::size_t m_head{};
  std::size_t m_count{};
  std::size_t m_charge{};
};

//! A writer of the OSC value visitors that puts what they write in a queue
struct stream_queue_writer
{
  stream_queue& queue;
  bool& queued;
  void operator()(const char* data, std::size_t sz) const noexcept
  {
    if(queued)
      queued = queue.push(data, sz);
  }
};
}
