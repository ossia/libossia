#pragma once

#include <ossia/detail/config.hpp>

#include <ossia/dataflow/token_request.hpp>
#include <ossia/dataflow/transport.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <memory>
#include <string>

/**
 * \file time_process.hpp
 */
namespace ossia
{
class graph_node;
class time_interval;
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

  //! The interval the process is in, while it is in one
  time_interval* parent_interval{};

  /*! get a #StateElement from the process on its parent #time_interval
   offset
   \details don't call offset when the parent #time_interval is running
   \param date offset date
   \param pos offset position (in [0;1] relative to parent nominal duration) */
  void offset(ossia::time_value date);

  //! Seek the process. The transport_info overload is needed by sound
  //! processes that must scale the file position by the timeline/file
  //! tempo ratio; the no-arg form passes a zeroed info (legacy seek).
  void transport(ossia::time_value date);
  void transport(
      ossia::time_value date, const ossia::tick_transport_info& transport_info);

  /*! get a #StateElement from the process depending on its parent
   #time_interval date
   \details don't call state when the parent #time_interval is not running
   */
  virtual void state(const ossia::token_request&) = 0;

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
  virtual void offset_impl(ossia::time_value date) = 0;

  virtual void transport_impl(ossia::time_value date) = 0;

  // Tempo-aware overload; sound_process reimplements this.
  virtual void transport_impl(
      ossia::time_value date, const ossia::tick_transport_info& transport_info)
  {
    (void)transport_info;
    transport_impl(date);
  }

  time_value m_loop_duration{};
  time_value m_start_offset{};
  bool m_loops = false; // TODO bitfields ?
  bool m_unmuted = true;
  bool m_self_muted = false;
  bool m_parent_muted = false;
  bool m_enabled = true;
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
      tok.loop(
          this->m_start_offset, this->m_loop_duration,
          [this](const token_request& tr) { state_from_zero(tr); },
          [this](const time_value& t) { static_cast<T*>(this)->loop_impl(t); });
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
