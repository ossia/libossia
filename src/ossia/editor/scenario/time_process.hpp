#pragma once

#include <ossia/detail/config.hpp>

#include <ossia/dataflow/node_state.hpp>
#include <ossia/dataflow/token_request.hpp>
#include <ossia/dataflow/transport.hpp>
#include <ossia/editor/scenario/seek.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <memory>
#include <optional>
#include <string>

/**
 * \file time_process.hpp
 */
namespace ossia
{
class graph_node;
class time_interval;
class scene_clock;
/**
 * @brief The time_process class
 *
 * \brief #TimeProcess is the parent class used to describe temporal content.
 */
class OSSIA_EXPORT time_process
{
public:
#if defined(OSSIA_SCENARIO_DATAFLOW)
  std::shared_ptr<ossia::graph_node> node;
#endif
  /*! destructor */
  virtual ~time_process();

  /*! get a #StateElement from the process on its parent #time_interval
   offset
   \details don't call offset when the parent #time_interval is running
   \param date offset date
   \param pos offset position (in [0;1] relative to parent nominal duration) */
  void offset(ossia::time_value date);
  void
  offset(ossia::time_value date, const ossia::tick_transport_info& transport_info);

  //! Seek the process. The transport_info overload is needed by sound
  //! processes that must scale the file position by the timeline/file
  //! tempo ratio; the no-arg form passes a zeroed info (legacy seek).
  void transport(ossia::time_value date);
  void transport(
      ossia::time_value date, const ossia::tick_transport_info& transport_info);

  //! Inside a tick, what holds the process goes back to `date`: what was
  //! requested so far still plays where it was. By default, a transport.
  virtual void loop_to(ossia::time_value date);

  //! Whether it can loop a part of what it plays by itself, inside a tick:
  //! see set_repeat(). It must always answer the same.
  [[nodiscard]] virtual bool can_repeat() const noexcept { return false; }
  //! It plays [begin; begin + length[ again and again, though the dates of a
  //! tick go past its end. No length to play on. In the tick, before state().
  virtual void set_repeat(ossia::time_value begin, ossia::time_value length) { }

  /*! get a #StateElement from the process depending on its parent
   #time_interval date
   \details don't call state when the parent #time_interval is not running
   */
  virtual void state(const ossia::token_request&) = 0;

  //! What holds it got to its end, and does not go back: what is at the end
  //! itself is played there, though a tick stops before its last date. Not when
  //! it was stopped before. `at` is empty; `end` is after it when a trigger
  //! ended it early.
  virtual void end_reached(const ossia::token_request& at, ossia::time_value end) { }

  //! While a seek goes on: tells it what the process has set once it has played
  //! as far as the frame says (see seek_scope).
  virtual void held(const seek_frame&) { }

  //! A process that starts things when the scene changes: in each tick it runs
  //! after the others, once the scene is settled. It must always answer the same.
  [[nodiscard]] virtual bool follows_scenes() const noexcept { return false; }
  //! Those it follows, if any.
  [[nodiscard]] virtual scene_clock* followed_scenes() const noexcept
  {
    return nullptr;
  }

  /**
   * @brief start
   *
   * Will be called when
   * the parent time interval is started.
   */
  virtual void start();

  /**
   * @brief stop
   *
   * Will be called when
   * the parent time interval is stopped.
   */
  virtual void stop();

  /**
   * @brief stop
   *
   * Will be called when
   * the parent time interval is paused.
   */
  virtual void pause();

  /**
   * @brief resume
   *
   * Will be called when
   * the parent time interval is resumed.
   */
  virtual void resume();

  /**
   * @brief mute Mutes or unmute the process.
   *
   * `mute(true)` mutes the process.
   * A muted process executes itself but does not send its state.
   *
   * This is the process's own mute. It is muted when it is, or when what
   * contains it (its interval, a scenario, a graph) is: unmuting the
   * container does not unmute a process muted on its own.
   */
  void mute(bool m);

  //! The mute of what contains the process; containers call it.
  void mute_from_parent(bool m);

  /**
   * @brief True if the process is not currently muted, on its own or by its
   * container.
   */
  [[nodiscard]] bool unmuted() const;
  [[nodiscard]] bool muted_by_self() const noexcept { return m_self_muted; }

#if defined(OSSIA_SCENARIO_DATAFLOW)
  /**
   * @brief Bypass the process: its node passes its input along @p route
   * instead of running, see ossia::graph_node::set_bypass().
   *
   * What the process contains is silenced, with the same fade, as nothing in
   * it is heard: only what enters the process is.
   *
   * This is the process's own bypass, kept apart from that of its containers
   * as its mute is.
   */
  void bypass(bool b, bypass_route route = {});

  //! What contains the process is bypassed; containers call it.
  void bypass_from_parent(bool b);

