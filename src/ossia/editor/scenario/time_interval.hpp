#pragma once
#include <ossia/detail/config.hpp>

#include <ossia/dataflow/transport.hpp>
#include <ossia/detail/flat_map.hpp>
#include <ossia/detail/flicks.hpp>
#include <ossia/detail/optional.hpp>
#include <ossia/detail/ptr_container.hpp>
#if defined(OSSIA_SCENARIO_DATAFLOW)
#include <ossia/editor/curve/curve.hpp>
#endif
#include <ossia/editor/scenario/execution_log.hpp>
#include <ossia/editor/scenario/seek.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_signature.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <smallfun.hpp>

#include <cstdint>
#include <memory>
#include <optional>

/**
 * \file time_interval.hpp
 */
namespace ossia
{
struct token_request;
class time_event;
class time_process;
class graph_node;
class scene_clock;
struct seek_frame;

using time_signature_map = ossia::flat_map<ossia::time_value, time_signature>;

#if defined(OSSIA_SCENARIO_DATAFLOW)
using tempo_curve = ossia::curve<int64_t, double>;
#endif

//! The parent's request as seen by a tick that covers only part of the
//! parent's tick: [offset; offset + length[ in the parent's dates. An interval
//! without a signature of its own reads its musical position from the
//! parent's, which spans the whole parent tick. Only the musical positions
//! change.
const ossia::token_request& musical_slice(
    const ossia::token_request& parent, ossia::time_value offset, double length,
    ossia::token_request& storage) noexcept;

/**
 * @brief The time_interval class
 *
 * \brief #time_interval is use to describe temporal structure precising
 * which
 * amount of time (the duration) are between two #time_events.
 *
 * \details The duration can be fixed or between a minimal and a maximal
 * duration.
 *
 * #time_interval is a #TimeProcess container.
 */
class OSSIA_EXPORT time_interval
{
  friend class time_event;

public:
#if defined(OSSIA_SCENARIO_DATAFLOW)
  const std::shared_ptr<ossia::graph_node> node;
#endif

  auto get_date() const noexcept { return m_date; }
  auto get_offset() const noexcept { return m_offset; }
  double get_internal_speed() const noexcept { return m_speed; }

  double get_speed(time_value date) const noexcept;

  //! Whether it goes at a tempo of its own.
  [[nodiscard]] bool has_tempo() const noexcept { return m_hasTempo; }

  //! token_request::speed for what it holds, when it is `parent` for itself
  [[nodiscard]] double speed_in(double parent) const noexcept;

  //! What is inside loops [begin; begin + length[ by itself: a tick is not cut
  //! where it does, only the date stays in there. No length for none.
  void set_repeat(time_value begin, time_value length) noexcept
  {
    m_repeatBegin = begin;
    m_repeatLength = length;
  }

  //! Dimensionless rate multiplier last written into the interval node's Speed
  //! inlet, 1. if nothing was ever written there. Only meaningful when the
  //! interval has a tempo curve, since that is when the inlet exists.
  double speed_override() const noexcept;

  //! The factor between the parent's model time and ours for this tick: the
  //! same one the tick duration is scaled by. A tempo-locked interval runs at
  //! its tempo whatever the transport does, hence the parent-speed division.
  double local_time_factor(const ossia::token_request& parent_request) const noexcept;

  //! How far a tick of this length would move us, in our own model time,
  //! carried fraction included. This is what the tick actually advances by, so
  //! anything deciding whether the tick fits must ask this and not recompute.
  int64_t
  advance_for(ossia::time_value, const ossia::token_request& parent_request) const noexcept;

  //! How far back a rewinding scenario moves us, as a positive magnitude, the
  //! carried fraction consumed the same way a forward tick consumes it so that
  //! going out and back lands on the date we started from.
  int64_t take_backward_step(
      ossia::time_value, const ossia::token_request& parent_request) noexcept;

  void set_offset(ossia::time_value g) noexcept { m_offset = g; }

  //! Within a million times, either way; one that is not a number changes nothing.
  void set_speed(double g) noexcept;

  void set_parent_speed(double sp) noexcept { m_parentSpeed = sp; }
  tick_transport_info current_transport_info() const noexcept;

  void
  tick_current(ossia::time_value offset, const ossia::token_request& parent_request);

  //! Root driver tick: covers the parent request's whole carried sample span.
  void tick(
      ossia::time_value, const ossia::token_request& parent_request, double ratio = 1.0);

