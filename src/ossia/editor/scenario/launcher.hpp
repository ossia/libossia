#pragma once
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/detail/config.hpp>
#include <ossia/detail/lockfree_queue.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/detail/triple_buffer.hpp>
#include <ossia/editor/scenario/clip.hpp>
#include <ossia/editor/scenario/launch_trigger.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/time_process.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

/**
 * \file launcher.hpp
 */
namespace ossia
{
struct execution_state;
class launcher;

//! What pressing and releasing a clip does.
enum class launch_mode : uint8_t
{
  trigger,  //!< a press starts it; one that plays goes on
  toggle,   //!< a press starts it, the next one stops it
  gate,     //!< it plays while it is held
  retrigger //!< a press starts it from its beginning, even if it plays
};

//! What comes after a clip.
enum class follow_kind : uint8_t
{
  none,
  stop,
  next,     //!< the next clip of the lane, then the first
  previous, //!< the previous clip of the lane, then the last
  first,
  last,
  random, //!< another clip of the lane
  clip    //!< a given one
};

struct launch_settings
{
  //! Musical rate a launch waits for, as in token_request. 0: no wait.
  double rate{};
  //! A launch less than this after a point of its grid does not wait: it starts
  //! as if it had been on time. In seconds.
  double late_tolerance{};
  //! In [0; 1]
  double follow_chance{1.};
  //! The follow action comes after that many passes, or when the clip ends.
  int32_t follow_loops{1};
  int32_t follow_clip{-1};
  launch_mode mode{launch_mode::trigger};
  follow_kind follow{follow_kind::none};
  //! Waits for the end of the pass of what plays in the lane instead.
  bool at_clip_end{};
  //! Starts where the clip it replaces is, instead of at its beginning.
  bool legato{};

  friend bool operator==(const launch_settings&, const launch_settings&) noexcept
      = default;
};

struct launcher_clip
{
  //! Null while its nodes are not made: it cannot be launched.
  std::shared_ptr<ossia::clip> player;
  //! What launches it besides, if anything
  std::shared_ptr<launch_trigger> trigger;
  //! Null when it has no condition and no trigger. A launch waits for the trigger
  //! at its start, and what plays goes on until then. With one at its end, it goes
  //! on until it comes, and what follows it only happens there.
  //!
  //! When the condition at its start is false, what
  //! launches it does nothing, but that what it follows ends. When the one at its
  //! end is, what follows it does not happen.
  std::shared_ptr<clip_ends> ends;
  clip_settings settings;
  launch_settings launch;
  std::string name;
  int32_t id{-1};
  //! Id of the scene which starts it
  int32_t scene{-1};
};

//! When a clip would have been launched to be where it is, in the time of the launcher
struct clip_place
{
  int64_t since{};
  //! What plays in the lane: the launch it comes from, whatever was replaced since
  int64_t launch{};
};

//! What a lane does, as of the last tick. Dates are in the time of the launcher.
struct lane_status
{
  enum wait_t : uint8_t
  {
    nothing,
    start,
    stop
  };
  //! In the pass being played. The length is the one of the first pass: after
  //! it, what comes before the loop is not played again.
  int64_t position{};
  int64_t length{};
  //! Of what plays or is over
  int64_t since{};
  int64_t launch{};
  //! Since the launch
  int64_t elapsed{};
  //! Until what waits happens; -1 when it cannot be known.
  int64_t wait{-1};
  int32_t playing{-1};
  int32_t waiting{-1};
  //! What replaced another one while it played, and came to its end since
  int32_t over{-1};
  //! Passes played since the clip was launched
  int32_t passes{};
  wait_t waits{nothing};