  //! Whether it is bypassed, on its own or by its container.
  [[nodiscard]] bool bypassed() const noexcept
  {
    return m_self_bypassed || m_parent_bypassed;
  }

  //! Sets the state of a node which is to replace the process's own.
  void apply_state(ossia::graph_node& n) const noexcept;
#endif

  /**
   * @brief Enables or disable the process.
   *
   * Unlike a muted process, a disabled process does not execute at all.
   */
  void enable(bool m);

  /**
   * @brief True if the process is enabled.
   */
  [[nodiscard]] bool enabled() const;

  /**
   * @brief Enables looping of the process after every loop_duration
   */
  void set_loops(bool b);

  /**
   * @brief Make the process's data be displaced of v units.
   */
  void set_start_offset(time_value v);

  /**
   * @brief Set how long a single loop lasts.
   *
   * Only relevant if loops have been enabled.
   */
  void set_loop_duration(time_value v);

  [[nodiscard]] bool loops() const noexcept { return m_loops; }
  [[nodiscard]] time_value loop_duration() const noexcept { return m_loop_duration; }

protected:
  //! Reimplement this to have a special behaviour on mute
  virtual void mute_impl(bool);
#if defined(OSSIA_SCENARIO_DATAFLOW)
  //! Reimplement this for a process that contains others
  virtual void bypass_impl(bool);
  [[nodiscard]] bool parent_bypassed() const noexcept { return m_parent_bypassed; }
#endif
  virtual void offset_impl(ossia::time_value date) = 0;

  // Tempo-aware overload; sound_process reimplements this.
  virtual void offset_impl(
      ossia::time_value date, const ossia::tick_transport_info& transport_info)
  {
    (void)transport_info;
    offset_impl(date);
  }

  virtual void transport_impl(ossia::time_value date) = 0;

  // Tempo-aware overload; sound_process reimplements this.
  virtual void transport_impl(
      ossia::time_value date, const ossia::tick_transport_info& transport_info)
  {
    (void)transport_info;
    transport_impl(date);
  }

public:
  //! After a seek: what plays stays at the end of its last loop, as if playing had
  //! reached this date.
  void hold_at(time_value date) noexcept { m_reached = date; }

protected:
  //! The end of the last loop, when `tok` does not move from where playing
  //! reached it: by its date alone it would be the start of the next loop.
  [[nodiscard]] std::optional<token_request>
  held_at_loop_end(const token_request& tok) noexcept;

  time_value m_loop_duration{};
  time_value m_start_offset{};

private:
  time_value m_reached{};

protected:
  bool m_loops = false; // TODO bitfields ?
  bool m_unmuted = true;
  bool m_self_muted = false;
  bool m_parent_muted = false;
  bool m_enabled = true;
#if defined(OSSIA_SCENARIO_DATAFLOW)
  bool m_self_bypassed = false;
  bool m_parent_bypassed = false;
  //! The node only hands over what it receives: when the process is bypassed,
  //! it is enough to silence what it contains.
  bool m_node_forwards = false;
  bypass_route m_bypass_route{};

private:
  void apply_bypass();
  void apply_bypass_to(ossia::graph_node& n) const noexcept;
#endif
};

template <typename T>
class looping_process : public time_process
{
public:
  using time_process::time_process;
  //! When a loop wraps: by default, the same as a seek to the loop's start.
  //! A process with state of its own that a wrap must keep overrides it.
  void loop_impl(ossia::time_value date) { static_cast<T*>(this)->transport_impl(date); }

  void state(const ossia::token_request& tok) override
  {
    if(!this->m_loops)
    {
      if(this->m_start_offset == 0_tv)
        static_cast<T*>(this)->state_impl(tok);
      else
        state_from_zero(tok.add_offset(this->m_start_offset));
    }
    else
    {
      int32_t sample = std::max(tok.start_sample, 0);
      tok.loop(
          this->m_start_offset, this->m_loop_duration,
          [&](const token_request& tr) {
        sample = std::max(tr.start_sample + tr.length_sample, 0);
        state_from_zero(tr);
      }, [&](const time_value& t) {
        const seek_scope scope{seek_scope::silent, sample, tok.speed};
        static_cast<T*>(this)->loop_impl(t);
      });
    }
  }

private:
  //! A negative start offset reads before the start of the content, in each
  //! pass of a loop as well: there the process is not run.
  void state_from_zero(const ossia::token_request& tr)
  {
    if(this->m_start_offset >= 0_tv)
    {
      static_cast<T*>(this)->state_impl(tr);
      return;
    }
    ossia::token_request clipped;
    if(tr.clip_before_zero(clipped))
      static_cast<T*>(this)->state_impl(clipped);
  }
};

enum class sync_status
{
  NOT_READY,
  RETRY,
  DONE
};

}