  //! The span parameters are the samples of the audio buffer this tick stands
  //! for, decided by the caller (the scenario cutting the buffer on interval
  //! boundaries, or the root callback handing the whole buffer): they are
  //! carried into the tokens verbatim, precisely because they cannot be
  //! reconstructed from the flick-quantised model dates. -1 means unknown.
  void tick_offset(
      ossia::time_value, ossia::time_value offset,
      const ossia::token_request& parent_request, int32_t start_sample = -1,
      int32_t length_sample = -1);
  void tick_offset_speed_precomputed(
      ossia::time_value, ossia::time_value offset,
      const ossia::token_request& parent_request, int32_t start_sample = -1,
      int32_t length_sample = -1);

  /*! to get the interval execution back
   \param const #TimeValue position
   \param const #TimeValue date
   \param std::shared_ptr<#State> */
  using exec_callback
      = std::optional<smallfun::function<void(bool, ossia::time_value), 32>>;

  /*! constructor
   \details by default a #time_interval has an infinite duration with no
   minimal duration and an infinite maximal duration.
   \param #time_interval::ExecutionCallback to use to be notified at each
   step
   \param #std::shared_ptr<TimeEvent> event where the #time_interval starts
   \param #std::shared_ptr<TimeEvent> event where the #time_interval ends
   \param const #TimeValue& nominal duration of the #time_interval
   \param const #TimeValue& minimal duration of the #time_interval
   \param const #TimeValue& maximal duration of the #time_interval
   \return std::shared_ptr<#time_interval> */
  static std::shared_ptr<time_interval> create(
      time_interval::exec_callback, time_event&, time_event&, time_value = Infinite,
      ossia::time_value = Zero, ossia::time_value = Infinite);

  time_interval(
      time_interval::exec_callback, time_event&, time_event&, time_value = Infinite,
      ossia::time_value = Zero, ossia::time_value = Infinite);

  /*! destructor */
  ~time_interval();

  /*! start #time_interval */
  void start();
  void start_and_tick();

  /*! stop #time_interval */
  void stop();
  //! Same, when it may start again at once as a loop. While its markers are held,
  //! what follows its scenes then goes on: returns true, and if start() does not come
  //! in the same tick, stop() has to.
  bool stop_to_loop();
  //! stop_to_loop() still waits for one of them
  [[nodiscard]] bool waits_for_loop() const noexcept { return m_carried; }

  /*! start #time_interval */
  void pause();

  /*! stop #time_interval */
  void resume();

  /*! set #time_interval's offset and process a state at offset date
   \details the returned #State is made of as many as sub States for each
   TimeProcess the #time_interval manages
   \details don't call offset when the #time_interval is running
   \param const #TimeValue offset date
   \return std::shared_ptr<#State> */
  void offset(ossia::time_value);

  //! A seek lands inside the interval: it counts as running, and as a run,
  //! from the date it is then moved to. Its processes are not started, they
  //! are moved with it.
  void enter_run();

  void transport(ossia::time_value);

  //! See time_process::end_reached
  void end_reached(
      ossia::time_value offset, const ossia::token_request& parent_request,
      int32_t sample, ossia::time_value end);

  //! See time_process::held
  void held(const seek_frame&);
  void set_reached(std::vector<ossia::seek_state>& states) noexcept;

  //! Inside a tick, the interval goes back to `date` and plays from there.
  void loop_to(ossia::time_value date);
  //! transport(), at the next point of its own musical grid, on its sample. Any
  //! other move or a stop comes instead.
  void request_transport(ossia::time_value date, double rate) noexcept;
  void cancel_transport() noexcept { m_asked = {}; }
  //! Between two ticks: if the last point of the grid is less than `tolerance`
  //! seconds ago, moves the interval at once to where it would be had it been moved
  //! there. As scene_clock::entry::late_tolerance.
  bool transport_late(ossia::time_value date, double rate, double tolerance);
  [[nodiscard]] bool transport_pending() const noexcept { return m_asked.pending; }

  //! The tempo the processes are told about when the interval is moved to
  //! `date`, which can happen before its first tick.
  void expect_tempo(
      ossia::time_value date, const ossia::token_request& parent_request) noexcept;

  /*! sets a new callback for the interval
    \param #time_interval::ExecutionCallback to use to be notified at each
    step
    */
  void set_callback(exec_callback);
  void set_callback(smallfun::function<void(bool, ossia::time_value), 32>);

  /*! get the #time_interval nominal duration
   \return const #TimeValue& nominal duration */
  const time_value& get_nominal_duration() const { return m_nominal; }

