#pragma once
#include <ossia/dataflow/inlet_target.hpp>
#include <ossia/dataflow/token_request.hpp>
#include <ossia/detail/config.hpp>
#include <ossia/detail/flat_map.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/detail/triple_buffer.hpp>
#include <ossia/editor/scenario/seek.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <smallfun.hpp>

#include <compare>
#include <cstdint>
#include <atomic>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

/**
 * \file scene_clock.hpp
 */
namespace ossia
{
struct execution_state;
class launch_trigger;
class step_gate;
class time_process;
namespace nodes
{
struct state_writer;
}

//! Who asked for a scene
enum class scene_source : uint8_t
{
  none,
  state,
  launcher,
  gui,
  remote,
  script,
  trigger,
  marker
};

//! When something was asked, whoever did: of two requests the last one wins,
//! even if it happens before. By default: before anything else.
struct request_order
{
  //! In samples
  int64_t date{std::numeric_limits<int64_t>::min()};
  uint64_t count{};

  friend auto operator<=>(const request_order&, const request_order&) noexcept = default;
};

struct scene_request
{
  enum kind_t : uint8_t
  {
    launch,
    next,
    previous,
    cancel,
    //! The markers are followed, and the scene of the last one comes back at once if
    //! another one plays. What waits is forgotten.
    back,
    //! The interval is moved to a marker of this scene at that point of the grid, or
    //! starts there: until then the scene is told as waiting. It starts with the move
    //! even if the markers are not followed.
    move
  };

  //! Musical rate the change waits for, as in token_request. 0: no wait. Below
  //! 0: that of the scene.
  double rate{};
  int32_t scene{-1};
  //! Where in the current buffer the request is made. -1: before the buffer.
  int32_t sample{-1};
  kind_t kind{launch};
  scene_source source{scene_source::none};
  //! Made by a node, once the intervals have run: it is taken at the same place
  //! of the next buffer. It waits for the grid as it would have in its own.
  bool from_node{};
};

//! A scene placed in the time of the interval that has it
struct scene_marker
{
  time_value date{};
  scene_request request;
  seek_scene seek{};

  scene_marker(time_value d, int32_t scene) noexcept
      : date{d}
      , request{.scene = scene, .source = scene_source::marker}
  {
  }
};

struct scene_change
{
  int32_t scene{-1};
  int32_t previous{-1};
  //! In the dates of the interval that has the scenes, or of the child it was
  //! projected on.
  time_value date{};
  //! In the audio buffer. -1 if the tick did not carry its samples.
  int32_t sample{-1};
  scene_source source{scene_source::none};
  //! How many scenes, each started by the state of the one before, led to it.
  uint8_t chain{};
  uint64_t seq{};
  request_order order;
  //! How long ago it should have started, in quarter notes: the launch came
  //! late, within the tolerance.
  double late{};
};

using scene_changes = ossia::static_vector<scene_change, 8>;

//! The scenes over a tick of a child: the one in force when it starts, and
//! the changes strictly inside it.
struct scene_span
{
  scene_changes changes;
  uint64_t seq{};
  request_order order;
  int32_t scene{-1};
  //! Of the scene in force, if it starts here
  double late{};
};

struct scene_snapshot
{
  uint64_t seq{};
  //! Until the pending scene starts, in quarter notes. Below 0: not known.
  double left{-1.};
  int32_t current{-1};
  int32_t pending{-1};
  //! Requests that could not be taken since the start.
  uint32_t refused{};
  scene_source source{scene_source::none};
  scene_source pending_source{scene_source::none};

  friend bool operator==(const scene_snapshot&, const scene_snapshot&) noexcept
      = default;
};

struct value_loans;
struct OSSIA_EXPORT scene_values
{
  ossia::flat_map<int32_t, ossia::value> values;
  //! For the scenes without a value. Empty: the last value is held.
  std::optional<ossia::value> otherwise;

