#pragma once
#include <ossia/dataflow/exec_state_facade.hpp>
#include <ossia/dataflow/token_request.hpp>
#include <ossia/math/safe_math.hpp>
#include <ossia/network/value/vec.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

namespace ossia
{
//! When a step plays, beyond its chance.
enum class step_condition : uint8_t
{
  Always,
  //! Only while the Fill input is on, or only while it is off.
  Fill,
  NotFill,
  //! Only on the lane's first pass since the pattern started, or never on it.
  First,
  NotFirst,
  //! On pass `a` of every `b` passes of the lane.
  Cycle
};

//! Whether step `i` of `steps` is a hit when `pulses` of them are spread as
//! evenly as possible, the rhythm turned `rotation` steps later.
constexpr bool euclid_hit(int i, int steps, int pulses, int rotation) noexcept
{
  if(steps <= 0 || pulses <= 0)
    return false;
  if(pulses >= steps)
    return true;
  const int j = (((i - rotation) % steps) + steps) % steps;
  return (j * pulses) % steps < pulses;
}

//! Where a hit of a step starts and ends, in fractions of the step.
struct step_hit
{
  double on{}, off{};
};
//! A step's hits once multiplied, held to what a step can still tell apart.
static constexpr int max_step_hits = 16;

//! A step played ahead of its point of the grid.
struct step_timing
{
  //! A step scheduled ahead because it plays early, or -1.
  int64_t early{-1};
  //! Timing random of the step `shift_for`, drawn a step ahead: one it moves
  //! early is scheduled from the step before.
  int64_t shift_for{-1};
  double shift{};
};

//! The inputs that act on every step of a grid. A value that is not a finite
//! number changes nothing; the others are held to their range.
struct step_controls
{
  bool fill{};
  //! Scales the chance of every step.
  float density{1.f};
  //! Delays every other step, by up to half a step.
  float swing{0.f};
  float velocity_scale{1.f};
  //! Multiplies every step's ratchet, 1 - 8, fractions included.
  float ratchet_scale{1.f};
  //! Added to every step's pace, -1 - 1.
  float pace_offset{0.f};
  //! When above 0, the steps that ratchet repeat every so many quarters
  //! instead of dividing the step by their ratchet.
  double repeat_time{0.};
  //! The time chooser's value: {seconds, 0} or {whole notes, synced}.
  ossia::vec2f repeat_time_value{0.f, 0.f};
  double tempo{120.};

  void set_density(float v) noexcept
  {
    if(ossia::safe_isfinite(v))
      density = std::clamp(v, 0.f, 1.f);
  }
  void set_swing(float v) noexcept
  {
    if(ossia::safe_isfinite(v))
      swing = std::clamp(v, 0.f, 1.f);
  }
  void set_velocity_scale(float v) noexcept
  {
    if(ossia::safe_isfinite(v))
      velocity_scale = std::clamp(v, 0.f, 1.f);
  }
  void set_ratchet_scale(float v) noexcept
  {
    if(ossia::safe_isfinite(v))
      ratchet_scale = std::clamp(v, 1.f, 8.f);
  }
  void set_pace_offset(float v) noexcept
  {
    if(ossia::safe_isfinite(v))
      pace_offset = std::clamp(v, -1.f, 1.f);
  }
  void set_repeat_time(ossia::vec2f v) noexcept
  {
    if(ossia::safe_isfinite(v[0]) && ossia::safe_isfinite(v[1]))
      repeat_time_value = {std::clamp(v[0], 0.f, 60.f), v[1]};
  }

  //! Before the steps of a tick.
  void update_tempo(double t) noexcept
  {
    if(t > 0. && ossia::safe_isfinite(t))
      tempo = t;
    const auto [x, mode] = repeat_time_value;
    if(!(x > 0.f))
      repeat_time = 0.;
    else if(mode != 0.f)
      repeat_time = 4. * x;
    else
      repeat_time = x * tempo / 60.;
  }

  //! In fractions of a step.
  [[nodiscard]] double swing_delay(int step) const noexcept
  {
    return (step % 2 == 1) ? swing * 0.5 : 0.;
  }

