#pragma once
#include <ossia/detail/config.hpp>

#include <atomic>
#include <chrono>

namespace ossia
{
//! Calls enter until the gate closes; then the closing thread can wait for
//! the calls still inside on other threads. Entering and leaving are two
//! atomic operations and no lock; the wait polls.
class OSSIA_EXPORT call_gate
{
public:
  class OSSIA_EXPORT scope
  {
  public:
    explicit scope(call_gate& g) noexcept;
    ~scope();

    scope(const scope&) = delete;
    scope& operator=(const scope&) = delete;

    explicit operator bool() const noexcept { return m_gate != nullptr; }

  private:
    friend class call_gate;
    call_gate* m_gate{};
    scope* m_outer{};
  };

  //! No call enters once it returns; true if the gate was open
  bool close() noexcept { return !m_closed.exchange(true, std::memory_order_seq_cst); }

  bool closed() const noexcept { return m_closed.load(std::memory_order_seq_cst); }

  bool idle() const noexcept { return m_inside.load(std::memory_order_seq_cst) == 0; }

  //! Waits until the only calls inside are those of this thread, at most
  //! `timeout`; false if others were still inside then
  bool wait(std::chrono::milliseconds timeout = std::chrono::milliseconds::max()) const noexcept;

private:
  int inside_on_this_thread() const noexcept;

  std::atomic_int m_inside{};
  std::atomic_bool m_closed{};
};
}
