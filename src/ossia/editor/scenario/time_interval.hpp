#pragma once
#include <atomic>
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
#include <ossia/editor/scenario/time_signature.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <smallfun.hpp>

#include <memory>

/**
 * \file time_interval.hpp
 */
namespace ossia
{
struct token_request;
class time_event;
class time_process;
class graph_node;

using time_signature_map = ossia::flat_map<ossia::time_value, time_signature>;

#if defined(OSSIA_SCENARIO_DATAFLOW)
using tempo_curve = ossia::curve<int64_t, double>;
#endif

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
public:
#if defined(OSSIA_SCENARIO_DATAFLOW)
  const std::shared_ptr<ossia::graph_node> node;
#endif

  auto get_date() const noexcept { return m_date; }
  auto get_offset() const noexcept { return m_offset; }
  double get_internal_speed() const noexcept { return m_speed; }

  double get_speed(time_value date) const noexcept;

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

  void set_speed(double g) noexcept { m_speed = g; }

  void set_parent_speed(double sp) noexcept { m_parentSpeed = sp; }

  //! A follower drives this interval: it owns the speed factor, and the
  //! Tempo process's Speed and Position inlets are ignored
  void set_driven(bool d) noexcept
  {
    m_driven = d;
    m_drive_speed = 1.;
  }
  [[nodiscard]] bool driven() const noexcept { return m_driven; }
  //! While driven: multiplies the interval's own speed
  void set_drive_speed(double s) noexcept { m_drive_speed = s; }
  [[nodiscard]] double drive_speed() const noexcept { return m_driven ? m_drive_speed : 1.; }
  //! Something else tried to drive the interval while it was driven: the
  //! Speed or Position inlet, or a second follower
  void note_drive_conflict() noexcept
  {
    m_drive_conflicts.fetch_add(1, std::memory_order_relaxed);
  }
  //! How many times that happened; any thread
  [[nodiscard]] uint64_t drive_conflicts() const noexcept
  {
    return m_drive_conflicts.load(std::memory_order_relaxed);
  }
  //! How many times transport() or offset() moved the interval
  [[nodiscard]] uint64_t relocations() const noexcept { return m_relocations; }
  [[nodiscard]] double get_parent_speed() const noexcept { return m_parentSpeed; }
  [[nodiscard]] bool has_tempo_curve() const noexcept { return m_hasTempo; }
  //! Quarter notes from the start, at the current date
  [[nodiscard]] double quarters() const noexcept
  {
    return double(m_date.impl) / m_quarter_duration;
  }
  [[nodiscard]] double quarter_duration() const noexcept { return m_quarter_duration; }
  //! The tempo the curve, or the Tempo inlet, gives at `date`
  [[nodiscard]] double tempo_at(time_value date) const noexcept { return tempo(date); }
  //! Seconds of real time from the interval's start to `date`, through its tempo
  [[nodiscard]] double physical_seconds(time_value date) const noexcept;
  //! The date reached after `seconds` of real time from the interval's start
  [[nodiscard]] time_value date_at_physical(double seconds) const noexcept;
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

  /*! sets a new callback for the interval
    \param #time_interval::ExecutionCallback to use to be notified at each
    step
    */
  void set_callback(exec_callback);
  void set_callback(smallfun::function<void(bool, ossia::time_value), 32>);

  /*! get the #time_interval nominal duration
   \return const #TimeValue& nominal duration */
  const time_value& get_nominal_duration() const;

  /*! set the #time_interval duration
   \param const #TimeValue& duration
   \return #time_interval the interval */
  time_interval& set_nominal_duration(ossia::time_value);

  /*! get the #time_interval minimal duration
   \return const #TimeValue& minimal duration */
  const time_value& get_min_duration() const;

  /*! set the #time_interval minimal duration
   \param const #TimeValue& minimal duration
   \return #time_interval the interval */
  time_interval& set_min_duration(ossia::time_value);

  /*! get the #time_interval maximal duration
   \return const #TimeValue& maximal duration */
  const time_value& get_max_duration() const;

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
  time_event& get_start_event() const;

  /*! get the event from where the #time_interval starts
   \return std::shared_ptr<#time_event> start event */
  time_event& get_end_event() const;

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

  std::vector<std::shared_ptr<time_process>> m_processes;
  time_interval::exec_callback m_callback;

  time_event& m_start;
  time_event& m_end;

  time_value m_nominal{};
  time_value m_min{};
  time_value m_max{};

  time_value m_date{};
  time_value m_offset{}; /// the date the clock will run from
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
  //! Physical seconds at each whole second of date, to the end of the tempo curve
  std::vector<double> m_physical;
  double m_tempoAfterCurve{ossia::root_tempo};
#endif

  ossia::quarter_note m_musical_start_last_signature{};

  ossia::quarter_note m_musical_start_last_bar{};
  int64_t m_musical_start_bar_index{};
  ossia::quarter_note m_musical_start_position{};

  ossia::quarter_note m_musical_end_last_bar{};
  ossia::quarter_note m_musical_end_position{};

  double m_speed{1.}; /// tick length is multiplied by this
  double m_drive_speed{1.};
  uint64_t m_relocations{};
  bool m_driven{false};
  std::atomic<uint64_t> m_drive_conflicts{};
  double m_date_residue{}; /// sub-flick part of the advance, carried to the next tick
  double m_globalSpeed{1.};
  double m_parentSpeed{1.};
  time_signature m_current_signature{};
  double m_quarter_duration{ossia::quarter_duration<double>};
  bool m_running{false};
  bool m_self_muted{false};
  bool m_parent_muted{false};
  bool m_hasTempo{false};
  bool m_hasSignature{false};
  int m_observers{};
};
}