  /**
   * Where the hits of a step of `unit` quarters start and end. Its ratchet,
   * times the Ratchet input, divides the step; with a repeat time, the steps
   * that ratchet repeat at that interval instead, divided by the Ratchet input.
   * The last gap may be cut short by the next step. The pace then bends the
   * spacing: positive starts wide and tightens, negative the other way round.
   * `gate_of(k)` is the gate of hit k.
   */
  template <typename Gate>
  int
  hits(int ratchet, float pace, double unit, std::array<step_hit, max_step_hits>& out,
       Gate&& gate_of) const noexcept
  {
    double gap = 1. / (std::max(1, ratchet) * ratchet_scale);
    if(repeat_time > 0. && ratchet > 1)
      gap = repeat_time / ratchet_scale / unit;
    const int n = std::clamp(int(std::ceil(1. / gap - 1e-6)), 1, max_step_hits);

    const double exponent = std::exp2(-2. * std::clamp(pace + pace_offset, -1.f, 1.f));
    const auto bend = [&](double x) { return std::pow(std::min(x, 1.), exponent); };
    for(int k = 0; k < n; k++)
    {
      const double on = bend(k * gap);
      const double next = k + 1 < n ? bend((k + 1) * gap) : 1.;
      out[k] = {on, on + double(std::clamp(gate_of(k), 0.05f, 1.f)) * (next - on)};
    }
    return n;
  }

  /**
   * A lane reaches the point of its n-th step, at `position` in quarters: calls
   * play(n, grid, at) for each step that must be scheduled now, this one and
   * the next when it plays early: by the time its own point comes, it is due.
   *
   * offset_of(step) is where a step is written to play, in fractions of a step
   * from its point; random_of(step) draws what it moves by this time.
   */
  template <typename Offset, typename Random, typename Play>
  void play_in_time(
      step_timing& l, int64_t n, int length, double position, double unit,
      Offset&& offset_of, Random&& random_of, Play&& play) const noexcept
  {
    const auto timing = [&](int step, double shift) {
      return std::clamp(double(offset_of(step)) + shift, -0.5, 0.5);
    };
    const int step = int(n % length);
    if(l.early != n)
    {
      const double shift = l.shift_for == n ? l.shift : random_of(step);
      play(
          n, position,
          position + (std::max(0., timing(step, shift)) + swing_delay(step)) * unit);
    }
    l.early = -1;

    const int64_t next = n + 1;
    const int next_step = int(next % length);
    l.shift = random_of(next_step);
    l.shift_for = next;
    if(const double t = timing(next_step, l.shift); t < 0.)
    {
      l.early = next;
      play(next, position + unit, position + (1. + t + swing_delay(next_step)) * unit);
    }
  }

  [[nodiscard]] bool
  condition_holds(step_condition c, int cycle_a, int cycle_b, int64_t pass) const noexcept
  {
    switch(c)
    {
      case step_condition::Always:
        return true;
      case step_condition::Fill:
        return fill;
      case step_condition::NotFill:
        return !fill;
      case step_condition::First:
        return pass == 0;
      case step_condition::NotFirst:
        return pass != 0;
      case step_condition::Cycle:
        return cycle_b > 0 && (pass % cycle_b) == (cycle_a - 1);
    }
    return true;
  }
};

//! What a step sequencer needs to know of a tick.
struct step_tick
{
  double ratio{};
  //! The first sample the tick writes.
  int64_t start{};
  bool rewinding{};
  //! Without musical time (no tempo anywhere) every lane takes one step per point
  //! of the pattern's grid. Then, or going backwards, it plays it at once: nothing
  //! is scheduled ahead.
  bool timed{};

