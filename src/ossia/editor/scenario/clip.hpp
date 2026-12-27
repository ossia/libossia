#pragma once
#include <ossia/detail/config.hpp>

#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>

/**
 * \file clip.hpp
 */
namespace ossia
{
class time_interval;
class time_sync;
class graph_node;

//! What a clip does when its window is longer than what is left of its content.
enum class clip_end_mode : uint8_t
{
  stop, //!< nothing
  loop, //!< the content plays again from where its loop starts
  hold  //!< the content stays on its last date
};

//! The window of a clip onto its content.
struct clip_settings
{
  //! Date of the content the window starts on, in the content's time. Before
  //! zero, the window starts before the content does.
  time_value content_start{};
  //! In the time of what holds the clip, as the fades are.
  time_value length{Infinite};
  //! The same, when its end waits for a trigger: it comes between the two.
  time_value min_length{};
  time_value max_length{Infinite};
  //! In the content's time: what loops, zero for the whole content. What is
  //! before plays once, when the window starts there.
  time_value loop_start{};
  time_value loop_length{};
  time_value fade_in{};
  time_value fade_out{};
  //! Of a fade in that began before the window: fade_in is what is left of it
  time_value fade_in_done{};
  //! Of a fade out that ends after the window: fade_out is what comes before
  time_value fade_out_left{};
  //! The gain is the part of the fade that is done to this power: above 1, it
  //! starts slowly. 1 is a straight line.
  double fade_in_power{1.};
  double fade_out_power{1.};
  double gain{1.};
  clip_end_mode end{clip_end_mode::stop};

  friend bool operator==(const clip_settings&, const clip_settings&) noexcept = default;
};

//! What loops of a content, in its time: never empty unless the content is.
struct clip_loop
{
  int64_t begin{};
  int64_t end{};

  //! A loop is cut where the content ends.
  [[nodiscard]] static clip_loop
  of(const clip_settings& s, int64_t content_duration) noexcept
  {
    const int64_t begin = std::max<int64_t>(s.loop_start.impl, 0);
    if(s.loop_length.impl <= 0 || begin >= content_duration)
      return {0, content_duration};
    return {begin, begin + std::min(s.loop_length.impl, content_duration - begin)};
  }

  [[nodiscard]] int64_t length() const noexcept { return end - begin; }
  //! Where the content is for a date that goes on past the loop. Before the
  //! content, it has yet to start, unless it loops from its beginning.
  [[nodiscard]] int64_t fold(int64_t date) const noexcept
  {
    const int64_t l = length();
    if((date < end && (date >= 0 || begin > 0)) || l <= 0)
      return date;
    return begin + (((date - begin) % l) + l) % l;
  }
  //! How many times it went back to its start by then
  [[nodiscard]] int64_t passes(int64_t date) const noexcept
  {
    return date < end || length() <= 0 ? 0 : (date - begin) / length();
  }
};

/**
 * @brief The syncs at the start and at the end of a clip which has a condition or
 * a trigger.
 *
 * They are those of a box of a scenario, and mean the same. What holds the clip
 * evaluates them, on the audio thread, each time a pass of the clip starts or
 * ends: the status of the events tells what was decided.
 */
struct OSSIA_EXPORT clip_ends
{
  using status = time_event::status;
  enum class phase : uint8_t
  {
    before,
    waits, //!< for the trigger at its start
    plays,
    fades, //!< after the trigger at its end
    done
  };

  clip_ends();
  ~clip_ends();
  clip_ends(const clip_ends&) = delete;
  clip_ends& operator=(const clip_ends&) = delete;

  std::shared_ptr<time_sync> start_sync;
  std::shared_ptr<time_sync> end_sync;
  std::shared_ptr<time_event> start;
  std::shared_ptr<time_event> end;

  //! A pass starts: whether it is played
  bool starts();
  //! The clip is entered after its start: whether it is played
  bool enters();
  //! Whether what is at the end happens. Decided once in a pass
  bool ends();
  //! The end is still to come
  void rearm();

  //! What a seek past the start, or past the end, finds
  [[nodiscard]] bool started() const
  {
    return start->get_offset_status() == status::HAPPENED;
  }
  [[nodiscard]] bool ended() const
  {
    return started() && end->get_offset_status() == status::HAPPENED;
  }

  [[nodiscard]] bool starts_on_trigger() const noexcept
  {
    return start_sync->has_trigger();
  }
  [[nodiscard]] bool ends_on_trigger() const noexcept { return end_sync->has_trigger(); }

