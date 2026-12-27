// When the lanes of a step grid step, at which samples, and where a change of
// pattern falls between them.

#include <ossia/dataflow/step_grid.hpp>
#include <ossia/dataflow/step_pattern_switch.hpp>

#include <catch2/catch_test_macros.hpp>

#include <vector>

namespace
{
struct lane
{
  int key{}, length{}, division{};
  bool leads{};
};
struct grid
{
  int len{16}, div{16};
  std::vector<lane> lanes;
  int length() const noexcept { return len; }
  int division() const noexcept { return div; }
  int lane_count() const noexcept { return int(lanes.size()); }
  int lane_length(int i) const noexcept { return lanes[i].length ? lanes[i].length : len; }
  int lane_division(int i) const noexcept
  {
    return lanes[i].division ? lanes[i].division : div;
  }
  bool leads(int i) const noexcept { return lanes[i].leads; }
};

struct stepped
{
  int lane{};
  int64_t n{}, sample{};
  bool operator==(const stepped&) const noexcept = default;
};

struct recorder
{
  std::vector<stepped>& out;
  void before(double) const { }
  void main_point() const { }
  void step(int i, int64_t n, double, double, int64_t offset) const
  {
    out.push_back({i, n, offset});
  }
  void after_point(int64_t) const { }
};

//! 6000 samples per quarter: a sixteenth every 1500.
ossia::token_request ticks(int64_t from, int64_t to)
{
  constexpr double q = 6000.;
  ossia::token_request tk{
      ossia::time_value{from}, ossia::time_value{to}, ossia::time_value{1 << 30},
      ossia::time_value{0},    to >= from ? 1. : -1., ossia::time_signature{4, 4},
      120.};
  tk.start_sample = 0;
  tk.length_sample = int32_t(std::abs(to - from));
  tk.musical_start_position = from / q;
  tk.musical_end_position = to / q;
  tk.musical_start_last_bar = std::floor(tk.musical_start_position / 4.) * 4.;
  tk.musical_end_last_bar = std::floor(tk.musical_end_position / 4.) * 4.;
  return tk;
}

template <typename W>
std::vector<stepped> play(W& w, const grid& g, int64_t from, int64_t to)
{
  std::vector<stepped> res;
  const auto tk = ticks(from, to);
  w.join(tk);
  w.turn(g, tk);
  w.walk(
      g, tk, ossia::step_tick{tk, 1.}, 0, std::numeric_limits<int64_t>::max(),
      recorder{res});
  return res;
}
}

TEST_CASE("step grid: lanes step at the samples of their own division", "[step]")
{
  ossia::step_walker<> w;
  const grid g{4, 16, {{1}, {2, 3, 8}, {3, 0, 0, true}}};
  CHECK(
      play(w, g, 1000, 5000)
      == std::vector<stepped>{
          {2, 0, 500}, {0, 0, 500}, {2, 1, 2000}, {0, 1, 2000}, {1, 0, 2000},
          {2, 2, 3500}, {0, 2, 3500}});
}

TEST_CASE("step grid: rewinding crosses the same steps", "[step]")
{
  ossia::step_walker<> w;
  const grid g{4, 16, {{1}}};
  play(w, g, 0, 4000);
  CHECK(w.current == 3);
  const auto back = play(w, g, 4000, 1000);
  REQUIRE(back.size() == 2);
  CHECK(back[0].n == 2);
  CHECK(back[1].n == 1);
}

TEST_CASE("step grid: rewinding, a lane keeps to its own division", "[step][speed]")
{
  ossia::step_walker<> w;
  const grid g{4, 16, {{1}, {2, 3, 8}, {3, 5, 7}}};
  play(w, g, 0, 23000);
  play(w, g, 23000, 7000);

  ossia::step_walker<> there;
  const auto tk = ticks(7000, 7100);
  there.join(tk);
  there.reposition(g, tk);
  CHECK(w.main_played == there.main_played);
  for(int i = 0; i < 3; i++)
  {
    CAPTURE(i);
    CHECK(w.lanes[i].played == there.lanes[i].played);
  }
}

TEST_CASE("step grid: turning anywhere, the steps are where they were", "[step][speed]")
{
  ossia::step_walker<> w;
  const grid g{4, 16, {{1}, {2, 3, 8}}};
  // On the point of a step, and between two
  for(int64_t turn : {1500, 1501, 3000, 4000})
    for(int64_t back : {0, 1, 1500, 1600, 3000})
    {
      CAPTURE(turn, back);
      play(w, g, 0, turn);
      if(back < turn)
      {
        play(w, g, turn, back);
        play(w, g, back, turn);
      }
      play(w, g, turn, 9000);
      CHECK(w.main_played == 6);
      CHECK(w.lanes[0].played == 6);
      CHECK(w.lanes[1].played == 3);
      play(w, g, 9000, 0);
    }
}