  step_tick(const token_request& tk, double samplesratio) noexcept
      : ratio{samplesratio}
      , rewinding{tk.backward()}
      , timed{!rewinding && tk.musical_end_position > tk.musical_start_position}
  {
    // The magnitude of the speed: dividing by a negative speed while rewinding
    // turns the tick offset into a negative timestamp, which every consumer
    // that windows on [start; start + frames[ drops - and a dropped note-off is
    // a note stuck forever.
    const double speed = tk.speed != 0. ? std::abs(tk.speed) : 1.;
    // The span the producer handed us wins over reconstructing it from the
    // offset, which the flick rounding can miss by a sample. Reconstruction
    // stays for the tokens that carry no span - and for a null speed, where
    // the model -> sample map is undefined and token_request asserts.
    start = tk.start_sample >= 0
                ? int64_t(tk.start_sample)
                : int64_t(std::floor(tk.offset.impl * samplesratio / speed));
  }
};

static constexpr int max_step_lanes = 128;
//! Steps per whole note, at most.
static constexpr int max_step_division = 64;

struct step_lane_counter
{
  //! Steps the lane has started since the pattern started playing.
  int64_t played{};
  //! Index of the step playing now, counted like `played`, or -1.
  int64_t last{-1};
  //! Where on its grid the step `last` is, in quarters.
  double last_at{};
};

/**
 * Where the lanes of a step grid are: which step each one is on, and the
 * points of a tick at which they step, at their exact samples.
 *
 * It knows nothing of what a step does. The grid is given as an object with:
 *
 *  - length(), division(): the pattern's steps, and its steps per whole note;
 *  - lane_count(), lane_length(i), lane_division(i): each lane's own;
 *  - leads(i): this lane steps before the others on a same point.
 *
 * What a sequencer keeps for each lane is its own Lane, a step_lane_counter
 * with more to it: it goes with its lane when the grid is edited.
 */
template <typename Lane = step_lane_counter>
class step_walker
{
public:
  static constexpr int max_lanes = max_step_lanes;
  static constexpr int max_division = max_step_division;

  //! Musical position the step counters count from: where the pattern started
  //! playing, or switched. NaN until the first tick with musical time.
  double origin = std::numeric_limits<double>::quiet_NaN();
  //! Points of the pattern's own grid since the origin: `current` before the
  //! modulo, so that a new length starts from where the pattern is.
  int64_t main_played{};
  //! Step of the pattern's own grid, which the lanes without a length or a
  //! division of their own follow.
  int current = 0;
  //! Set by a transport: the next tick moves the step counters to where the
  //! playhead landed.
  bool transport_requested{};
  //! Set when the grid changes under a playing pattern: lanes that are new or
  //! changed rate, and the pattern's own counter when its length or rate
  //! changed, join on the next tick where they would be had they always played.
  bool resync_main{};
  std::array<bool, max_lanes> resync_lane{};

  std::array<Lane, max_lanes> lanes{};

  //! Every lane on its first step.
  void reset() noexcept
  {
    lanes.fill(Lane{});
    main_played = 0;
    resync_lane.fill(false);
    resync_main = false;
  }

  //! Another pattern starts from its first step at this position.
  void restart(double position) noexcept
  {
    reset();
    current = 0;
    origin = position;
    m_rewinding = false;
    m_lost = false;
  }

  static double quarters_in_bar(const token_request& tk) noexcept
  {
    const auto& sig = tk.signature;
    return (sig.upper > 0 && sig.lower > 0) ? 4. * sig.upper / sig.lower : 4.;
  }

  //! Points of a grid of `division` per whole note in [from; to[, the grid
  //! starting again at every bar line: bars of `bar` quarters, one of them at
  //! `bar_line`. The same points get_quantification_dates() walks.
  static int64_t points_between(
      double from, double to, double bar_line, double bar, int division) noexcept
  {
    if(!(bar > 0.) || division <= 0 || !(to > from))
      return 0;
    const double unit = 4. / division;
    const auto per_bar = int64_t(std::ceil(bar / unit - 1e-9));
    const auto before = [&](double x) {
      const double rel = x - bar_line;
      const double bars = std::floor(rel / bar + 1e-12);
      const double within = std::max(0., rel - bars * bar);
      return int64_t(bars) * per_bar
             + std::min(per_bar, int64_t(std::ceil(within / unit - 1e-9)));
    };
    return before(to) - before(from);
  }

  //! The last point of such a grid before `at`.
  static double
  point_before(double at, double bar_line, double bar, int division) noexcept
  {
    if(!(bar > 0.) || division <= 0 || !ossia::safe_isfinite(bar_line))
      return at;
    const double unit = 4. / division;
    const double line = at > bar_line + 1e-9 ? bar_line : bar_line - bar;
    return line + (std::ceil((at - line) / unit - 1e-9) - 1.) * unit;
  }