  //! As in a scenario, what is quantized fires at its date, and anything else
  //! between two buffers: how far in a tick, for a sync which could fire before it
  [[nodiscard]] static std::optional<time_value>
  fires_in(time_sync& sync, const token_request& tok);
  //! At the end of a tick, for a sync which can fire from there
  [[nodiscard]] static bool fires_after(time_sync& sync);
  static void fired(time_sync& sync, bool at_max);
  //! Not waited for anymore
  static void give_up(time_sync& sync);
  void reset();

  //! For a clip of a track. In the time of the track, how much after its date it
  //! started
  time_value late{};
  //! In the window: from when its end can come, and where it stops
  time_value ready{};
  time_value stopped{};
  time_value fade{};
  time_value fade_left{};
  phase at{phase::before};
};

/**
 * @brief A window onto the content of an interval.
 *
 * The clip owns the interval, and the events at its start and end: what those
 * hold (states) is sent when the window starts and when it ends. An interval
 * without processes, or without duration, still sends them.
 *
 * The dates it is ticked with are those of the window: zero is its start.
 * It is a process, so that an interval can hold it: then settings().length is
 * the duration of that interval, or infinite. ossia::track ticks its clips
 * directly through play().
 */
class OSSIA_EXPORT clip final : public time_process
{
public:
  //! How the playhead came inside of the window.
  enum class entry : uint8_t
  {
    start,     //!< by playing or being launched
    offset,    //!< by time_process::offset
    transport, //!< by time_process::transport
    loop       //!< inside a tick, what holds the clip having looped
  };

  //! The sample of the buffer `into` the tick of the parent falls on; every cut
  //! of a tick goes through it, so that what ends there and what starts there
  //! share it.
  [[nodiscard]] static int32_t
  sample_at(const token_request& parent, int64_t into) noexcept;

  //! One sample in the time of the parent, the least a pass of a loop lasts.
  //! Zero when the tick does not say which samples it covers.
  [[nodiscard]] static int64_t one_sample(const token_request& parent) noexcept
  {
    const int64_t whole = std::abs((parent.date - parent.prev_date).impl);
    return parent.length_sample > 0 ? whole / parent.length_sample : 0;
  }

  //! In the content's time. Under this, the sounds loop what they read instead of
  //! being sent back at each pass; a content made only of sounds is not cut.
  static constexpr time_value short_loop{5 * flicks_per_millisecond<int64_t>};

  //! Whether a node has room for more passes in this tick, as nothing here can
  //! allocate. See passes_in().
  [[nodiscard]] static bool has_room(const graph_node& n) noexcept;

  //! How many requests to reserve, off the audio thread, in the nodes of what
  //! loops with this period, so that it can in each buffer: to be given to
  //! graph_node::reserve_requests() and nodes::interval::reserve_envelope().
  //! Counts on a speed of up to `max_speed`; none beyond a pass by sample.
  static constexpr double max_speed = 8.;
  [[nodiscard]] static std::size_t
  passes_in(time_value period, int buffer_size, int sample_rate) noexcept;

  //! The notes held anywhere in the interval end with the next tick of what
  //! plays them.
  static void release_notes(time_interval& itv);

  explicit clip(time_value content_duration);
  ~clip() override;

  [[nodiscard]] const std::shared_ptr<time_interval>& content() const noexcept
  {
    return m_content;
  }
  [[nodiscard]] const std::shared_ptr<time_event>& start_event() const noexcept
  {
    return m_start;
  }
  [[nodiscard]] const std::shared_ptr<time_event>& end_event() const noexcept
  {
    return m_end;
  }
  [[nodiscard]] const std::shared_ptr<time_sync>& start_sync() const noexcept
  {
    return m_start_sync;
  }
  [[nodiscard]] const std::shared_ptr<time_sync>& end_sync() const noexcept
  {
    return m_end_sync;
  }

  //! Whether the fade out at the end of the window has begun by `date`.
  [[nodiscard]] static bool
  fading_out(const clip_settings& s, time_value date) noexcept
  {
    return s.fade_out > time_value{} && !s.length.infinite() && date < s.length
           && date > s.length - s.fade_out;
  }

  //! Length, fades and gain act at once. The place in the content only changes
  //! at the next entry: moved() tells that one is needed.
  void set_settings(const clip_settings& s) noexcept
  {
    m_moved |= s.content_start != m_settings.content_start || s.end != m_settings.end
               || (s.end == clip_end_mode::loop
                   && (s.loop_start != m_settings.loop_start
                       || s.loop_length != m_settings.loop_length));
    m_settings = s;
  }
  [[nodiscard]] const clip_settings& settings() const noexcept { return m_settings; }

  //! Null when it has no condition. What holds the clip keeps them alive.
  void set_ends(clip_ends* e) noexcept { m_ends = e; }
  //! Sends the end state, if its condition is true.
  void send_end(const token_request& parent, int64_t into);

