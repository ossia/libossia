#pragma once
#include <ossia/detail/config.hpp>

#include <ossia/dataflow/graph/small_graph.hpp>
#include <ossia/detail/flat_map.hpp>
#include <ossia/detail/flat_set.hpp>
#include <ossia/detail/pod_vector.hpp>
#include <ossia/detail/ptr_container.hpp>
#include <ossia/detail/ptr_set.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <functional>

#include <boost/graph/adjacency_list.hpp>

#include <ankerl/unordered_dense.h>

namespace ossia
{
class time_event;
class time_interval;

//! Orders time syncs by creation rather than by address: the order in which a
//! scenario goes through them is then the same from one run to the next.
struct sync_compare
{
  bool operator()(const time_sync* lhs, const time_sync* rhs) const noexcept
  {
    return lhs->creation_index() < rhs->creation_index();
  }
};

using interval_set = ossia::flat_set<time_interval*>;
using sync_set = ossia::flat_set<time_sync*, sync_compare>;
using small_sync_vec = ossia::small_vector<time_sync*, 4>;
using small_event_vec = std::vector<time_event*>;
struct overtick
{
  ossia::time_value min;
  ossia::time_value max;
  ossia::time_value offset;

  //! The sample of the audio buffer the cut was taken at: whatever follows
  //! the sync starts writing there. -1 when the tick carried no sample span.
  int32_t start_sample{-1};
};
using overtick_map = ossia::flat_map<time_sync*, overtick, sync_compare>;

class scenario;
using scenario_graph_vertex = time_sync*;
using scenario_graph_edge = time_interval*;

using scenario_graph_t = boost::adjacency_list<
    boost::smallvecS, boost::smallvecS, boost::undirectedS, scenario_graph_vertex,
    scenario_graph_edge>;

inline void
remove_vertex(typename scenario_graph_t::vertex_descriptor v, scenario_graph_t& g)
{
  typedef typename scenario_graph_t::directed_category Cat;
  g.removing_vertex(v, boost::graph_detail::iterator_stability(g.m_vertices));
  boost::detail::remove_vertex_dispatch(g, v, Cat());
}

/*
template <typename T, typename V>
using dense_ptr_map = ankerl::unordered_dense::map<
    T, V, EgurHash<std::remove_pointer_t<T>>, std::equal_to<T>,
    ossia::small_vector<std::pair<T, V>, 1024>>;
struct scenario_graph
{
  scenario& scenar;

  scenario_graph(scenario& sc);

  void add_vertice(scenario_graph_vertex timeSync);
  void add_edge(scenario_graph_edge itv);
  void remove_vertice(scenario_graph_vertex timeSync);
  void remove_edge(scenario_graph_edge itv);

  void reset_component(ossia::time_sync& sync) const;

private:
  void recompute_maps();
  void update_components_cache() const;
  scenario_graph_t graph;
  mutable ossia::int_vector m_components_cache;
  mutable bool dirty = false;
  ossia::dense_ptr_map<const time_sync*, scenario_graph_t::vertex_descriptor> vertices;
  ossia::dense_ptr_map<const time_interval*, scenario_graph_t::edge_descriptor> edges;

  std::vector<std::shared_ptr<ossia::time_sync>> to_disable_sync;
  std::vector<std::shared_ptr<ossia::time_interval>> to_disable_itv;
};  */

//! What starting an interval does to the others.
enum class scenario_execution_mode : uint8_t
{
  parallel,        //!< nothing
  exclusive,       //!< every other component stops
  exclusive_groups //!< the running intervals of its exclusive group stop
};

//! How a requested stop ends an interval.
enum class interval_stop_mode : uint8_t
{
  stop,    //!< it stops, nothing after it starts
  finish,  //!< it ends there: its end sync fires and what follows plays
  loop_end //!< it finishes when it next reaches the end of its loop
};

//! What happened to an interval during a tick, for the ones watching.
struct scenario_execution_event
{
  enum kind_t : uint8_t
  {
    started, //!< launched, or reached from its start sync
    looped,  //!< started again through a graphal interval
    ended,   //!< reached its end
    stopped  //!< stopped before its end
  };
  time_interval* interval{};
  kind_t kind{};
  //! Where in the tick, in the scenario's time.
  ossia::time_value into{};
  int64_t runs{};
  //! Increases with each event of the scenario: a reader keeps the last one
  //! it saw.
  uint64_t seq{};
  //! The tick of the scenario it happened in, counted from its start.
  uint64_t tick{};
};

class OSSIA_EXPORT scenario final : public looping_process<scenario>
{
  friend class looping_process<scenario>;

public:
  scenario();
  ~scenario() override;