  /*! set the #time_interval duration
   \param const #TimeValue& duration
   \return #time_interval the interval */
  time_interval& set_nominal_duration(ossia::time_value);

  /*! get the #time_interval minimal duration
   \return const #TimeValue& minimal duration */
  const time_value& get_min_duration() const { return m_min; }

  /*! set the #time_interval minimal duration
   \param const #TimeValue& minimal duration
   \return #time_interval the interval */
  time_interval& set_min_duration(ossia::time_value);

  /*! get the #time_interval maximal duration
   \return const #TimeValue& maximal duration */
  const time_value& get_max_duration() const { return m_max; }

  /*! set the #time_interval maximal duration
   \param const #TimeValue& maximal duration
   \return #time_interval the interval */
  time_interval& set_max_duration(ossia::time_value);

  //! Where the interval may end during its current run, when that is decided
  //! while it plays: its nominal duration does not follow, unlike with
  //! set_min_duration and set_max_duration.
  void set_run_bounds(ossia::time_value min, ossia::time_value max) noexcept
  {
    m_min = min;
    m_max = max;
  }

  /*! get the event from where the #time_interval starts
   \return std::shared_ptr<#time_event> start event */
  time_event& get_start_event() const { return *m_start; }

  /*! get the event from where the #time_interval starts
   \return std::shared_ptr<#time_event> start event */
  time_event& get_end_event() const { return *m_end; }

  /*! change the event where the #time_interval starts, e.g. when an event is
   split or merged. The #time_interval goes from the next intervals of the
   previous event to those of the new one, in the order of their creation, and
   runs on if it is running.
   \details does not allocate if the new event has room: see
   #time_event::exchange_storage */
  void set_start_event(time_event&);

  /*! change the event where the #time_interval ends, likewise */
  void set_end_event(time_event&);

  /*! whether the #time_interval was started: the status of its start event, or,
   if it came from another event, of that one until the status of its event
   changes. What it went through does not depend on where it is moved after. */
  time_event::status get_start_status() const noexcept;

  //! Rank among all those created in the process, as in #time_sync
  [[nodiscard]] uint64_t creation_index() const noexcept { return m_creation_index; }

  /*! add a #TimeProcess
   \details it also stores the #TimeProcess's start and end #States into the
   #time_interval's start and end #time_events
   \param std::shared_ptr<#TimeProcess> to insert */
  void add_time_process(std::shared_ptr<time_process>);

  /*! remove a #TimeProcess
   \details it also removes the #TimeProcess's start and end #States from the
   #time_interval's start and end #time_events
   \param std::shared_ptr<#TimeProcess> to insert */
  void remove_time_process(time_process*);

  void reserve_processes(std::size_t sz);

  /*! get time processes attached to the #time_interval
   \return #Container<#TimeProcess> */
  const std::vector<std::shared_ptr<time_process>>& get_time_processes() const
  {
    return m_processes;
  }

  bool running() const noexcept { return m_running; }
  void cleanup();
  //! The interval's own mute: its node and its processes are muted when it
  //! is, or when the scenario holding it is.
  void mute(bool);
  //! The mute of the scenario that holds the interval.
  void mute_from_parent(bool);
  //! The scenario that holds the interval is bypassed: the interval and what
  //! it plays fade out and no longer run.
  void bypass_from_parent(bool);

#if defined(OSSIA_SCENARIO_DATAFLOW)
  void set_tempo_curve(std::optional<tempo_curve> curve);
#endif
  void set_time_signature_map(std::optional<time_signature_map> map);

  //! Something reads the dates of this interval's node (a recording timed on
  //! it): the node gets its tokens even without a process
  void add_observer() noexcept { m_observers++; }
  void remove_observer() noexcept
  {
    if(m_observers > 0)
      m_observers--;
  }
  void set_quarter_duration(double tu);

#if defined(OSSIA_EXECUTION_LOG)
  std::string name;
#endif

  bool graphal{};

  //! The scenes of this interval. They can only be installed or removed between
  //! two ticks.
  void set_scene_clock(std::shared_ptr<ossia::scene_clock> clock) noexcept;
  //! The scenes of the closest parent that has some, used when this interval
  //! has none of its own.
  void set_parent_scene_clock(std::shared_ptr<ossia::scene_clock> clock) noexcept
  {
    m_parentScenes = std::move(clock);
  }
  [[nodiscard]] const std::shared_ptr<ossia::scene_clock>& scene_clock() const noexcept
  {
    return m_scenes ? m_scenes : m_parentScenes;
  }
  [[nodiscard]] bool has_own_scenes() const noexcept { return bool(m_scenes); }