  [[nodiscard]] bool running() const noexcept { return m_running; }
  //! Whether what it plays is not at its place since an edit, until enter().
  [[nodiscard]] bool moved() const noexcept { return m_moved; }
  void set_moved() noexcept { m_moved = true; }

  //! The end of the window was played, and the end state sent.
  [[nodiscard]] bool at_end() const noexcept
  {
    return m_end_sent && m_date >= m_settings.length;
  }

  //! Of a clip that loops: how far it is from where its window starts, in the
  //! time of the content, as if it had played on instead of going back.
  [[nodiscard]] int64_t played_content() const noexcept;

  //! The date in the window the next tick is expected to start from.
  [[nodiscard]] time_value date() const noexcept { return m_date; }

  //! Starts playing at `date` of the window, or moves there. `into` is where
  //! that is in the tick of the parent; the start state is sent there if
  //! `with_state`.
  void enter(
      time_value date, entry how, bool with_state, const token_request& parent,
      time_value into = {});

  //! Plays from `from` to `to`, dates of the window. `into` is where `from` is
  //! in the tick of the parent, which gives the samples, the speed and the
  //! musical positions. The end state is sent when the end is reached.
  void
  play(const token_request& parent, time_value into, time_value from, time_value to);

  //! Stops what plays: the notes held are released there.
  void leave();

  void state(const token_request&) override;
  void start() override;
  void stop() override;
  void pause() override;
  void resume() override;
  //! What holds the clip looped: it plays from the start again.
  void loop_to(time_value date) override;

  void held(const seek_frame&) override;
  //! What is moved without being compared with the rest of what plays
  [[nodiscard]] static seek_sends sends_alone(entry how) noexcept;
  //! Where it is entered, for what is to be sent of what is before
  [[nodiscard]] static seek_scope::kind scope_of(seek_sends) noexcept;
  //! Of the content only. The frame is in the time of the window.
  void held_content(const seek_frame&);

  //! Gives the level of the fades, see fade_level_node: runs in each tick where
  //! the clip plays. Null when nothing listens to it. Between two buffers.
  std::shared_ptr<ossia::graph_node> fade_level;

  //! Forgets what the interval and the events hold, before the clip is
  //! released: they refer to each other.
  void cleanup();

private:
  void offset_impl(time_value) override;
  void transport_impl(time_value) override;
  void mute_impl(bool) override;
  void bypass_impl(bool) override;
  void mute_states();
  void jump(entry how, time_value date);
  //! Of the content to the window, as far as is known before a tick. `speed` is
  //! the one of the window.
  [[nodiscard]] double seek_factor(double speed) const noexcept;

  //! Where the window starts
  [[nodiscard]] int64_t content_start() const noexcept;
  void place(int64_t position, entry how, const token_request& parent);
  void finish_content(const token_request& parent, int64_t into);
  void end_content();
  //! What is played of the content: what loops, or all of it.
  [[nodiscard]] clip_loop played_range() const noexcept;
  //! Has the sounds loop by themselves if they can, once in the loop and as long
  //! as it `stays` there.
  [[nodiscard]] bool repeat_sounds(const clip_loop& r, bool stays) noexcept;
  //! Goes on in another pass, `past` further than the end of this one, or its start
  //! going backwards. False without room for it: `left` of the tick is then skipped.
  bool loop_past(int64_t past, const token_request& parent, int64_t into, int64_t left);
  void loop_content(int64_t position, const token_request& parent, int64_t into);
  void hold_content(const token_request& parent, time_value into, int64_t date);
  void play_forward(
      const token_request& parent, time_value into, time_value from, time_value to);
  void play_backward(
      const token_request& parent, time_value into, time_value from, time_value to);

  std::shared_ptr<time_sync> m_start_sync;
  std::shared_ptr<time_sync> m_end_sync;
  std::shared_ptr<time_event> m_start;
  std::shared_ptr<time_event> m_end;
  std::shared_ptr<time_interval> m_content;
  clip_ends* m_ends{};

  clip_settings m_settings;
  time_value m_date{};
  //! Where the playhead is in the content; outside of it when the window goes
  //! past the content.
  int64_t m_position{};
  //! How many times it went back to the start of the loop
  int64_t m_pass{};

  bool m_running{};
  //! What is at the end of the content was played, or the content was moved there
  bool m_finished{};
  bool m_end_sent{};
  //! The content got to its end, and what it held was released.
  bool m_ended{};
  bool m_moved{};
  //! The sounds loop by themselves.
  bool m_repeats{};
  //! Reached from state(): asked for, not entered yet.
  bool m_enter{};
  //! Of what is before where it is entered
  seek_sends m_sends{};
  entry m_entry{};
};
}