  /*! add a #time_interval and its #time_syncs into the scenario if they
   don't
   already be added
   \param std::shared_ptr<#time_interval> to add */
  void add_time_interval(std::shared_ptr<time_interval>);

  /*! remove a #time_interval from the scenario without removing any
   #time_sync
   \param std::shared_ptr<#time_interval> to remove */
  void remove_time_interval(const std::shared_ptr<time_interval>&);

  /*! add a #time_sync into the scenario if it is not already added
   \param std::shared_ptr<#time_sync> to add */
  void add_time_sync(std::shared_ptr<time_sync>);

  /*! remove a #time_sync from the scenario
   \param std::shared_ptr<#time_sync> to remove */
  void remove_time_sync(const std::shared_ptr<time_sync>&);

  /*! get the node from where the scenario starts
   \return std::shared_ptr<#time_sync> start node */
  const std::shared_ptr<time_sync>& get_start_time_sync() const;

  /*! get all TimeSyncs of the scenario
   \return #Container<#time_sync> */
  const ptr_container<time_sync>& get_time_syncs() const;

  /*! get all TimeIntervals of the scenario
   \return #Container<#time_interval> */
  const ptr_container<time_interval>& get_time_intervals() const;

  friend struct scenario_graph;
  void offset_impl(ossia::time_value) override;

  void state_impl(const ossia::token_request& req);
  //! In how many parts a buffer can be played, see next_cut(), with those of the
  //! scenarios that this one is in. A node takes at least
  //! graph_node::split_requests tokens in a buffer: a clip that plays through all
  //! the parts and loops in some has room.
  static constexpr int max_tick_parts = 8;

  void start() override;
  void stop() override;
  void pause() override;
  void resume() override;

  void transport_impl(ossia::time_value date) override;
  void held(const seek_frame&) override;
  //! A loop of the scenario process wraps: it plays again from `offset`, and
  //! keeps its pending requests, run counts and recorded events.
  void loop_impl(ossia::time_value offset);
  void loop_to(ossia::time_value date) override { loop_impl(date); }
  void mute_impl(bool) override;
#if defined(OSSIA_SCENARIO_DATAFLOW)
  void bypass_impl(bool) override;
#endif
  void mute_time_syncs();

  /*! Used to play an off-time interval,
   *  disregarding all the rules of the scenario.
   *  e.g. this is used when pressing the "play" button on a random interval in
   * score.
   */
  //! The requests below take an interval of this scenario: any other is
  //! ignored, and they return false.
  //!
  //! A launch at a grid point or after another interval takes the place of the
  //! launches the interval has waiting, and a stop without a date that of all
  //! its requests. Requests at a date are a schedule: those of one interval are
  //! all carried out, each at its date, however many fall in one buffer. A
  //! launch at a date drops the ones asked before for the same date or a later
  //! one, and a stop at a date ends the last launch asked before it. To move a
  //! launch to a later date, cancel it first.

  //! Starts the interval at the next point of the `ratio` grid, `from` into it.
  bool request_start_interval(
      ossia::time_interval&, double ratio = 0.0, ossia::time_value from = {},
      ossia::time_interval* legato = nullptr);
  /*! Used to stop an interval,
   *  disregarding all the rules of the scenario.
   *  e.g. this is used when pressing the "stop" button on a random interval in
   * score.
   */
  bool request_stop_interval(
      ossia::time_interval&, double ratio = 0.0,
      interval_stop_mode mode = interval_stop_mode::stop);

  //! Starts the interval when the scenario reaches `date` (at once if it is
  //! past), from `from` into the interval.
  bool request_start_interval_at(
      ossia::time_interval&, ossia::time_value date, ossia::time_value from = {},
      ossia::time_interval* legato = nullptr);
  //! Starts the interval when `after` reaches its end, at that point of the
  //! tick. Stopping `after` before its end drops the request: a cue stopped
  //! by hand does not follow.
  bool request_start_interval_after(
      ossia::time_interval&, ossia::time_interval& after, ossia::time_value from = {});
  bool request_stop_interval_at(
      ossia::time_interval&, ossia::time_value date,
      interval_stop_mode mode = interval_stop_mode::stop);

  //! Fades the interval in or out over `fade` when its pending start or stop
  //! happens: a stop then happens at the end of the fade.
  void set_request_fade(ossia::time_interval&, ossia::time_value fade);

