#pragma once
#include <ossia/sync/follower.hpp>
#include <ossia/sync/endpoint.hpp>

#include <atomic>
#include <memory>
#include <vector>

namespace ossia
{
class time_interval;
}

namespace ossia::sync
{
enum class binding_role : uint8_t
{
  //! The endpoint's clock drives the interval
  follow,
  //! The interval's position and tempo go to the endpoint
  lead,
  //! Followed like a clock; the interval's own tempo changes, starts and
  //! stops go to the endpoint (Ableton Link)
  peer
};

//! What a binding looks like from the GUI.
struct binding_status
{
  std::atomic<chase_state> state{chase_state::waiting};
  std::atomic<float> error{};
  std::atomic<float> speed{1.f};
};

//! An interval, bound to an endpoint.
struct binding
{
  //! Valid from the moment the binding is added to when it is removed
  ossia::time_interval* interval{};
  std::shared_ptr<endpoint> ep;
  binding_role role{binding_role::follow};
  follow_options options;
  std::shared_ptr<binding_status> status = std::make_shared<binding_status>();

  // Audio thread
  follower follow;
  bool following{};
  lead_state lead;
  double shared_tempo{};
  bool shared_start{};
};

//! Where an interval is now.
OSSIA_EXPORT timeline_state read_timeline(const ossia::time_interval& itv) noexcept;

/**
 * Runs the bindings of an execution, on the audio thread: followers before the
 * tick, leaders after it. Bindings are added and removed on that thread too,
 * through the execution queue.
 */
class OSSIA_EXPORT hub
{
public:
  hub();
  ~hub();

  //! Bindings it holds at most: one more is refused
  static constexpr std::size_t max_bindings = 256;

  void add(std::shared_ptr<binding> b) noexcept;
  void remove(const binding* b) noexcept;
  void clear() noexcept;
  const std::vector<std::shared_ptr<binding>>& bindings() const noexcept
  {
    return m_bindings;
  }

  void start_tick(const tick_info& tick) noexcept;
  void end_tick(const tick_info& tick) noexcept;

private:
  void finish(binding& b) noexcept;
  bool driven_by_other(const binding& b) const noexcept;
  std::vector<std::shared_ptr<binding>> m_bindings;
};
}