  [[nodiscard]] const ossia::value* find(int32_t scene) const noexcept;
};

//! Writes in an inlet the value of the current scene: when it changes, and
//! when the node starts.
struct OSSIA_EXPORT scene_follower
{
  inlet_target target;
  std::shared_ptr<const scene_values> table;
  //! Called on the audio thread with the scene whose value was written, and how
  //! many were. If the value owns memory (value_loans::memory), the address of
  //! the target did not take it, as that would allocate: the inlet keeps it until
  //! mirrored() is called. When this returns false, it is called again.
  smallfun::function<bool(int32_t, uint32_t), 64> written;

  //! For another thread: the address has the value, or another one that came since.
  void mirrored(uint32_t count) noexcept
  {
    m_mirrored.store(count, std::memory_order_release);
  }
  //! Something else wrote in the inlet after this value: the address must not get it.
  [[nodiscard]] bool superseded(uint32_t count) const noexcept
  {
    return int32_t(m_superseded.load(std::memory_order_acquire) - count) >= 0;
  }

  //! Before it is added, out of the audio thread: the copies of the values
  //! that own memory. The inlet has them once this is added.
  void prepare();

private:
  friend class scene_clock;
  void write(int32_t scene, int32_t sample, const execution_state& st) noexcept;
  void hold(int32_t sample, const execution_state& st) noexcept;
  void check_held() noexcept;
  void tell() noexcept;
  void supersede() noexcept;

  std::shared_ptr<value_loans> m_loans;
  uint64_t m_seq{};
  int64_t m_last_buffer{-2};
  //! In the table: what the address does not have yet
  const ossia::value* m_held{};
  int32_t m_scene{-1};
  uint32_t m_count{};
  std::atomic<uint32_t> m_mirrored{};
  std::atomic<uint32_t> m_superseded{};
  uint16_t m_writes{};
  bool m_told{true};
};

/**
 * @brief The scenes of a time_interval: which one is current, and where in the
 * tick it changes.
 *
 * Audio thread only, but for read() which has one reader.
 *
 * During a tick of its interval:
 *  - the ordinary processes make their requests,
 *  - advance() settles the scene,
 *  - the processes that follow the scenes are run,
 *  - write_followers(), then send_states().
 */
class OSSIA_EXPORT scene_clock
{
public:
  using follower_list = std::vector<std::shared_ptr<scene_follower>>;
  struct entry
  {
    int32_t id{-1};
    //! Runs once each time the scene starts.
    std::shared_ptr<time_process> state;
    //! Launches the scene when it is pressed. Can be null.
    std::shared_ptr<launch_trigger> trigger;
    //! Musical rate that the launches wait for when they do not say one, as
    //! those of the trigger
    double rate{};
    //! In seconds: a launch less than this after a point of its grid does not
    //! wait.
    double late_tolerance{};
  };

  //! The states of scenes may launch scenes of other intervals. Longer chains
  //! than this are refused: two that launch each other would never stop.
  static constexpr int max_chain = 8;
  //! What the interface reserves: more come with their own room.
  static constexpr std::size_t reserved_followers = 256;

  explicit scene_clock(std::shared_ptr<const execution_state> st = {});
  ~scene_clock();

  scene_clock(const scene_clock&) = delete;
  scene_clock& operator=(const scene_clock&) = delete;

  //! In user order. The argument gets the previous ones, to be freed elsewhere.
  void swap_scenes(std::vector<entry>& scenes) noexcept;
  [[nodiscard]] const std::vector<entry>& scenes() const noexcept { return m_scenes; }

  //! By date, each date once. They start on their sample, before anything asked
  //! there. The argument gets the previous ones, to be freed elsewhere.
  void swap_markers(std::vector<scene_marker>& markers) noexcept;
  //! The scene that starts with the interval, unless a marker or a request gives one
  //! there. -1: none
  void set_first(int32_t scene) noexcept { m_first = scene; }
  //! Not the next time: something else was asked
  void skip_first() noexcept { m_skip_first = true; }
  [[nodiscard]] bool has_markers() const noexcept { return !m_markers.empty(); }

  //! The latest request wins: without room for it the oldest goes. Returns
  //! false if it is refused: made by the state of a scene of this clock.
  bool request(const scene_request&) noexcept;

  //! For what is asked now, at this sample of the buffer, to something that
  //! follows the scenes
  [[nodiscard]] request_order order_of(int32_t sample) noexcept;

