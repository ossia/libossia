#pragma once
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/inlet_target.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/network/value/destination.hpp>
#include <ossia/network/value/value.hpp>

#include <smallfun.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace ossia
{
enum class message_kind : uint8_t
{
  state, //!< Holds until the next one: a seek sends the latest, never an impulse
  event  //!< Happens at its date: a seek skips it
};

//! What the interface has to show of what was sent, by target
struct shown_targets
{
  explicit shown_targets(std::size_t n)
      : targets(n)
      , sent(n)
  {
  }
  //! The controls written in the temporal pass
  std::vector<std::atomic_bool> targets;
  //! The place of the last event sent, plus one
  std::vector<std::atomic<uint32_t>> sent;
  std::atomic_bool waiting{};
  //! Called on the threads of the graph, once until the interface clears `waiting`.
  smallfun::function<void(), 64> notify;
};

/**
 * Messages by date, prepared off the audio thread and only read there.
 *
 * Each destination is stored once; an event refers to it by index.
 */
class OSSIA_EXPORT timed_message_list
{
public:
  struct target
  {
    ossia::destination destination;
    message_kind kind{message_kind::state};

    //! A control of a running process, the scenes of a running interval, or
    //! something else: the messages reach them in the temporal pass, at their own
    //! sample.
    ossia::inlet_target inlet;
    std::shared_ptr<ossia::scene_clock> scenes;
    std::shared_ptr<ossia::direct_target> other;
    ossia::scene_request::kind_t request{ossia::scene_request::launch};
    //! The list before this one did not play it: it starts with what it holds
    bool unmuted{};

    [[nodiscard]] bool direct() const noexcept
    {
      return inlet.inlet || scenes || other;
    }
    [[nodiscard]] const void* seek_target() const noexcept
    {
      return inlet.inlet ? static_cast<const void*>(inlet.inlet)
                         : &destination.value.get();
    }
  };
  struct loop_range
  {
    ossia::time_value begin;
    ossia::time_value end;
  };
  struct event
  {
    ossia::time_value date;
    uint32_t target{};
    ossia::value value;
  };

  timed_message_list();
  //! The events of one date keep their order. Those without a valid value or
  //! target are left out. For the scenes, the value of a launch is the id of the
  //! scene.
  timed_message_list(
      std::vector<target> targets, std::vector<event> events,
      std::shared_ptr<const ossia::execution_state> st = {},
      std::shared_ptr<shown_targets> shown = {});
  ~timed_message_list();
  timed_message_list(const timed_message_list&) = delete;
  timed_message_list& operator=(const timed_message_list&) = delete;

  [[nodiscard]] std::span<const target> targets() const noexcept { return m_targets; }
  [[nodiscard]] std::size_t size() const noexcept { return m_dates.size(); }

  //! The latest event of a target before `date`, if any. An impulse has no
  //! value to hold: it is left out.
  [[nodiscard]] std::optional<uint32_t>
  last_before(uint32_t target, ossia::time_value date) const noexcept;
  [[nodiscard]] ossia::time_value date(uint32_t event) const noexcept
  {
    return ossia::time_value{m_dates[event]};
  }
  [[nodiscard]] const ossia::value& value(uint32_t event) const noexcept
  {
    return m_values[event];
  }

  //! What happens from `from` (included) to `to` (excluded), in order. When
  //! `to` is before `from`, the events between them happen in reverse order
  //! and the states go back to the values they had before `to`.
  void play(ossia::time_value from, ossia::time_value to) const;

  //! The latest value each state has before `date`, in the order of their
  //! dates. A state which `play(date, to)` sets at `date` itself is left out.
  //! `loop`: when an earlier pass of it ended. What this pass has not set has the
  //! value from there.
  //! `sought`: `date` is where a seek went. What something else set later is
  //! left out.
  void chase(
      ossia::time_value date, ossia::time_value to,
      std::optional<loop_range> loop = {}, bool sought = false);

  //! play() and chase() leave out what is direct: it is sent here, in the
  //! temporal pass. A seek sends the controls again, not the scenes.
  [[nodiscard]] bool has_direct() const noexcept { return m_has_direct; }
  void play_direct(
      const ossia::token_request& req, bool seek,
      std::optional<loop_range> loop = {}, bool sought = false);
  void forget_unmuted() noexcept { m_has_unmuted = false; }
  //! The values of the targets that were unmuted, once
  void send_unmuted(
      const ossia::token_request& req, std::optional<loop_range> loop);
  void write(const target& t, const ossia::value& v, int32_t sample) const noexcept;

  //! Tells the seek going on what was set and which scenes were asked for in a
  //! pass, which starts at `from`. `node`, `by_node`: see seek_order.
  void begin_seek() noexcept;
  //! Those that are older than the tick, before the graph runs
  void send_held_before_tick();
  void held(
      const ossia::seek_frame& pass, ossia::time_value from, uint64_t node,
      bool by_node) noexcept;

private:
  [[nodiscard]] bool is_impulse(uint32_t event) const noexcept
  {
    return m_values[event].target<ossia::impulse>();
  }
  template <typename F>
  void walk(ossia::time_value from, ossia::time_value to, F f) const;
  void find_chased(
      ossia::time_value date, ossia::time_value to,
      std::optional<loop_range> loop, bool sought, bool only_unmuted = false);
  static void
  send_held(const ossia::seek_value& v, int32_t sample, ossia::state* into);
  void show() const noexcept;
  void note(uint32_t event) const noexcept;
  static constexpr uint32_t none = UINT32_MAX;
  [[nodiscard]] uint32_t first_at(ossia::time_value date) const noexcept;
  void send(uint32_t event) const;

  std::vector<target> m_targets;
  std::vector<int64_t> m_dates;
  std::vector<uint32_t> m_target;
  //! The event before each one for the same target
  std::vector<uint32_t> m_previous;
  std::vector<ossia::value> m_values;
  //! The events of target t: m_of_target[m_of_target_start[t] ... [t + 1]]
  std::vector<uint32_t> m_of_target;
  std::vector<uint32_t> m_of_target_start;
  std::vector<uint32_t> m_chased;
  //! By target
  std::vector<ossia::seek_value> m_held;
  struct asked_scene
  {
    uint32_t event{};
    ossia::scene_request request;
    ossia::seek_scene seek;
  };
  //! By date
  std::vector<asked_scene> m_asked;
  std::shared_ptr<const ossia::execution_state> m_state;
  std::shared_ptr<shown_targets> m_shown;
  bool m_has_direct{};
  bool m_has_unmuted{};
};

namespace nodes
{
/**
 * Sends a timed_message_list. It has no ports: as a state, it runs before the
 * nodes that have some, which get what it sends in the same tick.
 */
class OSSIA_EXPORT timed_messages final : public ossia::graph_node
{
public:
  timed_messages();
  ~timed_messages() override;

  [[nodiscard]] std::string label() const noexcept override;
  void run(const ossia::token_request&, ossia::exec_state_facade) noexcept override;

  //! `seek`: what holds at the start of the request is to be sent. Not when the
  //! last request ends there, whatever was stopped and started in between.
  //! `loop`, `sought`: see timed_message_list::chase. Returns whether it is.
  bool request(
      const ossia::token_request& req, bool seek,
      std::optional<timed_message_list::loop_range> loop = {},
      bool sought = false) noexcept;

  //! Audio thread. The previous list is returned, to be freed elsewhere.
  void swap_messages(std::unique_ptr<timed_message_list>& other) noexcept
  {
    m_messages.swap(other);
  }

  [[nodiscard]] timed_message_list* messages() const noexcept
  {
    return m_messages.get();
  }

private:
  std::unique_ptr<timed_message_list> m_messages;
  //! Of the first discontinuous request of the tick
  std::optional<timed_message_list::loop_range> m_loop;
  //! Where the last seek of the tick went
  std::optional<ossia::time_value> m_sought;
};
}

class OSSIA_EXPORT timed_messages_process final
    : public looping_process<timed_messages_process>
{
public:
  explicit timed_messages_process(std::shared_ptr<nodes::timed_messages> n);
  ~timed_messages_process() override;

  void state(const ossia::token_request& tok) override;
  void state_impl(const ossia::token_request& req);
  void loop_impl(ossia::time_value) noexcept { }
  void offset_impl(ossia::time_value) override;
  void transport_impl(ossia::time_value) override;
  void start() override;

  void end_reached(const ossia::token_request& at, ossia::time_value end) override;
  void held(const ossia::seek_frame&) override;

  [[nodiscard]] timed_message_list* messages() const noexcept
  {
    return static_cast<nodes::timed_messages&>(*node).messages();
  }

private:
  void mute_impl(bool) override;
  void bypass_impl(bool) override;
  void jump(ossia::time_value date, bool by_offset);
  [[nodiscard]] std::optional<timed_message_list::loop_range>
  loop_before(ossia::time_value date) const noexcept;

  std::optional<timed_message_list::loop_range> m_loop;
  //! Of what is before the next tick
  seek_sends m_sends{seek_sends::latest};
  bool m_was_muted{false};
  bool m_was_bypassed{false};
};
}