TEST_CASE("step grid: after more points than are walked, it lands on its step", "[step][speed]")
{
  ossia::step_walker<> w;
  const grid g{4, 16, {{1}, {2, 3, 8}}};
  play(w, g, 0, 1500 * 4001);
  play(w, g, 1500 * 4001, 1500 * 4002);
  CHECK(w.main_played == 4002);
  CHECK(w.lanes[0].played == 4002);
  CHECK(w.lanes[1].played == 2001);
}

TEST_CASE("step grid: a jump lands on the step that would play there", "[step]")
{
  ossia::step_walker<> w;
  const grid g{5, 16, {{1}, {2, 0, 8}}};
  const auto tk = ticks(1500 * 7, 1500 * 7 + 100);
  w.join(tk);
  w.reposition(g, tk);
  CHECK(w.current == 2);
  CHECK(w.lanes[0].played == 7);
  CHECK(w.lanes[1].played == 4);
}

TEST_CASE("step grid: lanes keep their place when they are moved", "[step]")
{
  ossia::step_walker<> w;
  const grid before{16, 16, {{1}, {2}, {3}}};
  play(w, before, 0, 3100);
  w.lanes[0].played = 100;
  w.lanes[2].played = 300;
  // 3 first, 2 gone, a new one last.
  const grid after{16, 16, {{3}, {1}, {9}}};
  w.follow(before, after, [](const grid& g, int i) { return g.lanes[i].key; });
  CHECK(w.lanes[0].played == 300);
  CHECK(w.lanes[1].played == 100);
  CHECK(w.resync_lane[2]);
  CHECK(!w.resync_lane[0]);
}

TEST_CASE("step grid: euclidean rhythms", "[step]")
{
  std::vector<int> hits;
  for(int i = 0; i < 8; i++)
    if(ossia::euclid_hit(i, 8, 3, 0))
      hits.push_back(i);
  CHECK(hits == std::vector<int>{0, 3, 6});
  static_assert(!ossia::euclid_hit(0, 0, 3, 0));
}

TEST_CASE("step grid: a pattern changes where it is asked", "[step]")
{
  ossia::step_pattern_switch s;
  ossia::value_port in;
  const auto tk = ticks(1000, 1512);
  const auto begin = [&] {
    s.read_patterns(in, 4);
    s.begin_tick(tk, 0, 1., 4);
  };

  SECTION("without a rate, at the sample of the value")
  {
    s.switch_rate = 0.;
    in.write_value(2, 488);
    begin();
    const auto at = s.next_switch(tk, 1., 4);
    REQUIRE(at);
    CHECK(at->offset == 488);
    CHECK(s.pending_pattern == 2);
    CHECK(tk.physical_position(at->position, 1.) == 488);
  }
  SECTION("with one, at its next point from there: sample 500, 1500 of the score")
  {
    s.switch_rate = 16.;
    in.write_value(2, 499);
    begin();
    const auto at = s.next_switch(tk, 1., 4);
    REQUIRE(at);
    CHECK(at->offset == 500);
  }
  SECTION("past the point, it waits")
  {
    s.switch_rate = 16.;
    in.write_value(2, 501);
    begin();
    CHECK(!s.next_switch(tk, 1., 4));
    CHECK(s.pending_pattern == 2);
  }
  SECTION("asked by a scene, where it says, whatever the rate")
  {
    s.switch_rate = 1.;
    in.write_direct(2, 488, 0);
    in.set_exact(488);
    begin();
    const auto at = s.next_switch(tk, 1., 4);
    REQUIRE(at);
    CHECK(at->offset == 488);
  }
  SECTION("asked by something else in the same buffer, it waits")
  {
    s.switch_rate = 1.;
    in.write_direct(2, 100, 0);
    in.set_exact(100);
    in.write_value(3, 300);
    begin();
    const auto at = s.next_switch(tk, 1., 4);
    REQUIRE(at);
    CHECK(at->offset == 100);
    s.current_pattern = std::exchange(s.pending_pattern, -1);
    CHECK(!s.next_switch(tk, 1., 4));
    CHECK(s.pending_pattern == 3);
  }
  SECTION("asked from outside after a scene, it waits")
  {
    s.switch_rate = 1.;
    in.write_direct(2, 100, 0);
    in.set_exact(100);
    begin();
    REQUIRE(s.next_switch(tk, 1., 4));
    s.current_pattern = std::exchange(s.pending_pattern, -1);
    in.clear();
    s.request_pattern(1, 4);
    begin();
    CHECK(!s.next_switch(tk, 1., 4));
    CHECK(s.pending_pattern == 1);
  }
}