  //! Forgets the start and stop requests of the interval not yet carried out.
  void cancel_interval_requests(ossia::time_interval&);
  //! Forgets every start and stop request not yet carried out.
  void cancel_requests();
  [[nodiscard]] bool start_pending(const ossia::time_interval&) const noexcept;
  [[nodiscard]] bool stop_pending(const ossia::time_interval&) const noexcept;
  //! Whether the interval is one of this scenario's.
  [[nodiscard]] bool owns(const ossia::time_interval&) const noexcept;

  void set_execution_mode(scenario_execution_mode m) noexcept;
  [[nodiscard]] scenario_execution_mode execution_mode() const noexcept { return m_mode; }

  //! When on, what happens to the intervals is recorded; off by default.
  //! With `retain_ticks` 0 the events stay until clear_execution_events();
  //! otherwise only those of the last `retain_ticks` ticks are kept, so that
  //! readers can share them, each remembering the last `seq` it read.
  void set_record_events(bool b, uint64_t retain_ticks = 0) noexcept
  {
    m_record_events = b;
    m_retain_ticks = retain_ticks;
  }
  [[nodiscard]] bool records_events() const noexcept { return m_record_events; }
  //! Called on the execution thread with each event of an interval, whether
  //! events are recorded or not: what the GUI shows of the intervals follows
  //! it.
  std::function<void(const scenario_execution_event&)> on_interval_event;
  //! The current tick, as `scenario_execution_event::tick` counts them.
  [[nodiscard]] uint64_t event_tick() const noexcept { return m_event_tick; }
  [[nodiscard]] const std::vector<scenario_execution_event>&
  execution_events() const noexcept
  {
    return m_events;
  }
  void clear_execution_events() noexcept { m_events.clear(); }

  small_sync_vec get_roots() const noexcept;

  void reset_subgraph(
      const ptr_container<time_sync>&, const ptr_container<time_interval>&,
      time_sync& root);

  ossia::time_value last_date() const noexcept { return m_last_date; }

  //! Between its start and its stop. A launch asked outside of them waits
  //! for the next start.
  bool running() const noexcept { return m_running; }

  void set_exclusive(bool excl) noexcept;
  bool exclusive(bool excl) const noexcept;

private:
  void update_roots();
  void stop_all_intervals();
  //! After a seek: stops what no longer plays, and tells what now does.
  void stop_no_longer_running(const interval_set& before, const interval_set& after);
  //! Stops an interval on a seek: in the scenarios it holds as well, only
  //! what plays is stopped.
  void stop_on_seek(time_interval& itv);
  void prepare_offset();
  //! The two below take a date of the content.
  void offset_to(ossia::time_value date);
  void transport_to(ossia::time_value date);
  [[nodiscard]] ossia::time_value position_at(ossia::time_value date) const noexcept;
  //! Tells the seek going on what was played before `date`. What plays there
  //! does it when it is moved.
  void held_before(const seek_frame& f);
  //! Whether nothing is left to play at this position but the end
  bool ends_at(const time_interval& itv, time_value position) const noexcept;
  void held_in_pass(const seek_frame& pass, bool with_running);
  void find_happened(time_sync& sync, const seek_frame& pass);
  bool happens_next(time_sync& sync) const noexcept;
  void sent_by_seek(time_event& ev) noexcept;
  [[nodiscard]] bool happened(const time_event&) const noexcept;
  //! When a later start of its group stopped the interval, if it did
  [[nodiscard]] time_value replaced_at(const time_interval& itv) const noexcept;
  //! In exclusive groups: whether a later start of the group stopped `itv`
  //! before the date of a seek, as playing up to there would have.
  [[nodiscard]] bool replaced_in_group(const time_interval& itv) const noexcept;
  void make_rigid(time_interval& itv, time_value min, time_value max);
  void restore_durations();
  ossia::time_value m_last_date{ossia::Infinite};
  bool m_looping{};
  bool m_seeking{};
  bool m_running{};
  //! See time_event::seek_mark
  uint64_t m_seek_mark{};

  //! Durations overridden by an offset, restored on the next offset or stop.
  struct saved_durations
  {
    time_value min;
    time_value max;
  };
  ossia::flat_map<time_interval*, saved_durations> m_offset_durations;

  ptr_container<time_interval> m_intervals;
  ptr_container<time_sync> m_nodes; // list of all TimeSyncs of the scenario
                                    // (the first is the start node)