  //! In a scenario playing its exclusive groups, starting this interval stops
  //! the running ones of the same group. -1: in no group.
  int exclusive_group{-1};

  //! How many times the interval started since the last reset_runs().
  int64_t runs() const noexcept { return m_runs; }
  void reset_runs() noexcept { m_runs = 0; }

private:
  time_interval(const time_interval&) = delete;
  time_interval(time_interval&&) = delete;
  time_interval& operator=(const time_interval&) = delete;
  time_interval& operator=(time_interval&&) = delete;

  /*! get a #State from the interval depending on its date
   \details the returned #State is made of as many as sub States for each
   TimeProcess the #time_interval manages
   \details don't call state when the #time_interval is not running
   \return std::shared_ptr<#State> */
  void state(ossia::time_value from, ossia::time_value to);
  //! For the intervals that have scenes or processes that follow them.
  void state_with_scenes(const ossia::token_request& tok);
  void update_scene_tick() noexcept;

  time_signature
  signature(time_value date, const ossia::token_request& parent_request) const noexcept;
  double
  tempo(time_value date, const ossia::token_request& parent_request) const noexcept;
  double tempo(time_value date) const noexcept;

  void tick_impl(
      ossia::time_value old_date, ossia::time_value new_date, ossia::time_value offset,
      const ossia::token_request& parent_request);

  //! An offset is produced in the parent's frame but consumed in ours.
  ossia::time_value
  to_local_offset(ossia::time_value offset, double factor) const noexcept;

  //! Consume the accumulated fraction and return the whole flicks to advance.
  int64_t take_step(double exact) noexcept;

  static uint64_t next_creation_index() noexcept;

  std::vector<std::shared_ptr<time_process>> m_processes;
  time_interval::exec_callback m_callback;

  const uint64_t m_creation_index;
  time_event* m_start{};
  time_event* m_end{};

  time_value m_nominal{};
  time_value m_min{};
  time_value m_max{};

  time_value m_date{};
  time_value m_offset{}; /// the date the clock will run from
  time_value m_repeatBegin{};
  time_value m_repeatLength{};
  int64_t m_runs{};

  time_value m_tick_offset{}; /// offset in the current tick

  /// The samples of the audio buffer the current tick covers, as decided by
  /// the caller of the tick; forwarded into the tokens handed to processes.
  int32_t m_tick_start_sample{-1};
  int32_t m_tick_length_sample{-1};

  double m_current_tempo{};

  time_signature_map m_timeSignature{};
#if defined(OSSIA_SCENARIO_DATAFLOW)
  tempo_curve m_tempoCurve{};
#endif

  ossia::quarter_note m_musical_start_last_signature{};

  ossia::quarter_note m_musical_start_last_bar{};
  ossia::quarter_note m_musical_start_position{};

  ossia::quarter_note m_musical_end_last_bar{};
  ossia::quarter_note m_musical_end_position{};

  double m_speed{1.}; /// tick length is multiplied by this
  double m_date_residue{}; /// sub-flick part of the advance, carried to the next tick
  double m_globalSpeed{1.};
  double m_parentSpeed{1.};
  //! speed_in() for a seek, which may come before any tick
  [[nodiscard]] double moved_speed() const noexcept;
  time_signature m_current_signature{};
  double m_quarter_duration{ossia::quarter_duration<double>};
  bool m_running{false};
  //! Started or moved since the last token: the next one says so.
  bool m_discontinuity{false};

  void end_run();
  //! Whether the tick had to be cut at the transport that was asked: it is then done
  bool tick_with_transport(
      ossia::time_value old_date, ossia::time_value new_date, ossia::time_value offset,
      const ossia::token_request& parent_request);
  void send_reached(int32_t sample);
  void forget_reached() noexcept;
  //! The states at the position of a seek, and which seek. Sent by the next tick.
  std::vector<ossia::seek_state> m_reached;
  uint64_t m_reached_serial{};
  bool m_self_muted{false};
  bool m_parent_muted{false};
  bool m_hasTempo{false};
  bool m_hasSignature{false};
  bool m_sceneTick{false}; /// it has scenes, or processes that follow some
  bool m_carried{false};
  struct asked_transport
  {
    ossia::time_value date{};
    double rate{};
    bool pending{};
  };
  asked_transport m_asked;
  //! If it is not the one of m_start
  std::optional<time_event::status> m_start_status;
  int m_observers{};
  std::shared_ptr<ossia::scene_clock> m_scenes;
  std::shared_ptr<ossia::scene_clock> m_parentScenes;
};
}