  void begin_tick(const token_request&) noexcept;
  void advance(const token_request&) noexcept;
  void write_followers(const token_request&) noexcept;
  void send_states(const token_request&) noexcept;

  //! The interval starts: what its triggers saw until now is ignored.
  void start() noexcept;
  void stop() noexcept;
  //! The interval is moved: what was launched by hand is forgotten. See
  //! seek_scope for what comes instead.
  void seek() noexcept;
  //! Same, when the interval goes back by itself. While the markers are held, what
  //! plays and what waits go on: returns true, and nothing is to be looked for.
  bool loop() noexcept;

  [[nodiscard]] int32_t current() const noexcept { return m_current; }
  [[nodiscard]] scene_source current_source() const noexcept
  {
    return m_current_source;
  }
  //! Whether the markers start their scenes: from the next one, once they do again.
  //! It stays so whatever the interval does.
  void follow_markers(bool follows) noexcept { m_held = !follows; }
  [[nodiscard]] bool held() const noexcept { return m_held; }
  [[nodiscard]] int32_t pending() const noexcept
  {
    return m_pending ? m_pending->scene : -1;
  }
  struct waiting_scene
  {
    request_order order;
    //! In quarter notes, from the end of the last tick. Below 0: not known.
    double left{-1.};
    double rate{};
    int32_t scene{-1};
    scene_source source{scene_source::none};
    //! See scene_request::move
    bool moves{};
  };
  [[nodiscard]] const std::optional<waiting_scene>& waiting() const noexcept
  {
    return m_pending;
  }
  //! From a sample of the tick to another
  struct wait_span
  {
    static constexpr int32_t still = std::numeric_limits<int32_t>::max();
    request_order order;
    int32_t scene{-1};
    int32_t from{};
    int32_t until{still};
  };
  //! The scenes that waited during the current tick, once the scene is settled
  [[nodiscard]] std::span<const wait_span> waits() const noexcept { return m_waits; }
  //! In quarter notes: since the last point of the grid, and between two. Zeros
  //! if there is no grid there.
  [[nodiscard]] static std::pair<double, double>
  grid_at(const token_request&, double rate, double position) noexcept;
  //! In quarter notes, how late a launch there is, if within `tolerance` seconds
  static std::optional<double> late(
      const token_request&, double rate, double tolerance, double position) noexcept;
  //! The move that comes is this late, in quarter notes: see scene_request::move
  void move_late(double quarters) noexcept { m_moved_late = quarters; }

  [[nodiscard]] const scene_changes& changes() const noexcept { return m_changes; }
  [[nodiscard]] uint32_t refused() const noexcept { return m_refused; }

  //! The changes of the current tick as seen by a tick inside it.
  [[nodiscard]] scene_span project(const token_request& child) const noexcept;

  //! `room`: storage for all of them, prepared elsewhere, for when there are more
  //! than were reserved. It gets the storage it replaces.
  void add_follower(std::shared_ptr<scene_follower>, follower_list& room);
  void add_follower(std::shared_ptr<scene_follower>);
  void remove_follower(const scene_follower*) noexcept;
  void reserve_followers(std::size_t n) { m_followers.reserve(n); }

  //! A process under a nested interval, or in another process, that follows the
  //! scenes: it runs once the scene is settled, at once if it is. Without room
  //! for it, it runs at once and is counted in refused().
  static constexpr std::size_t max_deferred = 256;
  void defer(time_process&, const token_request&);
  void run_deferred() noexcept;
  //! The process stops or is removed: what it had to run is run now.
  void flush_deferred(const time_process&) noexcept;

  //! The interface's side: false if nothing changed since the last call.
  bool read(scene_snapshot& s) noexcept { return m_snapshot.consume(s); }

private:
  friend class seek_scope;
  //! The scene that a seek leads to
  struct sought
  {
    //! When the interval was playing: ages, see seek_order. The last two times.
    struct span
    {
      int64_t from{-1};
      int64_t to{-1};
    };
    scene_clock* next{};
    span spans[2];
    int32_t scene{-1};
    int8_t in{-1};
    scene_source source{};
    bool changed{};
    bool listed{};
  };
  void seek(const scene_request&, int64_t age) noexcept;
  //! Returns the next one
  scene_clock* end_seek() noexcept;
  [[nodiscard]] nodes::state_writer* state_of(int32_t scene) const noexcept;

