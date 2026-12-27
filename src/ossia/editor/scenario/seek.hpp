#pragma once
#include <ossia/detail/config.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

/**
 * \file seek.hpp
 *
 * After a seek, each address gets one value: the latest that something set
 * before the position, as if the score had played up to there. What is moved
 * tells what it left (time_process::held); once everything is moved, the values
 * are compared by date, and those that lost are never sent.
 *
 * Only an offset does so. A transport and the wrap of a loop send nothing of what
 * is before the position, whatever set it; only scenes are looked for.
 *
 * What sets values has a seek_value for each of them, made with it, and those are
 * linked together during the seek: nothing allocates, but for the list of the states
 * at the position when it has to grow.
 */
namespace ossia
{
class destination;
class graph_node;
class scene_clock;
class state;
class time_interval;
struct scene_request;

//! What started a pass, and its place in the graph
struct seek_pass
{
  const void* start{};
  uint64_t node{};
};

//! When something was set. At the same date, the order is the one of the nodes
//! in the graph, that linear playback follows.
struct seek_order
{
  //! How long before the position, in flicks
  int64_t age{};
  //! What a pass of a loop starts with was set when it started. How long before
  //! that it is from.
  int64_t before{};
  //! What started the pass. Of what it starts with, it sends the latest, which
  //! is then set at the same date as what others play there.
  seek_pass pass;
  uint64_t node{};
  uint32_t index{};
  //! Else it was sent while ticking, before the graph ran, by what started the pass
  bool by_node{true};
  //! What is where something ends is set by the tick which gets there, thus before
  //! all that starts at the same date
  bool at_end{};
  //! It is where the seek goes: a transport sends it as well
  bool at_position{};
  //! See seek_frame
  bool wrapped{};
  bool only_values{};

  [[nodiscard]] bool same_date(const seek_order& o) const noexcept
  {
    return age == o.age && before == o.before;
  }
  //! Whether this was set first
  friend bool operator<(const seek_order& a, const seek_order& b) noexcept
  {
    if(a.age != b.age)
      return a.age > b.age;
    if(a.at_end != b.at_end)
      return a.at_end;
    if(a.before != b.before)
      return a.before > b.before;
    if(a.node != b.node)
      return a.node < b.node;
    return a.index < b.index;
  }
};

//! How far something has been played, seen from the position a seek goes to
struct seek_frame
{
  static constexpr int64_t no_limit = std::numeric_limits<int64_t>::max();

  //! In the dates of what is looked at
  time_value date{};
  //! How long ago this date was played
  int64_t age{};
  //! Nothing is older than this: see seek_order::before
  int64_t limit{no_limit};
  //! What set this limit
  seek_pass pass;
  //! Of the dates here to those of the root
  double scale{1.};
  //! How fast these dates go, as token_request::speed
  double speed{1.};
  //! It goes on playing from here. Else it has ended here.
  bool running{};
  //! It sends by itself in its next tick the values that are kept
  bool by_owner{};
  //! It got to its end by itself: see time_process::end_reached
  bool ended{};
  //! The limit is where a loop went back: what is older was not set again there
  bool wrapped{};
  //! The scenes asked for are told by another frame
  bool only_values{};

  [[nodiscard]] int64_t age_of(time_value d) const noexcept
  {
    return age + std::llround(double((date - d).impl) * scale);
  }
  [[nodiscard]] seek_order order_of(time_value d) const noexcept
  {
    const int64_t a = age_of(d);
    return {
        .age = std::min(a, limit),
        .before = std::max<int64_t>(a - limit, 0),
        .pass = pass,
        .by_node = a <= limit || age < limit || running,
        .wrapped = wrapped,
        .only_values = only_values};
  }
  //! What has played from `from` to `to`, and got there to its own date
  //! `played`, `factor` times as fast. What it starts with was set at `from`, by `who`,
  //! unless it only went back there, which `wraps` says.
  [[nodiscard]] seek_frame
  part(seek_pass who, time_value from, time_value to, time_value played, bool runs,
       double factor = 1., bool wraps = false) const noexcept
  {
    return {
        .date = played,
        .age = age_of(to),
        .limit = std::min(limit, age_of(from)),
        .pass = age_of(from) < limit ? who : pass,
        .scale = factor > 0. ? scale / factor : scale,
        .speed = speed * factor,
        .running = runs,
        .by_owner = runs,
        .wrapped = age_of(from) <= limit ? wraps : wrapped,
        .only_values = only_values};
  }
};

/**
 * What a process has played of its content, `f` being in the dates of its parent:
 * calls g(frame, start of the pass) for what it started with and the last two
 * passes of its loop, or for all of it.
 */
template <typename G>
void for_each_pass(
    seek_pass who, const seek_frame& f, bool loops, time_value offset,
    time_value duration, G&& g)
{
  if(!loops || duration.impl <= 0)
  {
    auto all = f.part(who, time_value{}, f.date, offset + f.date, f.running);
    all.ended = f.ended;
    g(all, offset);
    return;
  }
  int64_t in_pass = f.date.impl % duration.impl;
  // Where a pass ends, the next one starts if it plays
  if(in_pass == 0 && !f.running && f.date.impl > 0)
    in_pass = duration.impl;
  const time_value start{f.date.impl - in_pass};
  if(start > duration)
  {
    auto first = f.part(who, time_value{}, time_value{}, offset, false);
    first.by_owner = f.by_owner;
    first.only_values = true;
    g(first, offset);
  }
  if(start.impl > 0)
  {
    auto previous = f.part(
        who, start - duration, start, offset + duration, false, 1., start > duration);
    previous.by_owner = f.by_owner;
    g(previous, offset);
  }
  g(f.part(
        who, start, f.date, offset + time_value{in_pass}, f.running, 1.,
        start.impl > 0),
    offset);
}

//! A value that something set. It belongs to what set it.
struct seek_value
{
  enum status_t : uint8_t
  {
    unused,
    listed,
    kept,
    //! Kept, and sent when the next tick starts: nothing is while it is paused
    waiting,
    dropped
  };
  //! Sends the value, or adds it to the state if there is one
  using send_fun = void (*)(const seek_value&, int32_t sample, ossia::state* into);

