#pragma once
#include <ossia/dataflow/token_request.hpp>
#include <ossia/dataflow/value_port.hpp>
#include <ossia/network/value/value_conversion.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <utility>

namespace ossia
{
class scene_clock;
struct scene_values;

/**
 * Which pattern a step sequencer plays, and where in the tick it changes.
 *
 * A change is asked for at a sample, that of the value which asks for it, and
 * happens at the first quantification point from there on, or right there when
 * a scene asks: it already chose when.
 */
struct step_pattern_switch
{
  int current_pattern{};
  //! Pattern the next quantification point switches to; -1 when nothing waits.
  int pending_pattern{-1};
  //! A token_request rate: 0 switches where it is asked.
  double switch_rate{1.};

  struct point
  {
    //! In samples from the start of the tick.
    int64_t offset{};
    //! In quarters.
    double position{};
  };

  //! Scenes choose the pattern: until the first one does, nothing plays.
  void set_follows(bool b) noexcept { m_follows = b; }
  [[nodiscard]] bool waiting() const noexcept { return m_follows && !m_chosen; }
  //! Before a run
  void forget_pattern() noexcept { m_chosen = false; }

  //! At a point of next_switch()
  void take_pending() noexcept
  {
    current_pattern = pending_pattern;
    pending_pattern = -1;
    m_chosen = true;
  }

  //! Asked from outside of a tick: at the start of the next one.
  void request_pattern(int idx, int pattern_count, bool exact = false) noexcept
  {
    if(pattern_count <= 0)
      return;
    idx = std::clamp(idx, 0, pattern_count - 1);
    pending_pattern = (idx == current_pattern && !waiting()) ? -1 : idx;
    m_pending_exact = exact;
  }

  //! The changes that the inlet asks for, each at its own sample. Once per
  //! buffer, before its first tick. What the ticks of the last one did not get to
  //! is asked for its end.
  void read_patterns(const value_port& port, int pattern_count) noexcept
  {
    for(; m_next < m_count; m_next++)
      request_asked(m_requests[m_next], pattern_count);
    m_count = 0;
    m_next = 0;

    int64_t last = -1;
    for(const auto& v : port.get_data())
    {
      if(m_count == max_requests)
        std::move(m_requests.begin() + 1, m_requests.end(), m_requests.begin());
      else
        m_count++;
      int i = m_count - 1;
      for(; i > 0 && m_requests[i - 1].sample > v.timestamp; i--)
        m_requests[i] = m_requests[i - 1];
      // What a cable adds at the same sample comes after what the scene wrote
      const bool exact = std::exchange(last, v.timestamp) != v.timestamp
                         && port.is_exact(v.timestamp);
      m_requests[i] = {v.timestamp, ossia::convert<int>(v.value), exact};
    }
  }

  //! A tick that plays nothing: the last pattern asked for by then waits.
  void settle(int64_t tick_start, int pattern_count) noexcept
  {
    for(; m_next < m_count && m_requests[m_next].sample <= tick_start; m_next++)
      request_asked(m_requests[m_next], pattern_count);
  }

  //! \p tick_start: the first sample the tick covers. The ticks of a buffer are
  //! in order.
  void begin_tick(
      const token_request& tk, int64_t tick_start, double ratio,
      int pattern_count) noexcept
  {
    const int64_t frames
        = (tk.speed == 0. && tk.length_sample < 0) ? 0 : tk.physical_write_duration(ratio);
    if(!m_follows)
      m_chosen = true;
    m_start = tick_start;
    m_since = 0;
    m_frames = frames;
    if(pending_pattern >= pattern_count)
      pending_pattern = -1;
  }

  //! Takes what a scene asks for the very first sample as the pattern to start
  //! with.
  void start_on_request(int pattern_count) noexcept
  {
    for(; asked_by(0) && m_requests[m_next].exact; m_next++)
    {
      current_pattern = std::clamp(m_requests[m_next].pattern, 0, pattern_count - 1);
      pending_pattern = -1;
      m_chosen = true;
    }
  }

  //! The next change of the tick, if there is one. The caller then makes
  //! pending_pattern the current one with take_pending(), and asks again.
  std::optional<point>
  next_switch(const token_request& tk, double ratio, int pattern_count) noexcept
  {
    for(;;)
    {
      const auto at = switch_point(tk, ratio);
      if(asked_by(at ? at->offset : std::max<int64_t>(m_frames - 1, 0)))
      {
        request_asked(m_requests[m_next], pattern_count);
        m_since = std::max<int64_t>(0, m_requests[m_next].sample - m_start);
        m_next++;
        continue;
      }
      if(at)
        m_since = at->offset;
      return at;
    }
  }

protected:
  //! What a scene will ask for in this buffer.
  void expect_pattern(int64_t sample, int pattern) noexcept
  {
    if(m_count < max_requests)
      m_requests[m_count++] = {sample, pattern, true};
  }

private:
  struct asked
  {
    //! In the buffer.
    int64_t sample{};
    int pattern{-1};
    bool exact{};
  };
  void request_asked(const asked& a, int pattern_count) noexcept
  {
    request_pattern(a.pattern, pattern_count, a.exact);
  }

  //! Whether there is another request at this offset in the tick or before.
  [[nodiscard]] bool asked_by(int64_t offset) const noexcept
  {
    return m_next < m_count && m_requests[m_next].sample - m_start <= offset;
  }

  std::optional<point> switch_point(const token_request& tk, double ratio) const noexcept
  {
    if(pending_pattern < 0)
      return {};
    if(m_pending_exact || switch_rate <= 0.)
    {
      const double quarters = tk.musical_end_position - tk.musical_start_position;
      const double r = m_frames > 0 ? double(m_since) / double(m_frames) : 0.;
      return point{m_since, tk.musical_start_position + r * quarters};
    }
    std::optional<point> res;
    tk.for_each_quantification_date(switch_rate, [&](const auto& q) {
      if(res)
        return;
      if(const int64_t offset = tk.physical_position(q.position, ratio); offset >= m_since)
        res = point{offset, q.position};
    });
    return res;
  }

  static constexpr int max_requests = 16;
  std::array<asked, max_requests> m_requests{};
  int64_t m_start{};
  //! In samples from the start of the tick.
  int64_t m_since{};
  int64_t m_frames{};
  int m_count{};
  int m_next{};
  bool m_pending_exact{};
  bool m_follows{};
  bool m_chosen{};
};

//! The scenes that choose the pattern of a sequencer, if some do.
struct step_scene_switch : step_pattern_switch
{
  struct followed
  {
    std::shared_ptr<scene_clock> clock;
    std::shared_ptr<const scene_values> table;
  };
  //! The previous ones are left in the argument.
  void follow_scenes(followed& f) noexcept
  {
    std::swap(m_followed, f);
    set_follows(bool(m_followed.clock));
  }
  [[nodiscard]] const followed& followed_by() const noexcept { return m_followed; }

private:
  followed m_followed;
};
}