  struct span
  {
    int32_t start{};
    int32_t length{};
    bool carried{};
  };
  struct queued_request
  {
    scene_request request;
    int64_t buffer{};
    request_order order;
    //! Where it was made in that buffer
    int32_t made{};
    uint8_t chain{};
    //! Seen by a tick that ended before it
    bool kept{};
    //! Of a seek: what the state of the scene holds has been sent
    bool sought{};
    //! What is launched at once is this late, in quarter notes
    double late{};
  };
  struct deferred
  {
    //! Null once it ran
    time_process* process{};
    step_gate* gate{};
    token_request token;
  };

  static span span_of(const token_request&) noexcept;
  int64_t buffer() const noexcept;
  int find(int32_t scene) const noexcept;
  void take_triggers() noexcept;
  static void run(deferred&) noexcept;
  void end_wait(int32_t at) noexcept;
  void apply(const queued_request&, const token_request&, span) noexcept;
  //! The requests before `until`, or that a seek made there
  void apply_requests(int32_t until, const token_request&, span) noexcept;
  void apply_markers(const token_request&, span) noexcept;
  void apply_first(const token_request&, span) noexcept;
  void apply_marker(int32_t scene, int32_t at, const token_request&, span) noexcept;
  void back(const queued_request&, const token_request&, span) noexcept;
  //! f(scene, date) for what the markers start in this tick
  template <typename F>
  void for_each_marker(const token_request&, F f) const noexcept;
  //! The pending scene starts at its grid point if it is before `until`.
  //! Returns the sample if it started
  std::optional<int32_t> fire_pending(int32_t until, const token_request&, span) noexcept;
  void change(
      int32_t scene, int32_t at, scene_source, request_order, uint8_t chain,
      const token_request&, span, double late = 0.) noexcept;
  //! In quarter notes, if within the tolerance. `age`: how many samples ago it
  //! was asked. `tolerance`: in seconds.
  static std::optional<double> late(
      int32_t at, double rate, double tolerance, int64_t age, const token_request&,
      span) noexcept;
  void publish() noexcept;

  std::shared_ptr<const execution_state> m_state;
  std::vector<entry> m_scenes;
  std::vector<scene_marker> m_markers;
  follower_list m_followers;
  std::vector<deferred> m_deferred;
  ossia::static_vector<queued_request, 16> m_requests;
  scene_changes m_changes;
  sought m_sought;

  std::optional<waiting_scene> m_pending;
  //! The one that waited before the tick, then one at most for each request
  ossia::static_vector<wait_span, 17> m_waits;
  //! From where in the tick the pending scene looks for its grid point
  int32_t m_pending_from{};
  //! What a move starts, when no marker does, in this buffer
  int32_t m_moved{-1};
  int64_t m_moved_buffer{};
  double m_moved_late{};
  int32_t m_current{-1};
  scene_source m_current_source{scene_source::none};
  bool m_held{};
  bool m_in_own_state{};
  //! The scene of the current tick is known.
  bool m_settled{true};

  //! In force at the start of the current tick
  int32_t m_base{-1};
  uint64_t m_base_seq{};
  uint64_t m_seq{};
  request_order m_base_order;
  request_order m_current_order;
  //! Of the last request that was applied
  request_order m_applied;
  uint64_t m_asked{};
  //! The change made by the last seek
  uint64_t m_sought_seq{};

  int64_t m_buffer{-1};
  int64_t m_previous_buffer{-2};
  int32_t m_ticked_until{};
  //! Of the marker reached at the very end of the last tick: it opens the next one
  int32_t m_at_end{-1};
  int32_t m_first{-1};
  uint32_t m_refused{};
  //! The interval has started, and nothing of it was played
  bool m_opening{};
  bool m_skip_first{};

  scene_snapshot m_published;
  ossia::triple_buffer<scene_snapshot> m_snapshot;
};
}