  friend bool operator==(const lane_status&, const lane_status&) noexcept = default;
};
using lane_feedback = ossia::triple_buffer<lane_status>;

struct launcher_lane
{
  std::string name;
  //! Read by one thread
  std::shared_ptr<lane_feedback> feedback;
  //! What its clips go through before the node of the launcher, if any. The
  //! launcher only asks it to run.
  ossia::node_ptr node;
  double gain{1.};
  int32_t id{-1};
  //! Its clips are not started nor stopped by the scenes.
  bool ignores_scenes{};
};

struct launcher_request
{
  enum kind_t : uint8_t
  {
    press,   //!< what its mode says
    release, //!< only means something for a gate
    start,   //!< whatever its mode
    stop,    //!< the clip, if it plays or waits
    stop_lane,
    stop_all
  };
  //! Instead of the one of the clip, or of the launcher for the stops. Below 0:
  //! unchanged.
  double rate{-1.};
  int32_t clip{-1};
  int32_t lane{-1};
  //! Where in the current buffer. -1: before the buffer.
  int32_t sample{-1};
  kind_t kind{press};
};

/**
 * @brief The clips a launcher plays.
 *
 * Built away from the audio thread, then given to the launcher as a whole.
 */
class OSSIA_EXPORT launcher_content
{
public:
  //! In user order, lanes and scenes first.
  void add(launcher_lane);
  void add_scene(int32_t id, std::string name);
  void add(int32_t lane, launcher_clip);
  //! The lane plays on when this scene starts, although it has no clip there.
  void keep(int32_t lane, int32_t scene);
  //! If `clip` is not there anymore while it plays, `by` starts at once in its
  //! place.
  void replace(int32_t clip, int32_t by);
  //! A clip that is not there anymore, but plays on in its lane until
  //! launcher::take_over(). Then `by`, of the same lane, goes on from where it is, with
  //! what waits. It cannot be launched.
  //!
  //! `place`: `by` already played there. If that was since the same launch, it is where
  //! it would be by now.
  //! `back`: `by` is what `clip` replaced before. It also comes back if `clip` is over.
  void add_replaced(
      int32_t lane, launcher_clip clip, int32_t by,
      std::optional<clip_place> place = {}, bool back = false);
  //! To be called once everything was added.
  void finish();

  //! What the stops which do not say anything else wait for.
  double default_rate{};
  double late_tolerance{};
  //! The MIDI note which launches the first scene. The next ones launch the
  //! others, in their order.
  int32_t first_note{36};

private:
  friend class launcher;
  //! A stop there was no room to queue: it comes after what is queued.
  struct late_stop
  {
    request_order order;
    double rate{-1.};
    int32_t sample{-1};
    bool asked{};
    bool releases{};
  };
  struct placed_clip : launcher_clip
  {
    late_stop late;
    //! For one that was replaced: what takes over
    placed_clip* by{};
    std::optional<clip_place> place;
    int32_t by_id{-1};
    int32_t lane{};
    int32_t row{};
    //! It does in the next tick
    bool due{};
    bool back{};
  };
  struct waiting
  {
    //! Null for a stop
    placed_clip* clip{};
    double rate{};
    lane_status::wait_t kind{lane_status::nothing};
    bool at_end{};
    //! For the trigger at the start of the clip
    bool on_trigger{};
    //! For a scene: if the clip does not start, the lane stops
    bool by_scene{};
    //! For a stop: a gate was released
    bool by_release{};
    //! The last request of the lane if this one is taken back
    request_order before{};
  };
  //! Replaced, and fading out.
  struct tail
  {
    placed_clip* clip{};
    int64_t position{};
    int64_t end{};
    int64_t cursor{};
  };
  //! What played and was removed, then what starts in its place in the next tick
  struct replaced
  {
    placed_clip* by{};
    //! In its pass, at `time` of the launcher
    int64_t position{};
    int64_t time{};
    int32_t clip{-1};
  };
  struct lane : launcher_lane
  {
    placed_clip* begin{};
    placed_clip* end{};
    std::vector<int32_t> kept;

    placed_clip* current{};
    //! See lane_status
    placed_clip* over{};
    waiting next;
    //! What plays was released, and something else waits after that.
    waiting release;
    replaced restart;
    //! The last request of the lane, or the scene that started since: what was
    //! asked before it does not happen.
    request_order asked;
    //! At most four fade out for as long as they are asked to, see make_tail_room().
    ossia::static_vector<tail, 8> tails;
    //! Since the start of the window. When the content loops by itself, or is
    //! counted, since the launch.
    int64_t position{};
    //! Of a clip which is counted, how long a pass lasts, and what the first one
    //! plays before the loop.
    int64_t period{};
    int64_t lead_in{};
    //! In the tick, up to where the clip was played, and where what waits is.
    int64_t cursor{};
    int64_t fires{};
    int64_t release_fires{};
    //! And where what plays is taken over
    int64_t takes{};
    //! Since the clip started, whatever its passes
    int64_t played{};
    //! Of what plays or is over: see clip_place
    int64_t since{};
    int64_t launch{};
    //! Of a clip which ends on a trigger: where it comes in the tick
    int64_t ends{};
    int32_t passes{};
    //! That ended in this tick
    int32_t ended{};
    //! Its passes are short: the clip loops by itself, and they are only counted.
    bool counted{};
    //! What plays replaced what was launched
    bool taken{};
    late_stop late;
    lane_status told;
  };
  struct scene
  {
    int32_t id{-1};
    std::string name;
  };