  interval_set m_runningIntervals;
  sync_set m_waitingNodes;
  small_sync_vec m_rootNodes;
  small_event_vec m_pendingEvents;
  small_event_vec m_maxReachedEvents;
  overtick_map m_overticks; // used as cache
  //! The syncs an interval got to exactly at the end of what it played: where in
  //! the tick, and that sample. Used as cache.
  struct reached_sync
  {
    const time_sync* sync{};
    ossia::time_value into{};
    int32_t sample{};
  };
  std::vector<reached_sync> m_reached_at_end;
  // Where, in this tick, the intervals before a sync all passed their min:
  // used when that sync fires without any interval reaching its max (no
  // trigger, a trigger, an expression), so what follows starts at that point
  // instead of on the next tick.
  overtick_map m_ready_overticks; // used as cache
  //! What a sync starts, in the tick: reused, as it is filled on every firing
  interval_set m_started;
  //! Launched by hand while the intervals before them played: the end of
  //! those does not start them again
  interval_set m_launched;
  // Syncs that already handed such a remainder on in this tick, and how
  // much: a loop comes back to its sync with less each time, one that takes
  // no time does not and waits for the next tick.
  ossia::flat_map<time_sync*, time_value> m_ready_cascaded; // used as cache
  // What the syncs of a cascade had left to hand on, used as cache
  std::vector<std::pair<time_sync*, overtick>> m_consumed_overticks;
  std::vector<std::pair<time_sync*, time_value>> m_handed_ticks;
  ossia::flat_map<time_interval*, time_value> m_itv_end_map;
  sync_set m_retry_syncs; // used as cache
  sync_set m_endNodes;    // used as cache

  // Backward playback support
  overtick_map m_backward_overticks;
  sync_set m_startNodes;
  sync_set m_startNodesToProcess; // used as cache
  // scenario_graph m_sg;    // used as cache

  sync_set m_component_visit_cache;
  sync_set m_reset_syncs; // used as cache
  std::vector<ossia::time_sync*> m_component_visit_stack;

  bool m_exclusive{};
  scenario_execution_mode m_mode{scenario_execution_mode::parallel};
  bool m_record_events{};
  uint64_t m_retain_ticks{};
  uint64_t m_event_seq{};
  uint64_t m_event_tick{};
  //! Where the part of the tick that is played begins
  ossia::time_value m_part_start{};
  bool m_ticking{};
  uint64_t m_buffer{};
  uint64_t m_tick_count{};
  //! What plays this one, how often this buffer was cut here, and by what is in
  //! it at most
  scenario* m_outer{};
  int m_cuts{};
  int m_inner_cuts{};
  [[nodiscard]] bool has_room_for_part() const noexcept;
  void count_part() noexcept;
  void play_tick(const ossia::token_request& tk);
  //! Ends and loops are handled after the requests of a tick. When one comes
  //! before a request, the tick is played in parts that begin at the requests:
  //! where to cut it next, 0 for nowhere. In exclusive groups, also at the ends:
  //! what starts there stops the others of its group.
  [[nodiscard]] ossia::time_value
  next_cut(const ossia::token_request& tk) const noexcept;
  //! How long an interval that something follows plays from one of its dates
  //! until its end, in the time of the scenario; infinite if it is not known.
  [[nodiscard]] ossia::time_value time_to_end(
      const time_interval& itv, ossia::time_value from,
      const ossia::token_request& tk) const noexcept;
  [[nodiscard]] static bool ends_at_min(const time_interval& itv) noexcept;
  //! Sets where the quantized ends that are asked for are, for next_cut().
  void quantify_ends(const ossia::token_request& tk) noexcept;
  std::vector<scenario_execution_event> m_events;
  void record(
      time_interval& itv, scenario_execution_event::kind_t kind,
      ossia::time_value into = {});
  //! The two things that it does: the requests which this fulfils or cancels,
  //! and telling who watches.
  void update_requests(
      time_interval& itv, scenario_execution_event::kind_t kind, ossia::time_value into);
  void tell(
      time_interval& itv, scenario_execution_event::kind_t kind, ossia::time_value into);

  //! Intervals asked to finish at a date: their durations until they end.
  ossia::flat_map<time_interval*, std::pair<time_value, time_value>> m_finishing;
  void finish_at(time_interval& itv, time_value date);
  void restore_finished(time_interval& itv);