  //! The bar line at or before the musical position the process starts at,
  //! date 0 of its tokens, which the steps count from. That position is not
  //! in the token: it is worked back from this tick's quarters per date unit,
  //! so it holds as long as the tempo and the signature have not changed
  //! since the process started.
  static double start_bar_line(const token_request& tk) noexcept
  {
    const double at = tk.musical_start_position;
    const double last_bar = ossia::safe_isfinite(tk.musical_start_last_bar)
                                    && tk.musical_start_last_bar <= at
                                ? tk.musical_start_last_bar
                                : at;
    const double span = double(tk.date.impl - tk.prev_date.impl);
    const double quarters = tk.musical_end_position - tk.musical_start_position;
    if(span == 0. || !ossia::safe_isfinite(quarters))
      return last_bar;
    const double per_unit = quarters / span;
    if(!(per_unit > 0.) || !ossia::safe_isfinite(per_unit))
      return last_bar;
    const double start = at - double(tk.prev_date.impl) * per_unit;
    const double bar = quarters_in_bar(tk);
    if(!ossia::safe_isfinite(start) || start >= last_bar)
      return last_bar;
    return last_bar + std::floor((start - last_bar) / bar + 1e-9) * bar;
  }

  //! Whether this tick is the first with a position to count from. The
  //! pattern then plays what it would had it played from the start of its
  //! process, wherever it joins.
  bool join(const token_request& tk) noexcept
  {
    if(ossia::safe_isfinite(origin) || !ossia::safe_isfinite(tk.musical_start_position))
      return false;
    origin = start_bar_line(tk);
    return true;
  }

  //! The counters as if the pattern had played from its origin up to where
  //! the tick starts.
  template <typename Grid>
  void reposition(const Grid& grid, const token_request& tk) noexcept
  {
    reset();
    current = 0;
    const double at = tk.musical_start_position;
    if(!ossia::safe_isfinite(origin) || !ossia::safe_isfinite(at))
    {
      origin = std::numeric_limits<double>::quiet_NaN();
      return;
    }
    if(grid.length() <= 0 || grid.division() <= 0)
      return;
    count_from_origin(grid, tk);
  }

  //! Once the pattern has an origin, before it walks a tick. The counters are put
  //! where the tick starts if it goes the other way than the last one, since only
  //! the position tells on which side of a point it turned, or if the last one had
  //! more points than are walked. True if they were.
  template <typename Grid>
  bool turn(const Grid& grid, const token_request& tk) noexcept
  {
    const bool turned = std::exchange(m_rewinding, tk.backward()) != tk.backward();
    const bool lost = std::exchange(m_lost, false);
    if((!turned && !lost) || !ossia::safe_isfinite(origin)
       || !ossia::safe_isfinite(tk.musical_start_position)
       || tk.musical_start_position == tk.musical_end_position || grid.length() <= 0
       || grid.division() <= 0)
      return false;
    count_from_origin(grid, tk);
    return true;
  }

private:
  template <typename Grid>
  void count_from_origin(const Grid& grid, const token_request& tk) noexcept
  {
    const double at = tk.musical_start_position;
    const double bar = quarters_in_bar(tk);
    const double bar_line = tk.musical_start_last_bar;
    const int64_t steps = points_between(origin, at, bar_line, bar, grid.division());
    m_counted_at = at;
    main_played = steps;
    current = int(steps % grid.length());
    const int n = std::min(int(grid.lane_count()), max_lanes);
    for(int i = 0; i < n; i++)
      lanes[i].played
          = points_between(origin, at, bar_line, bar, grid.lane_division(i));
  }

public:
  //! Puts the lanes flagged in resync_lane where they would be had they always
  //! played: a lane on the pattern's grid on its count, another on the points
  //! of its own grid since the origin. Calls resynced(i) for each.
  template <typename Grid, typename F>
  void resync(const Grid& grid, const token_request& tk, F&& resynced) noexcept
  {
    if(grid.length() <= 0 || grid.division() <= 0)
      return;
    if(resync_main)
    {
      resync_main = false;
      current = int(main_played % grid.length());
    }
    const double bar = quarters_in_bar(tk);
    const int n = std::min(int(grid.lane_count()), max_lanes);
    for(int i = 0; i < n; i++)
    {
      if(!resync_lane[i])
        continue;
      resync_lane[i] = false;
      const int div = grid.lane_division(i);
      lanes[i].played = div == grid.division() || !ossia::safe_isfinite(origin)
                               ? main_played
                               : points_between(
                                     origin, tk.musical_start_position,
                                     tk.musical_start_last_bar, bar, div);
      resynced(i);
    }
    for(int i = n; i < max_lanes; i++)
      resync_lane[i] = false;
  }

