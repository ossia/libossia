#pragma once
#include <ossia/detail/config.hpp>
#include <ossia/detail/small_vector.hpp>

#include <atomic>
#include <cstdint>
#include <vector>

namespace ossia
{
class graph_node;
struct execution_state;

/**
 * When, within one execution of the graph, something is let through: a node
 * that runs in the graph opens and closes it at given samples, the nodes that
 * run after it apply it on the same samples.
 *
 * It can also be put on the addresses that the nodes of a process write to:
 * what they have for a device is dropped for as long as it is closed. A node
 * may then run before the gate knows its changes; what it writes waits for them.
 */
class OSSIA_EXPORT step_gate
{
public:
  struct change
  {
    int64_t sample{};
    bool on{};
    //! How much is let through while it is on, for what can do it.
    float level{1.f};
  };

  step_gate();
  step_gate(const step_gate&) = delete;
  step_gate& operator=(const step_gate&) = delete;
  ~step_gate();

  //! Before the graph runs. What it was at the end of the last execution holds
  //! until the first change.
  void begin() noexcept;
  //! In order. A change at the sample of the last one replaces it.
  void set(int64_t sample, bool on, float level = 1.f) noexcept;
  //! No more changes in this execution: what waited for them is written.
  void finish(execution_state& e) noexcept;
  //! Closed, with nothing left of before.
  void reset(bool on = false) noexcept;

  [[nodiscard]] bool on_at(int64_t sample) const noexcept
  {
    bool res = m_before;
    for(const auto& c : m_changes)
    {
      if(c.sample > sample)
        break;
      res = c.on;
    }
    return res;
  }

  //! At the end of the changes known so far.
  [[nodiscard]] bool on() const noexcept
  {
    return m_changes.empty() ? m_before : m_changes.back().on;
  }
  //! The last one it had while it was on.
  [[nodiscard]] float level() const noexcept
  {
    return m_changes.empty() ? m_level_before : m_changes.back().level;
  }
  //! Before the changes of this execution.
  [[nodiscard]] bool before() const noexcept { return m_before; }
  [[nodiscard]] float level_before() const noexcept { return m_level_before; }
  [[nodiscard]] const auto& changes() const noexcept { return m_changes; }

  //! f(from, to, on, level) for each part of [from; to[ over which it does not
  //! change.
  template <typename F>
  void for_each_part(int64_t from, int64_t to, F&& f) const
  {
    bool on = m_before;
    float level = m_level_before;
    for(const auto& c : m_changes)
    {
      if(c.sample >= to)
        break;
      if(c.sample > from)
      {
        f(from, c.sample, on, level);
        from = c.sample;
      }
      on = c.on;
      level = c.level;
    }
    if(from < to)
      f(from, to, on, level);
  }

  //! What the outlets of the node write to their addresses goes through the
  //! gate, now or once the gate is known.
  void write(const graph_node& n, execution_state& e) noexcept;

  //! The gate that this one is under, if any: both must be open.
  step_gate* parent{};

private:
  step_gate* unknown() noexcept;
  //! Not the address of any node.
  [[nodiscard]] const graph_node* known() const noexcept
  {
    return reinterpret_cast<const graph_node*>(this);
  }
  //! False if the gate is known by now.
  bool wait(const graph_node& n) noexcept;
  [[nodiscard]] bool open_at(int64_t sample) const noexcept;
  [[nodiscard]] bool always_open() const noexcept;
  void write_known(const graph_node& n, execution_state& e) const noexcept;

  static constexpr std::size_t max_changes = 128;
  std::vector<change> m_changes;
  //! The nodes that wait, linked through graph_node::next_waiting, the last one
  //! first; known() once there are no more changes.
  std::atomic<const graph_node*> m_waiting;
  //! Different for each execution of each gate
  uint64_t m_execution{};
  float m_level_before{1.f};
  bool m_before{};
};

/**
 * While it lives, the nodes that this thread requests write to addresses
 * through the gate. For the process that ticks what the gate is about.
 */
class OSSIA_EXPORT request_gate
{
public:
  explicit request_gate(step_gate& g) noexcept;
  //! For what was put off: @p g is what current() was then, or null.
  struct resumed
  {
    step_gate* gate{};
  };
  explicit request_gate(resumed g) noexcept;
  request_gate(const request_gate&) = delete;
  request_gate& operator=(const request_gate&) = delete;
  ~request_gate();

  static step_gate* current() noexcept;
  //! Whether there is one on any thread: current() reads a thread-local.
  static bool any() noexcept { return s_alive.load(std::memory_order_relaxed) != 0; }

private:
  static std::atomic<int> s_alive;
  step_gate* m_previous{};
};
}