  // Used to start intervals off-time
  struct quantized_interval
  {
    ossia::time_interval* interval{};
    double quantization_ratio{};
    ossia::time_value from{};
    //! A date in the scenario, used instead of the ratio when set.
    ossia::time_value date{ossia::Infinite};
    interval_stop_mode mode{};
    //! Starts where this interval is when the launch happens, modulo the
    //! launched one's duration, instead of at `from`.
    ossia::time_interval* legato{};
    //! Starts when this interval ends, instead of at a date or grid point.
    ossia::time_interval* after{};
    //! A start fades in over this long, a stop fades out over this long
    //! before the interval stops; in the scenario's time.
    ossia::time_value fade{};
    //! A stop whose fade out has begun, or that replaced one: the interval
    //! plays on, fading.
    bool fading_out{};
    //! Order of arrival, unique.
    uint64_t seq{};
    //! The seq of the pending launch a stop ends; 0 for the current run.
    uint64_t of_launch{};
    operator ossia::time_interval*() const noexcept { return interval; }
  };
  //! Where in the tick a request falls, if it does
  [[nodiscard]] static std::optional<ossia::time_value> request_point(
      const quantized_interval& q, const ossia::token_request& tk,
      ossia::time_value tick_start) noexcept;

  ossia::small_vector<quantized_interval, 2> m_itv_to_start;
  //! In exclusive groups, a launch at a grid point takes the place of those
  //! its group already has waiting for one. Launches at a date or after
  //! another interval are a schedule: they stay.
  void replace_group_starts(const time_interval& itv);
  //! The launches and stops that fall in the current tick, and where.
  struct due_request
  {
    //! Of a stop, only the interval and seq are used: it stays in
    //! m_itv_to_stop, from where what happens before it may remove it.
    quantized_interval request;
    ossia::time_value into{};
    //! Among those at the same point: the launches, the stops, then what was
    //! asked again of the same intervals.
    int phase{};
    bool stop{};
  };
  std::vector<due_request> m_due;
  void add_due(const quantized_interval& q, ossia::time_value into, bool stop);
  void sort_due(std::size_t from) noexcept;
  uint64_t m_request_seq{};
  void add_start(quantized_interval q);
  void add_stop(quantized_interval q);
  //! Drops the pending launches of `itv` that verify the predicate, with the
  //! stops asked of them.
  template <typename F>
  void drop_starts(const time_interval& itv, F&& pred);
  struct late_start
  {
    time_interval* interval{};
    ossia::time_value into{};
  };
  //! Intervals launched inside the current tick.
  std::vector<late_start> m_late_starts;
  std::vector<time_interval*> m_running_in;    // used as cache
  std::vector<time_interval*> m_group_members; // used as cache
  //! Requests waiting on an interval that ended in this tick, and where.
  ossia::small_vector<std::pair<quantized_interval, ossia::time_value>, 2> m_follows;
  ossia::small_vector<quantized_interval, 2> m_itv_to_stop;
  //! Stops carried out in this tick on an interval between two of its loops,
  //! and where: the loop that comes back at that point does not restart it.
  ossia::small_vector<std::pair<ossia::time_interval*, ossia::time_value>, 2>
      m_stopped_between_loops;
  //! See time_interval::stop_to_loop. Empty between two ticks.
  ossia::small_vector<ossia::time_interval*, 2> m_to_loop;
  [[nodiscard]] bool
  stopped_between_loops(const time_interval& itv, ossia::time_value into) const noexcept
  {
    for(const auto& [stopped, at] : m_stopped_between_loops)
      if(stopped == &itv && at == into)
        return true;
    return false;
  }
  //! A fading stop dropped before its end leaves its interval playing: at
  //! full gain again, not silent.
  static void abandon(const quantized_interval& stop) noexcept;
  //! The same for a stop dropped from outside the scenario's tick, by a
  //! script or the GUI: the node of the interval may be running on another
  //! thread then, and its fade is only cleared in the next tick or stop.
  void abandon_later(const quantized_interval& stop);
  void clear_abandoned_fades() noexcept;
  //! What `itv` waited for has ended in this tick, but the request for it to
  //! start then is dropped. Of all for null.
  void drop_follows(const time_interval* itv) noexcept;
  ossia::small_vector<ossia::time_interval*, 4> m_abandoned_fades;
  //! A new stop takes the place of the interval's requests. Returns whether
  //! a fade out was in progress: it goes on, the new stop starts from it.
  bool replace_stop(time_interval& itv);
  //! The same for the stops of one launch, or of the current run.
  bool replace_stop_of(const time_interval& itv, uint64_t launch);
  [[nodiscard]] bool fading_out(const time_interval& itv) const noexcept;