  /**
   * The grid was edited while it plays: what a lane does and where it is in
   * its loop goes with it when lanes are moved, added or removed. Lanes are
   * told apart by `key(grid, i)`; one whose key was changed stays where it is.
   *
   * The state of a lane that is gone is left past the last lane, for the
   * caller to end what it was doing.
   */
  template <typename Before, typename After, typename Key>
  void follow(const Before& before, const After& after, Key&& key) noexcept
  {
    const int count_before = std::min(int(before.lane_count()), max_lanes);
    const int count_after = std::min(int(after.lane_count()), max_lanes);

    if(before.length() != after.length() || before.division() != after.division())
      resync_main = true;

    bool same = count_before == count_after;
    for(int i = 0; same && i < count_after; i++)
      same = key(before, i) == key(after, i);
    if(same)
    {
      for(int i = 0; i < count_after; i++)
        if(before.lane_division(i) != after.lane_division(i))
          resync_lane[i] = true;
      return;
    }

    std::array<int16_t, max_lanes> source;
    source.fill(-1);
    std::array<bool, max_lanes> taken{};
    const int common = std::min(count_before, count_after);
    for(int i = 0; i < common; i++)
    {
      if(key(before, i) == key(after, i))
      {
        source[i] = int16_t(i);
        taken[i] = true;
      }
    }
    for(int i = 0; i < count_after; i++)
    {
      if(source[i] >= 0)
        continue;
      for(int j = 0; j < count_before; j++)
      {
        if(!taken[j] && key(before, j) == key(after, i))
        {
          source[i] = int16_t(j);
          taken[j] = true;
          break;
        }
      }
    }
    for(int i = 0; i < common; i++)
    {
      if(source[i] < 0 && !taken[i])
      {
        source[i] = int16_t(i);
        taken[i] = true;
      }
    }

    for(int i = 0; i < count_after; i++)
      if(source[i] < 0 || before.lane_division(source[i]) != after.lane_division(i))
        resync_lane[i] = true;

    const auto states = lanes;
    for(int i = 0; i < count_after; i++)
    {
      if(source[i] >= 0)
      {
        lanes[i] = states[source[i]];
        continue;
      }
      // When there is no musical time to resync on, every lane counts the
      // same steps.
      lanes[i] = Lane{};
      lanes[i].played = main_played;
    }
    int next = count_after;
    for(int j = 0; j < count_before && next < max_lanes; j++)
      if(!taken[j])
        lanes[next++] = states[j];
    for(; next < max_lanes; next++)
      lanes[next] = Lane{};
  }