  [[nodiscard]] placed_clip* find(int32_t clip) noexcept;
  [[nodiscard]] placed_clip* find_replaced(int32_t clip) noexcept;
  [[nodiscard]] lane* find_lane(int32_t id) noexcept;

  std::vector<lane> m_lanes;
  std::vector<scene> m_scenes;
  //! By lane, then in the order of the scenes
  std::vector<placed_clip> m_clips;
  //! See add_replaced()
  std::vector<placed_clip> m_replaced;
  std::vector<std::pair<int32_t, placed_clip*>> m_by_id;
  //! Those which have a trigger, in the order of the clips
  std::vector<placed_clip*> m_triggered;
  std::vector<std::pair<int32_t, int32_t>> m_replacements;
};

//! What is needed to write down what was launched.
struct performance_event
{
  enum kind_t : uint8_t
  {
    begin, //!< position is the date of the launcher
    start, //!< position is in the window of the clip
    stop,  //!< position is how long it fades out for
    end
  };
  //! Since the beginning of the record, in the time of the launcher
  int64_t time{};
  int64_t position{};
  int32_t lane{-1};
  int32_t clip{-1};
  kind_t kind{};
  //! Of the lane then
  double gain{1.};

  friend bool operator==(const performance_event&, const performance_event&) noexcept
      = default;
};

//! Written by the audio thread, read by one other.
struct performance_log
{
  explicit performance_log(std::size_t size = 16384)
      : events(size)
  {
  }
  ossia::spsc_queue<performance_event> events;
  //! How far it has been written: what plays still did then.
  std::atomic<int64_t> now{};
  //! Events there was no room for: the record is then incomplete.
  std::atomic<uint32_t> lost{};
};

/**
 * @brief Where the launches which come through ports enter.
 *
 * What an address brings is read by the launcher at the start of the tick. What
 * a cable brings only exists once the nodes run: it is for the next buffer, at
 * the same place in it.
 *
 * A launch is a list: a lane, a scene, and optionally 0 for a release. Each is a
 * name or an index from 0; without a scene (-1), the lane stops. It can also be
 * the name of a clip, or "lane/scene".
 *
 * A note launches a scene: see launcher_content::first_note. It cannot launch
 * twice in a buffer what sends it back here, since it is for the next one.
 */
class OSSIA_EXPORT launcher_inputs final : public nonowning_graph_node
{
public:
  launcher_inputs();
  ~launcher_inputs() override;
  [[nodiscard]] std::string label() const noexcept override;
  void run(const token_request&, exec_state_facade) noexcept override;
  void all_notes_off() noexcept override;

  ossia::value_inlet launch;
  ossia::midi_inlet notes;

private:
  friend class launcher;
  ossia::launcher* m_launcher{};
};

/**
 * @brief Clips launched by hand, by scenes, or one after another.
 *
 * In each lane one clip plays at a time, and one launch waits at most: a new one
 * takes its place. The last request of a lane wins, be it for a clip, a stop or a
 * scene: a scene that waits leaves alone the lanes where something was asked since,
 * and stopping all the lanes cancels it. What follows a clip is not a request: it
 * does not start in a lane where something waits.
 *
 * The clips are launched from here only: request() for what comes from outside
 * the audio thread or from ports, the triggers of the clips, the scenes, and what
 * follows a clip all start them the same way, on the sample they are asked for.
 */
class OSSIA_EXPORT launcher final : public time_process
{
public:
  explicit launcher(std::shared_ptr<const execution_state> st = {});
  ~launcher() override;

  static constexpr std::size_t max_requests = 64;

  //! On the audio thread. `content` receives what was there, to be released
  //! elsewhere. Clips which are in both, in the same lane, go on playing.
  void swap_content(std::unique_ptr<launcher_content>& content) noexcept;
  //! The clip is about to be released: it stops, and cannot be launched
  //! anymore. Returns what the content held.
  [[nodiscard]] std::shared_ptr<ossia::clip> release(const ossia::clip&) noexcept;

  //! Audio thread: see launcher_content::add_replaced().
  void take_over(int32_t replaced) noexcept;
  //! Audio thread: whether it plays, fades out or is about to start.
  [[nodiscard]] bool uses(const ossia::clip&) const noexcept;

  void set_scenes(std::shared_ptr<scene_clock>& clock) noexcept;

