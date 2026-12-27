#pragma once
#include <ossia/detail/config.hpp>

#include <ossia/editor/scenario/clip.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/dataflow/inlet_target.hpp>
#include <ossia/editor/state/message.hpp>

#include <smallfun.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

/**
 * \file track.hpp
 */
namespace ossia
{
class state;
class track;

//! What the ends of a clip send, for one that has no nodes to do it.
struct OSSIA_EXPORT clip_states
{
  struct control
  {
    inlet_target target;
    ossia::value value;
  };
  struct side
  {
    std::vector<ossia::message> messages;
    std::vector<control> controls;
    //! Called on the audio thread once the controls have been written.
    smallfun::function<void(), 64> written;

    void add(const ossia::state&);
    void add(const inlet_target& target, const ossia::value& v)
    {
      controls.push_back({target, v});
    }
    void send(int32_t sample, const execution_state* st);
  };
  side start;
  side end;
};

//! A clip placed on a track.
struct track_clip
{
  //! Null while its nodes are not made: it is then silent, and starts in place
  //! once it has them.
  std::shared_ptr<ossia::clip> player;
  clip_settings settings;
  time_value start{};
  bool muted{};
  //! Sent by the track while there is no player.
  std::shared_ptr<clip_states> states{};
  //! Null when it has no condition and no trigger
  std::shared_ptr<clip_ends> ends{};
  //! Where the next one takes its place, when it has ends: it can start late, or
  //! go on, until then.
  time_value until{};

  [[nodiscard]] time_value end() const noexcept
  {
    return settings.length.infinite() ? time_value{Infinite} : start + settings.length;
  }
};

/**
 * @brief What a track plays.
 *
 * Built away from the audio thread, then given to the track as a whole: an edit
 * of several clips is seen complete.
 */
class OSSIA_EXPORT track_content
{
public:
  track_content();
  ~track_content();
  track_content(const track_content&) = delete;
  track_content& operator=(const track_content&) = delete;

  void reserve(std::size_t);
  void add(track_clip);
  //! What a clip that is not muted sends when it starts or ends: after a seek
  //! past that date, the last value of each address is sent again. Impulses
  //! are events, not values: they are not kept.
  void add_state(
      time_value date, bool start, const ossia::state&,
      const std::shared_ptr<clip_ends>& ends = {});
  //! The same, for the control of a running process.
  void add_state(
      time_value date, bool start, const inlet_target& target, const ossia::value&,
      const std::shared_ptr<clip_ends>& ends = {});
  //! To be called once everything was added.
  void finish();

  [[nodiscard]] const std::vector<track_clip>& clips() const noexcept { return m_clips; }

  //! Calls f(clip) for each clip which plays somewhere in [from; to[, by date
  //! of start. A clip without length counts for the date it is at.
  template <typename F>
  void for_each_in(time_value from, time_value to, F&& f) const
  {
    visit(0, m_clips.size(), from.impl, to.impl, f);
  }

  //! The last value of each address and of each control before `date`. `sought`:
  //! those that nothing else set later, as the seek that led there found.
  void send_states_before(
      time_value date, int32_t sample, const execution_state* st, bool sought = false);
  //! Tells the seek going on what was set in a pass that starts at `from`. `t`
  //! has this content.
  void held(const seek_frame& pass, time_value from, const track& t);
  void begin_seek() noexcept;
  //! Called with this date on the audio thread, once controls have been written.
  smallfun::function<void(time_value), 64> restored;

private:
  friend class track;

  struct dated_message
  {
    time_value date;
    bool start{};
    //! And not by a node of the clip
    bool by_track{};
    ossia::message message;
    std::shared_ptr<clip_ends> ends;
  };
  struct message_lane
  {
    std::vector<dated_message> values;
    seek_value seek;
  };
  struct dated_value
  {
    time_value date;
    bool start{};
    //! And not by a node of the clip
    bool by_track{};
    ossia::value value;
    std::shared_ptr<clip_ends> ends;
  };
  struct inlet_lane
  {
    inlet_target target;
    std::vector<dated_value> values;
    seek_value seek;
  };

  [[nodiscard]] static int64_t covered_until(const track_clip& c) noexcept;