  /**
   * Steps the lanes over the points of the tick whose sample, counted from its
   * start, is in [from; to[. The visitor has:
   *
   *  - before(position): in time order, ahead of what the point does;
   *  - main_point(): the pattern's own grid is about to step;
   *  - step(lane, n, position, unit, offset): lane `lane` starts its n-th step,
   *    at `position` in quarters, `unit` quarters long, `offset` samples into
   *    the tick;
   *  - after_point(offset).
   */
  template <typename Grid, typename Visitor>
  void walk(
      const Grid& grid, const token_request& tk, const step_tick& tick, int64_t from,
      int64_t to, Visitor&& visitor) noexcept
  {
    const int length = grid.length();
    const int division = grid.division();
    // The model keeps divisions within range; anything past it would walk a
    // thousand points a tick.
    if(length <= 0 || division <= 0 || division > max_division)
      return;
    if(current < 0 || current >= length)
      current = 0;
    const int lane_count = std::min(int(grid.lane_count()), max_lanes);

    // Every point of the tick, not just the first: a tick covers more than one
    // step as soon as the division is small, the buffer large or the tempo
    // high. Rewinding, the points come in decreasing musical order, and the
    // pattern walks back the same way. Lanes with a division of their own walk
    // their own grid, but in time order with the others: what is due goes out
    // before each point, so nothing pushed later can fall before it.
    int count = 0;
    bool all = true;
    const auto collect = [&](int div, bool main) {
      int points = 0;
      tk.for_each_quantification_date(div, [&](const auto& q) {
        points++;
        // Through the tick's one musical-position -> sample map, not through
        // the point's date: the date is truncated to a whole flick, so
        // flooring it into a sample rounds twice and puts the step a sample
        // before the metronome click on the same bar line.
        const int64_t offset = tk.physical_position(q.position, tick.ratio);
        if(offset < from || offset >= to)
          return;
        // Counted from there, it has not been reached yet
        if(tick.rewinding && m_counted_at == tk.musical_start_position
           && q.position >= m_counted_at - 1e-9)
          return;
        if(count < max_points)
          m_points[count++] = {q.position, offset, div, main};
        else
          all = false;
      });
      all &= points < token_request::max_quantification_points;
    };
    collect(division, true);
    // Without musical time every lane steps with the pattern
    const bool own_grids
        = tick.timed
          || (tick.rewinding && tk.musical_end_position < tk.musical_start_position);
    if(own_grids)
    {
      std::array<bool, max_division + 1> walked{};
      walked[division] = true;
      for(int i = 0; i < lane_count; i++)
      {
        const int div = grid.lane_division(i);
        if(div > 0 && div <= max_division && !walked[div])
        {
          walked[div] = true;
          collect(div, false);
        }
      }
      std::sort(
          m_points.begin(), m_points.begin() + count,
          [back = tick.rewinding](const grid_point& a, const grid_point& b) {
        if(a.position != b.position)
          return (a.position < b.position) != back;
        return a.main > b.main;
      });
    }

    const auto step = [&](int i, const grid_point& q) {
      // A lane without steps counts them too: those it is given are played from
      // where the others are.
      auto& c = lanes[i];
      if(tick.rewinding)
        c.played = std::max<int64_t>(0, c.played - 1);
      const int64_t n = c.played;
      c.last = n;
      c.last_at = q.position;
      if(!tick.rewinding)
        c.played++;
      if(grid.lane_length(i) > 0)
        visitor.step(i, n, q.position, 4. / q.division, q.offset);
    };

    for(int k = 0; k < count; k++)
    {
      const grid_point& q = m_points[k];
      visitor.before(q.position);

      if(!q.main)
      {
        for(int leads = 1; leads >= 0; leads--)
          for(int i = 0; i < lane_count; i++)
            if(grid.leads(i) == bool(leads) && grid.lane_division(i) == q.division)
              step(i, q);
        visitor.after_point(q.offset);
        continue;
      }

      // Forward, the step about to play is the current one and the next tick
      // plays the one after. Rewinding mirrors that: step back first, so going
      // out and back over the same ground crosses the same steps.
      if(tick.rewinding)
      {
        current = (current + length - 1) % length;
        main_played = std::max<int64_t>(0, main_played - 1);
      }
      visitor.main_point();

      for(int leads = 1; leads >= 0; leads--)
        for(int i = 0; i < lane_count; i++)
          if(grid.leads(i) == bool(leads)
             && (!own_grids || grid.lane_division(i) == division))
            step(i, q);
      visitor.after_point(q.offset);

      if(!tick.rewinding)
      {
        current = (current + 1) % length;
        main_played++;
      }
    }

    m_lost |= !all;
  }

private:
  //! The grid points of a tick, across the divisions the lanes walk.
  struct grid_point
  {
    double position{};
    int64_t offset{};
    int division{};
    //! A point of the pattern's own grid, which moves `current`.
    bool main{};
  };
  static constexpr int max_points = 2048;
  //! Where the counters were last put from the position, in quarters.
  double m_counted_at = std::numeric_limits<double>::quiet_NaN();
  bool m_rewinding{};
  //! The last tick had more points than were walked.
  bool m_lost{};
  std::array<grid_point, max_points> m_points{};
};
}