  //! Hands over to the clips what comes in their lanes. Null when nothing does.
  //! Audio thread.
  std::shared_ptr<ossia::graph_node> clip_inputs;
  //! The same for the values which come out of the clips
  std::shared_ptr<ossia::graph_node> clip_outputs;

  //! Audio thread: what plays goes on, without the notes it held.
  void release_notes();

  //! Audio thread. False if there were too many in the buffer; a stop or a
  //! release is always taken.
  bool request(const launcher_request&) noexcept;
  [[nodiscard]] uint32_t refused() const noexcept
  {
    return m_refused.load(std::memory_order_relaxed);
  }

  //! Audio thread. What plays goes in the log at once, what still does when the
  //! log is taken away stops there. `log` receives the previous one.
  void set_log(std::shared_ptr<performance_log>& log) noexcept;

  void set_seed(uint64_t seed) noexcept { m_random = seed ? seed : 1; }

  [[nodiscard]] const std::shared_ptr<launcher_inputs>& inputs() const noexcept
  {
    return m_inputs;
  }

  [[nodiscard]] bool follows_scenes() const noexcept override { return true; }
  [[nodiscard]] scene_clock* followed_scenes() const noexcept override
  {
    return m_scenes.get();
  }

  void state(const token_request&) override;
  void start() override;
  void stop() override;
  void pause() override;
  void resume() override;
  //! What holds the launcher looped: the clips go on.
  void loop_to(time_value) override;

private:
  friend class launcher_inputs;
  using lane = launcher_content::lane;
  using placed_clip = launcher_content::placed_clip;
  struct event
  {
    launcher_request request;
    request_order order;
    int64_t into{};
    //! For a scene: how long ago it should have started
    int64_t late{};
    int32_t scene{-1};
    bool is_scene{};
    bool is_triggers{};
  };

  void offset_impl(time_value) override;
  void transport_impl(time_value) override;
  void mute_impl(bool) override;
  void bypass_impl(bool) override;

  void read_addresses() noexcept;
  void read(const ossia::value& v, int32_t sample, bool next) noexcept;
  void read(const ossia::midi_port& notes) noexcept;
  bool push(const launcher_request& r, bool next) noexcept;
  void take_events(const token_request& tok) noexcept;
  void take_triggers() noexcept;
  void add_event(const event& e) noexcept;
  //! For a stop that found the queue full
  void push_late(const launcher_request& r, request_order order) noexcept;
  //! Once nothing is queued anymore. `reached` is where the tick is.
  void stop_late(int64_t reached) noexcept;
  void stop_late(lane& l, int64_t into) noexcept;

  void handle(const event& e) noexcept;
  void handle(const launcher_request& r, int64_t into, request_order order) noexcept;
  //! `f` does what was asked in the lane, unless something else was since.
  template <typename F>
  void ask(lane& l, int64_t into, request_order order, F&& f) noexcept;
  //! What waits is given up: the lane does what was asked before.
  void take_back(lane& l, int64_t into) noexcept;
  //! What waited does not come: what plays still ends where it was released.
  void drop_next(lane& l, int64_t into) noexcept;
  void end_released(lane& l, int64_t into) noexcept;
  [[nodiscard]] request_order order_of(int32_t sample) noexcept;
  void press(lane& l, placed_clip& c, double rate, int64_t into) noexcept;
  //! The one way a clip is launched when it may have to wait
  void launch(lane& l, placed_clip& c, double rate, int64_t into) noexcept;
  void ask_stop(lane& l, double rate, int64_t into) noexcept;
  //! For a clip, when it is told to wait as its launch does
  void ask_stop(
      lane& l, const placed_clip& c, double rate, int64_t into) noexcept;
  void change_scene(
      int32_t scene, int64_t into, int64_t late, request_order order) noexcept;
  //! `triggered`: it is the end of a clip which has a trigger there.
  void pass_ends(lane& l, int64_t into, bool triggered = false) noexcept;
  //! The syncs which are waited for in this tick, and at its end.
  void take_syncs(lane& l) noexcept;
  void end_on_syncs(lane& l) noexcept;
  void start_on_syncs(lane& l) noexcept;
  void start_waiting(lane& l, int64_t into) noexcept;
  //! Until the clip ends, for one which has a trigger there
  [[nodiscard]] int64_t end_left(const lane& l) const noexcept;
  [[nodiscard]] uint64_t random() noexcept;
  //! Whether what follows the clip happens, by its chance
  [[nodiscard]] bool follows(const lane& l) noexcept;
  [[nodiscard]] placed_clip* following(const lane& l) noexcept;
  //! What the scene does in the lane: starts a clip, stops it (null) or nothing.
  [[nodiscard]] std::optional<placed_clip*>
  scene_clip(const lane& l, int32_t scene) const noexcept;
  //! Something that was asked in the lane, or a scene, has yet to come.
  [[nodiscard]] bool awaits(const lane& l, int64_t into) const noexcept;