  seek_value* next{};
  seek_order when;
  //! An inlet or a parameter
  const void* target{};
  //! Which part of it, when it is `partial` and this is known
  const ossia::destination* part{};
  //! For send()
  const void* owner{};
  const void* item{};
  send_fun send{};
  //! Among those of the same date, see seek_order::pass
  uint64_t rank{};
  status_t status{};
  bool partial{};
  //! What set it runs, and sends it by itself in its next tick
  bool by_owner{};
  //! It is older than all of this tick, also than what is set in it by nodes
  //! which run earlier
  bool before_tick{};
  //! Others set other parts of the target
  bool shared{};
};

//! What something that was moved sends of what is before the position
enum class seek_sends : uint8_t
{
  nothing,
  //! Those of its seek_value that were kept
  kept,
  //! It starts there: the latest value of each target
  latest
};

//! A state at the position of a seek, and its place in the graph
struct seek_state
{
  uint64_t node{};
  std::weak_ptr<graph_node> state;
};

//! A scene that something asked for. It belongs to what asked.
struct seek_scene
{
  seek_scene* next{};
  seek_order when;
  scene_clock* clock{};
  const scene_request* request{};
  bool listed{};
};

/**
 * @brief While it exists, a seek goes on: what is moved tells what it left.
 *
 * All is settled when the outermost one ends.
 */
class OSSIA_EXPORT seek_scope
{
public:
  enum kind : uint8_t
  {
    keep,
    //! For what starts in a tick, maybe in its middle. When it is the outermost,
    //! what runs sends its values at its place in this tick.
    start,
    //! For what is moved without being played
    ignore,
    //! For what was looked at before being moved
    known,
    //! As keep. When it is the outermost, no value is sent.
    silent,
    //! For a transport. When it is the outermost, only the states that are at the
    //! position are sent.
    reached
  };
  //! `sample`: where in the buffer, for a seek inside a tick. `speed`: of what is
  //! moved, as token_request::speed, when it is known.
  explicit seek_scope(kind k = keep, int32_t sample = 0, double speed = 0.) noexcept;
  ~seek_scope();

  seek_scope(const seek_scope&) = delete;
  seek_scope& operator=(const seek_scope&) = delete;

  //! Whether something looks at what is held
  [[nodiscard]] static bool collects() noexcept;
  [[nodiscard]] static bool is_known() noexcept;
  //! Whether the seek sends the states that are at the position: they are then not
  //! sent again by the tick that follows.
  [[nodiscard]] static bool sends_reached() noexcept;
  //! The first interval that is moved sends them when it starts its next tick
  static void moves(time_interval& itv) noexcept;
  static void add_reached(const std::shared_ptr<graph_node>& state);
  //! Changes with each seek, in all threads
  [[nodiscard]] static uint64_t serial() noexcept;
  //! For what is moved to `date` now. At its beginning, it starts by itself.
  [[nodiscard]] static seek_sends sends(time_value date, bool by_offset) noexcept;
  //! What is moved to `date`
  [[nodiscard]] static seek_frame at(time_value date) noexcept;
  //! The one given to the innermost scope that knows it, or 0
  [[nodiscard]] static double speed() noexcept;
  struct pass_start
  {
    int64_t limit{seek_frame::no_limit};
    seek_pass pass;
  };
  //! For what is moved from now on, see seek_frame. Returns the previous one.
  static pass_start set_pass(pass_start) noexcept;

  //! The latest of the dates given to a value counts: returns whether it is this
  //! one, and the rest of `v` is then to be set.
  static bool add(seek_value& v, const seek_order& when) noexcept;
  static void add(seek_scene& s, const seek_order& when) noexcept;
  //! The clock can change scene from there on, until the end of the frame if it
  //! does not run.
  static void add(scene_clock& c, const seek_frame& f) noexcept;

private:
  void settle() noexcept;
  double m_previous_speed{};
  kind m_kind{};
  int32_t m_previous_sample{};
};
}