  void make_happen(
      time_event& event, interval_set& started, interval_set& stopped,
      ossia::time_value tick_offset, const ossia::token_request& tok);

  //! The sample of the buffer an event at `tick_offset` falls on, or -1.
  [[nodiscard]] int32_t sample_of(
      const time_event& event, ossia::time_value tick_offset,
      const ossia::token_request& tok) const noexcept;

  void make_dispose(
      time_event& event, interval_set& stopped, ossia::time_value tick_offset,
      const ossia::token_request& tok);
  //! It ends at an event, and not because it was asked to stop
  void end_reached(
      time_interval& itv, const time_event& event, ossia::time_value tick_offset,
      const ossia::token_request& tok);

  sync_status process_this(
      time_sync& node, small_event_vec& pendingEvents, small_event_vec& maxReachedEvents,
      interval_set& started, interval_set& stopped, ossia::time_value tick_offset,
      const token_request& tok);

  sync_status trigger_sync(
      time_sync& node, small_event_vec& pending, small_event_vec& maxReachedEv,
      interval_set& started, interval_set& stopped, ossia::time_value tick_offset,
      const token_request& req, bool maxReached);

  sync_status process_this_musical(
      time_sync& node, small_event_vec& pendingEvents, small_event_vec& maxReachedEvents,
      ossia::time_value tick_offset, const token_request& tok) noexcept;

  sync_status trigger_sync_musical(
      time_sync& node, small_event_vec& maxReachedEvents, ossia::time_value tick_offset,
      const token_request& req, bool maxReached) noexcept;

  sync_status
  quantify_time_sync(time_sync& sync, const ossia::token_request& tk) noexcept;

  sync_status
  trigger_quantified_time_sync(time_sync& sync, bool& maximalDurationReached) noexcept;

  //! [start_sample; end_sample[ is the window of the audio buffer this
  //! dispatch stands for; when the interval ends inside it, the cut is
  //! decided here, in samples, and everything after the sync starts from it.
  //! `rest` is what the tick still holds after this dispatch, when it stops
  //! short of the end of the tick.
  void run_interval(
      ossia::time_interval& interval, const ossia::token_request& tk,
      const time_value& tick_ms, ossia::time_value tick, ossia::time_value offset,
      int32_t start_sample, int32_t end_sample, ossia::time_value rest = {});

  //! A sync with no trigger or condition: it fires once its intervals reach
  //! their min, at a point known to the sample, as a max is
  static bool fires_by_itself(time_sync& sync) noexcept;

  //! Stops a running interval at `into` in the tick, with a fade out.
  void stop_interval(ossia::time_interval& itv, ossia::time_value into = {});
  void reset_component(ossia::time_sync& n, ossia::time_value into = {});
  //! In exclusive groups: `itv` starts, so the other running members of its
  //! group stop at `into`. A member alone in its component takes the whole
  //! component back to waiting, so that its trigger starts it again; one
  //! sharing it with other intervals, or with `itv`, stops alone.
  void stop_group_members(ossia::time_interval& itv, ossia::time_value into);
  //! The members of groups started in this tick, and where: once it is played,
  //! the first one in the order of decides() stops the others of its group.
  struct group_start
  {
    ossia::time_interval* interval{};
    ossia::time_value into{};
    bool launched{};
  };
  ossia::small_vector<group_start, 4> m_cascade_group_starts;
  [[nodiscard]] bool decides(const group_start& a, const group_start& b) const noexcept;
  //! Which of two members that start at the same date plays: the one whose sync
  //! was made first, then the one added to the scenario first.
  [[nodiscard]] bool
  goes_first(const time_interval& a, const time_interval& b) const noexcept;
  [[nodiscard]] bool
  replaces(const time_interval& other, const time_interval& itv) const noexcept;
  void reset_all_components_except(ossia::time_sync& n, ossia::time_value into = {});
  //! The syncs connected to n through intervals, n included. Valid until the
  //! next call, or the next reset.
  const sync_set& component_of(ossia::time_sync& n);

  void state_impl_backward(const ossia::token_request& tk, time_value tick_amount);
  void run_interval_backward(
      ossia::time_interval& interval, const ossia::token_request& tk,
      const time_value& tick_ms, ossia::time_value tick, ossia::time_value offset,
      int32_t start_sample, int32_t end_sample);
};
}