  //! From its beginning if it is the one which plays. `late` is how long ago it
  //! should have started.
  void enter(lane& l, placed_clip& c, int64_t into, int64_t late = 0) noexcept;
  //! The same, from there in its window
  void enter_at(lane& l, placed_clip& c, int64_t into, int64_t from) noexcept;
  //! The same, if its condition is true
  bool try_enter(lane& l, placed_clip& c, int64_t into, int64_t late = 0) noexcept;
  //! The same, or it waits for its trigger. False if nothing comes.
  bool begin(
      lane& l, placed_clip& c, int64_t into, int64_t late = 0,
      bool by_scene = false) noexcept;
  void end(lane& l, int64_t into) noexcept;
  void leave(lane& l) noexcept;
  //! It leaves, and something may start in its place.
  void remove(lane& l) noexcept;
  void restart(lane& l) noexcept;
  //! If what plays was replaced and it is time
  void take_over(lane& l, int64_t into) noexcept;
  //! The same for what waits
  void replace_next(lane& l) noexcept;
  //! Where a clip that loops is in its pass, that long after its launch
  [[nodiscard]] int64_t in_pass(const placed_clip& c, int64_t elapsed) const noexcept;
  //! Before one more fades out in the lane
  void make_tail_room(lane& l) noexcept;
  void leave_all() noexcept;

  void wait(lane& l, launcher_content::waiting w, int64_t into) noexcept;
  [[nodiscard]] int64_t next_point(double rate, int64_t from) const noexcept;
  //! In quarter notes: since the last point of the grid, and between two.
  [[nodiscard]] std::pair<double, double>
  grid_at(double rate, double position) const noexcept;
  [[nodiscard]] std::optional<int64_t>
  late(double rate, double tolerance, int64_t into) const noexcept;
  [[nodiscard]] int64_t into_of(int32_t sample) const noexcept;

  void play(lane& l, int64_t to) noexcept;
  void play(launcher_content::tail& t, int64_t to) noexcept;
  //! What the player of the current clip is given; whether it is counted.
  void apply_settings(lane& l) noexcept;
  //! Whether the lane can play a further pass in this tick.
  [[nodiscard]] bool has_room(const lane& l) const noexcept;
  [[nodiscard]] int64_t pass_position(const lane& l) const noexcept;
  [[nodiscard]] int64_t pass_left(const lane& l) const noexcept;
  void tell(lane& l) noexcept;
  //! What a lane is about to do because of the scene that waits, if it comes
  //! before what waits in the lane
  void tell_scene(const lane& l, lane_status& s) const noexcept;
  void begin_log(time_value date) noexcept;
  void log(performance_event::kind_t k, const lane& l, int64_t into, int64_t pos) noexcept;

  std::shared_ptr<const execution_state> m_state;
  std::unique_ptr<launcher_content> m_content;
  std::shared_ptr<scene_clock> m_scenes;
  std::shared_ptr<launcher_inputs> m_inputs;
  std::shared_ptr<performance_log> m_log;

  struct queued
  {
    launcher_request request;
    request_order order;
    //! Where the sample is. -1: in the next one.
    int64_t buffer{};
  };
  ossia::static_vector<queued, max_requests> m_requests;
  ossia::static_vector<event, max_requests + 10> m_events;

  //! In a tick
  const token_request* m_tick{};
  int64_t m_length{};
  int64_t m_one{1}; //!< One sample
  int64_t m_buffer{};

  int64_t m_time{};
  int64_t m_log_start{};
  //! Whose addresses were read
  int64_t m_read_buffer{-1};
  uint64_t m_scene_seq{};
  uint64_t m_random{0x9E3779B97F4A7C15ull};
  std::atomic<uint32_t> m_refused{};
  bool m_new_run{true};
  //! Nothing was played since the start
  bool m_starting{true};
  bool m_backwards{};
  //! There are late stops.
  bool m_late{};
  //! The place where it starts is only known with the first tick.
  bool m_log_begun{};
};
}