  template <typename F>
  void
  visit(std::size_t first, std::size_t last, int64_t from, int64_t to, F& f) const
  {
    while(first < last)
    {
      const auto mid = first + (last - first) / 2;
      if(m_last_end[mid] <= from)
        return;
      visit(first, mid, from, to, f);
      const auto& c = m_clips[mid];
      if(c.start.impl >= to)
        return;
      if(covered_until(c) > from)
        f(c);
      first = mid + 1;
    }
  }

  //! By start date.
  std::vector<track_clip> m_clips;
  //! For the range of clips whose middle is this one, the date the last of them
  //! ends.
  std::vector<int64_t> m_last_end;
  //! By address, then by date.
  std::vector<message_lane> m_states;
  std::vector<inlet_lane> m_controls;
  //! Room for the clips playing at once.
  std::vector<ossia::clip*> m_playing;
  bool m_has_ends{};
};

/**
 * @brief Clips placed in time, free to overlap.
 *
 * Each plays as if it had its own cable to the outlet of the track. They start
 * and end on the sample their date falls on.
 *
 * A seek, whichever way it comes, moves what is under the playhead, and sends
 * the last value each address had before it. It happens with the next tick: a
 * track which does not play sends nothing.
 */
class OSSIA_EXPORT track final : public looping_process<track>
{
  friend class looping_process<track>;
  friend class track_content;

public:
  track();

  //! For the controls that the states of the clips write.
  std::shared_ptr<const ossia::execution_state> execution;
  //! Hands over to the clips what comes in the track. Null when nothing does.
  //! Audio thread.
  std::shared_ptr<ossia::graph_node> clip_inputs;
  //! The same for the values which come out of the clips
  std::shared_ptr<ossia::graph_node> clip_outputs;

  ~track() override;

  //! On the audio thread. `content` receives what the track played until now,
  //! to be released elsewhere. Clips which are in both go on playing.
  void swap_content(std::unique_ptr<track_content>& content) noexcept;
  void held(const seek_frame&) override;
  //! The clip is about to be released: it stops, and is not reached anymore.
  //! It must not be in the content.
  void forget(const ossia::clip&) noexcept;
  //! The clip is about to be released: it stops, and its place in the content
  //! stays silent. Returns what the content held, to be released elsewhere.
  [[nodiscard]] std::shared_ptr<ossia::clip> release(const ossia::clip&) noexcept;

  //! The date the last tick got to, from any thread.
  [[nodiscard]] time_value last_date() const noexcept
  {
    return time_value{m_last_date.load(std::memory_order_relaxed)};
  }

  [[nodiscard]] const track_content& content() const noexcept { return *m_content; }
  [[nodiscard]] const std::vector<ossia::clip*>& playing() const noexcept
  {
    return m_playing;
  }

  void start() override;
  void stop() override;
  void pause() override;
  void resume() override;

  void state_impl(const token_request&);
  void jump(clip::entry how, time_value date);
  void loop_impl(time_value);

private:
  void offset_impl(time_value) override;
  void transport_impl(time_value) override;
  void mute_impl(bool) override;
  void bypass_impl(bool) override;

  struct window
  {
    time_value start{};
    time_value end{};
    //! It was not reached before this tick
    bool begins{true};
    //! Its end was not either, even at the beginning of the tick
    bool goes_on{};
  };
  void send_states_of(const track_clip& c, window w, const token_request& tok) const;
  [[nodiscard]] static bool
  plays(const track_clip& c, const token_request& tok, bool jumped);
  void tick_clip(
      const track_clip& c, const token_request& tok, bool jumped, seek_sends sends);
  void tick_triggered(
      const track_clip& c, const token_request& tok, bool jumped, seek_sends sends);
  void play_window(
      const track_clip& c, const clip_settings& settings, window w,
      const token_request& tok, bool jumped, seek_sends sends);
  void reset_ends();

  std::unique_ptr<track_content> m_content;
  std::vector<ossia::clip*> m_playing;
  time_value m_date{};
  std::atomic<int64_t> m_last_date{};
  //! In a tick, how many of the first of m_playing were ticked.
  std::size_t m_visited{};
  bool m_jumped{};
  //! Of what is before where it jumps, or starts
  seek_sends m_sends{};
  clip::entry m_entry{};
};
}
