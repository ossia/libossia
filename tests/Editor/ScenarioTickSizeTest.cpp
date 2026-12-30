// The same scenes played with ticks of 2 samples and with larger ones: the
// clips play the same, at the same gain, and the same is told at the same date.
#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/token_request.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/expression/expression_generic.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace ossia;

namespace
{
//! Flicks in a sample, so that no speed rounds a date to another sample
constexpr int64_t unit = 100;
constexpr int64_t endless = 100000;
using kind = scenario_execution_event;

ossia::time_value samples(int64_t n)
{
  return ossia::time_value{n * unit};
}

struct probe final : time_process
{
  std::vector<token_request> tokens;
  void state(const token_request& tk) override { tokens.push_back(tk); }
  void offset_impl(ossia::time_value) override { }
  void transport_impl(ossia::time_value) override { }
};

//! Does something once what it is in starts
struct starter final : time_process
{
  std::function<void()> f;
  void start() override { f(); }
  void state(const token_request&) override { }
  void offset_impl(ossia::time_value) override { }
  void transport_impl(ossia::time_value) override { }
};

struct clip
{
  std::shared_ptr<time_interval> itv;
  std::shared_ptr<probe> p;
  //! Null for one that follows another in the timeline
  time_sync* start{};
  nodes::interval& node() const { return static_cast<nodes::interval&>(*itv->node); }
};

struct scene
{
  std::shared_ptr<scenario> sc = std::make_shared<scenario>();
  std::vector<clip> clips;

  static std::shared_ptr<time_event> add_event(time_sync& sync)
  {
    auto e = std::make_shared<time_event>(
        time_event::exec_callback{}, sync, expressions::make_expression_true());
    sync.insert(sync.get_time_events().end(), e);
    return e;
  }

  clip& add(int64_t length, double speed = 1., bool loops = false, int after = -1)
  {
    clip c;
    time_sync* start{};
    if(after >= 0)
    {
      start = &clips[after].itv->get_end_event().get_time_sync();
    }
    else
    {
      auto s = std::make_shared<time_sync>();
      s->set_start(true);
      s->set_expression(expressions::make_expression_false());
      sc->add_time_sync(s);
      start = c.start = s.get();
    }
    auto end = std::make_shared<time_sync>();
    sc->add_time_sync(end);
    const auto d = samples(length);
    c.itv = time_interval::create({}, *add_event(*start), *add_event(*end), d, d, d);
    c.itv->set_speed(speed);
    c.p = std::make_shared<probe>();
    c.itv->add_time_process(c.p);
    sc->add_time_interval(c.itv);
    if(loops)
    {
      auto back = time_interval::create(
          {}, c.itv->get_end_event(), c.itv->get_start_event(), 0_tv, 0_tv, 0_tv);
      back->graphal = true;
      sc->add_time_interval(back);
    }
    return clips.emplace_back(std::move(c));
  }

  int index(const time_interval* itv) const
  {
    for(std::size_t i = 0; i < clips.size(); i++)
      if(clips[i].itv.get() == itv)
        return int(i);
    return -1;
  }

  // A quarter is 1000 samples
  void tick(int64_t from, int64_t to)
  {
    token_request tk{samples(from), samples(to), samples(1000000),
                     0_tv,          1.,          time_signature{4, 4},
                     120.};
    tk.musical_start_position = from / 1000.;
    tk.musical_end_position = to / 1000.;
    tk.musical_start_last_bar = std::floor(from / 4000.) * 4;
    tk.musical_end_last_bar = std::floor(to / 4000.) * 4;
    tk.start_sample = 0;
    tk.length_sample = int32_t(to - from);
    sc->state(tk);
  }

  void clear()
  {
    sc->node->requested_tokens.clear();
    for(auto& c : clips)
    {
      c.p->tokens.clear();
      c.node().requested_tokens.clear();
    }
  }
};

struct options
{
  bool stops{}, fades{}, loops{}, legato{}, relaunches{}, triggers{}, backwards{},
      callbacks{}, modes{}, chains{}, finishes{}, speeds{},
      nested{};
};

struct played
{
  struct sample
  {
    double position{};
    double gain{};
    bool on{};
    bool twice{};
  };
  struct told
  {
    int clip;
    int kind;
    int64_t date;
  };
  std::vector<std::vector<sample>> clips;
  std::vector<told> events;
  //! Points of the grid of the content, by clip
  std::vector<std::vector<double>> grid;
  std::vector<std::pair<int, int64_t>> finishes;
  bool took_back_a_fade{};
  struct asked
  {
    int clip;
    int target;
    int64_t date;
  };
  std::vector<asked> callbacks;
};

constexpr int64_t length = 5000;

played play(unsigned seed, int tick, const options& with)
{
  std::mt19937 rng{seed};
  const auto pick = [&](int n) { return int(rng() % unsigned(n)); };
  const auto maybe = [&](bool option) { return pick(2) && option; };

  scene s;
  auto& sc = *s.sc;
  const int mode = pick(3);
  if(maybe(with.modes))
    sc.set_execution_mode(scenario_execution_mode(mode));

  const int count = 1 + pick(3);
  std::vector<bool> loops;
  for(int i = 0; i < count; i++)
  {
    const bool chained = pick(3) == 0 && with.chains && i > 0;
    int after = pick(std::max(i, 1));
    if(!chained || loops[after])
      after = -1;
    loops.push_back(maybe(with.loops) && after < 0);
    const int64_t d = loops.back() || pick(3) == 0 ? 400 + pick(1200) : endless;
    double speed = maybe(with.backwards) ? -1. : 1.;
    if(maybe(with.speeds))
      speed *= pick(2) ? 2. : 0.5;
    s.add(d, speed, loops.back(), after);
    s.clips.back().itv->exclusive_group = after < 0 ? pick(2) : -1;
  }

  played res;
  res.clips.resize(count, std::vector<played::sample>(length + 1024));
  res.grid.resize(count);

  struct callback
  {
    int clip, kind, what, target;
    int64_t delay, fade;
    bool done{};
  };
  std::vector<callback> callbacks;
  for(int i = pick(3); i > 0; i--)
  {
    // Later than any tick is long: what is asked for earlier comes with the next
    const callback c{pick(count), pick(4),           pick(3),
                     pick(count), 1100 + pick(900), pick(2) ? 100 + pick(500) : 0};
    if(with.callbacks)
      callbacks.push_back(c);
  }
  int64_t start = 0;

  // In a clip of a scene whose own requests cut the ticks as well
  std::unique_ptr<scene> outer;
  if(with.nested)
  {
    std::mt19937 outer_rng{seed};
    outer = std::make_unique<scene>();
    outer->add(endless);
    outer->clips[0].itv->add_time_process(s.sc);
    outer->add(97, 1., true);
    outer->sc->start();
    outer->sc->request_start_interval_at(*outer->clips[1].itv, 0_tv);
    for(int64_t at = 150; at < length; at += 100 + outer_rng() % 900)
    {
      auto& itv = *outer->add(50).itv;
      outer->sc->request_start_interval_at(itv, samples(at));
    }
  }
  const auto tick_start = [&] {
    return outer ? outer->clips[0].p->tokens.back().prev_date : samples(start);
  };
  sc.on_interval_event = [&](const scenario_execution_event& e) {
    const int k = s.index(e.interval);
    if(k < 0)
      return;
    const auto at = tick_start() + e.into;
    res.events.push_back({k, int(e.kind), (at.impl + unit / 2) / unit});
    for(auto& c : callbacks)
    {
      if(c.done || c.clip != k || c.kind != int(e.kind))
        continue;
      c.done = true;
      res.callbacks.push_back({k, c.target, res.events.back().date});
      auto& target = *s.clips[c.target].itv;
      if(c.what == 0)
        sc.request_start_interval_at(target, at + samples(c.delay));
      else if(c.what == 1)
        sc.request_stop_interval_at(target, at + samples(c.delay));
      else
      {
        res.took_back_a_fade
            |= sc.stop_pending(target) && s.clips[c.target].node().fading();
        sc.cancel_interval_requests(target);
      }
      if(c.what < 2 && c.fade)
        sc.set_request_fade(target, samples(c.fade));
    }
  };

  const auto ask = [&] {
    int64_t at = pick(400);
    for(int i = 0, n = 2 + pick(5); i < n; i++)
    {
      const int k = pick(count);
      auto& itv = *s.clips[k].itv;
      const bool launches = i == 0 || pick(2) || !with.stops;
      const auto from
          = samples(pick(2) ? 0 : pick(5000) % (itv.get_nominal_duration().impl / unit));
      const int other = pick(count);
      auto* const legato = maybe(with.legato) ? s.clips[other].itv.get() : nullptr;
      const int64_t fade = maybe(with.fades) ? 50 + pick(700) : 0;
      const bool finish = pick(3) == 0 && with.finishes && !launches;
      const bool follows = pick(3) == 0 && with.chains && launches && other != k;
      if(launches)
      {
        if(!with.relaunches && sc.start_pending(itv))
          continue;
        if(follows)
          sc.request_start_interval_after(itv, *s.clips[other].itv, from);
        else
          sc.request_start_interval_at(itv, samples(at), from, legato);
      }
      else
      {
        sc.request_stop_interval_at(
            itv, samples(at),
            finish ? interval_stop_mode::finish : interval_stop_mode::stop);
        if(finish)
          res.finishes.push_back({k, at});
      }
      if(fade && !finish && !follows)
        sc.set_request_fade(itv, samples(fade));
      at += pick(3) == 0 ? pick(150) : pick(1200);
    }
    const int triggered = pick(count);
    const double rate = 1. + pick(3);
    if(maybe(with.triggers) && s.clips[triggered].start)
    {
      s.clips[triggered].start->set_sync_rate(rate);
      s.clips[triggered].start->start_trigger_request();
    }
  };
  if(outer)
  {
    auto p = std::make_shared<starter>();
    p->f = ask;
    outer->clips[0].itv->add_time_process(p);
    outer->sc->request_start_interval_at(*outer->clips[0].itv, 0_tv);
  }
  else
  {
    sc.start();
    ask();
  }

  execution_state st;
  st.bufferSize = tick;
  st.modelToSamplesRatio = 1. / unit;
  st.samplesToModelRatio = unit;
  for(; start < length + 24; start += tick)
  {
    s.clear();
    if(outer)
    {
      outer->clear();
      outer->tick(start, start + tick);
    }
    else
    {
      s.tick(start, start + tick);
    }
    for(int k = 0; k < count; k++)
    {
      auto& node = s.clips[k].node();
      auto& in = *node.audio_in;
      in.set_channels(1);
      in.channel(0).assign(tick, 1.);
      for(auto& chan : node.audio_out->get())
        std::fill(chan.begin(), chan.end(), 0.);
      node.begin_execution();
      for(const auto& t : node.requested_tokens)
        node.run(t, exec_state_facade{&st});
      const auto& out = *node.audio_out;

      for(const auto& t : s.clips[k].p->tokens)
      {
        // Held at its beginning by a clip that has come back to it
        if(t.prev_date == 0_tv && t.date == 0_tv && s.clips[k].itv->get_speed(0_tv) < 0)
          continue;
        const double by_sample
            = double((t.date - t.prev_date).impl) / t.length_sample / unit;
        for(int64_t i = 0; i < t.length_sample; i++)
        {
          const int64_t in_tick = t.start_sample + i;
          if(start + in_tick >= std::ssize(res.clips[k]))
            break;
          auto& x = res.clips[k][start + in_tick];
          x.twice = x.on;
          x.on = true;
          x.position = double(t.prev_date.impl) / unit + by_sample * i;
          x.gain = in_tick < std::ssize(out.channel(0)) ? out.channel(0)[in_tick] : -1.;
        }
        if(t.date > t.prev_date)
          t.for_each_quantification_date(16., [&](const quantification_point& p) {
            res.grid[k].push_back(p.position);
          });
      }
    }
  }
  sc.on_interval_event = {};
  if(outer)
    outer->sc->stop();
  sc.stop();
  return res;
}

//! What does not depend on the requests of the scene alone. In these, a clip
//! can still play to the end of the tick in which it is stopped or restarted.
bool left_out(const played& r)
{
  // A stop taken back by a callback while it fades out: the rest of the tick
  // is already played by then.
  if(r.took_back_a_fade)
    return true;

  // Clips that end in the same tick are not told in the order of their dates:
  // of what two callbacks ask of the same clip, the last wins.
  for(const auto& a : r.callbacks)
    for(const auto& b : r.callbacks)
      if(a.clip != b.clip && a.target == b.target && std::abs(a.date - b.date) < 1024)
        return true;

  std::vector<bool> on(r.clips.size());
  std::vector<int64_t> ended(r.clips.size(), -1024);
  for(std::size_t i = 0; i < r.events.size(); i++)
  {
    const auto& e = r.events[i];
    const auto with = [&](int k, auto pred) {
      for(std::size_t j = 0; j < r.events.size(); j++)
        if(const auto& o = r.events[j];
           o.kind == k && std::abs(o.date - e.date) <= 1 && pred(o, j))
          return true;
      return false;
    };
    if(e.kind == kind::started)
    {
      const auto by_hand = [&](const played::told& o) {
        return ossia::any_of(r.finishes, [&](const auto& f) {
          return f.first == o.clip && std::abs(f.second - o.date) <= 1;
        });
      };
      const auto other = [&](const auto& o, std::size_t) { return o.clip != e.clip; };
      const auto itself = [&](const auto& o, std::size_t) { return o.clip == e.clip; };
      const auto itself_later
          = [&](const auto& o, std::size_t j) { return o.clip == e.clip && j > i; };
      // The timeline starts a clip that plays, or did in this tick
      if((on[e.clip] || e.date - ended[e.clip] < 1024) && with(kind::ended, other))
        return true;
      // Started by the end of a clip whose loop, there as well, stops it
      if(with(kind::stopped, itself_later) && with(kind::ended, other))
        return true;
      // The same for the end of a clip that is finished by hand
      if(with(kind::stopped, itself)
         && with(kind::ended, [&](const auto& o, std::size_t) {
              return o.clip != e.clip && by_hand(o);
            }))
        return true;
    }
    if(e.kind == kind::ended)
      ended[e.clip] = e.date;
    on[e.clip] = e.kind == kind::started || e.kind == kind::looped;
  }
  return false;
}

//! Within 3 samples. Empty when they are the same.
std::string difference(const played& a, const played& b)
{
  constexpr int off = 3;
  const auto say = [](const char* what, std::size_t clip, double at) {
    return std::string{what} + " of clip " + std::to_string(clip) + " at "
           + std::to_string(at);
  };
  for(std::size_t k = 0; k < a.clips.size(); k++)
  {
    const auto found = [&](const played::sample& x, const auto& in, int64_t at) {
      for(int64_t j = at - off; j <= at + off; j++)
        if(const auto& y = in[j];
           x.on == y.on && !y.twice
           && (!x.on
               || (std::abs(x.position - y.position) <= 2 * off
                   && std::abs(x.gain - y.gain) <= 0.03)))
          return true;
      return false;
    };
    for(int64_t i = off; i < length - off; i++)
    {
      const auto &x = a.clips[k][i], &y = b.clips[k][i];
      if(y.twice)
        return say("played twice, sample", k, double(i));
      if(!found(x, b.clips[k], i) || !found(y, a.clips[k], i))
        return say(
            x.on != y.on                                  ? "played or not, sample"
            : std::abs(x.position - y.position) > 2 * off ? "position"
                                                          : "gain",
            k, double(i));
    }
  }
  // Each point of the grid once, but for those where a clip starts or stops
  for(std::size_t k = 0; k < a.grid.size(); k++)
  {
    const auto at_an_event = [&](double at) {
      return ossia::any_of(a.events, [&](const auto& e) {
        return e.clip == int(k) && std::abs(double(e.date) - at) <= 2 * off;
      });
    };
    for(const auto* points : {&a.grid[k], &b.grid[k]})
    {
      const auto& others = points == &a.grid[k] ? b.grid[k] : a.grid[k];
      for(const double p : *points)
      {
        const auto same = [p](double x) { return std::abs(x - p) < 1e-6; };
        if(p * 1000. >= length - 10 || at_an_event(p * 1000.))
          continue;
        if(std::ranges::count_if(*points, same) != 1
           || std::ranges::count_if(others, same) != 1)
          return say("point of the grid", k, p * 1000.);
      }
    }
  }
  const auto missing = [&](const played& in, const played& from) -> std::string {
    std::vector<bool> used(from.events.size());
    for(const auto& e : in.events)
    {
      if(e.date >= length - 10)
        continue;
      std::size_t j = 0;
      while(j < from.events.size()
            && (used[j] || from.events[j].clip != e.clip || from.events[j].kind != e.kind
                || std::abs(from.events[j].date - e.date) > off))
        j++;
      if(j == from.events.size())
        return say("event", e.clip, double(e.date)) + ", kind " + std::to_string(e.kind);
      used[j] = true;
    }
    return {};
  };
  if(auto s = missing(a, b); !s.empty())
    return s + ", with small ticks only";
  if(auto s = missing(b, a); !s.empty())
    return s + ", with large ticks only";
  return {};
}

void compare(unsigned seeds, const options& with)
{
  int skipped = 0;
  for(unsigned seed = 0; seed < seeds; seed++)
  {
    const auto expected = play(seed, 2, with);
    if(left_out(expected))
    {
      skipped++;
      continue;
    }
    for(int tick : {64, 300, 1024})
    {
      INFO("seed " << seed << ", ticks of " << tick);
      CHECK(difference(expected, play(seed, tick, with)) == "");
    }
  }
  CHECK(skipped * 10 <= int(seeds));
}
}

TEST_CASE("a scene plays the same with any size of tick", "[scenario][launch]")
{
  SECTION("launches")
  {
    compare(20, {});
  }
  SECTION("stops, fades and loops")
  {
    compare(80, {.stops = true, .fades = true, .loops = true, .relaunches = true});
  }
  SECTION("legato, backwards")
  {
    compare(
        60, {.stops = true,
             .loops = true,
             .legato = true,
             .backwards = true,
             .finishes = true});
  }
  SECTION("callbacks that ask for more and cancel")
  {
    compare(60, {.stops = true, .fades = true, .callbacks = true});
  }
  SECTION("what starts after another")
  {
    compare(60, {.stops = true, .loops = true, .triggers = true, .chains = true});
  }
  SECTION("everything")
  {
    compare(
        300, {.stops = true,
              .fades = true,
              .loops = true,
              .legato = true,
              .relaunches = true,
              .triggers = true,
              .backwards = true,
              .callbacks = true,
              .modes = true,
              .chains = true,
              .finishes = true,
              .speeds = true});
  }
  SECTION("in a clip of another scene")
  {
    compare(
        100, {.stops = true,
              .fades = true,
              .loops = true,
              .legato = true,
              .relaunches = true,
              .triggers = true,
              .backwards = true,
              .callbacks = true,
              .modes = true,
              .chains = true,
              .finishes = true,
              .speeds = true,
              .nested = true});
  }
}

TEST_CASE("the parts of a tick cover it and its grid once", "[scenario][launch]")
{
  // A grid point is on each request, where the tick is cut
  scene s;
  s.add(endless);
  s.add(130, 1., true);
  auto& other = *s.add(endless).itv;
  s.sc->start();
  for(auto& c : s.clips)
    s.sc->request_start_interval_at(*c.itv, 0_tv);
  s.sc->request_stop_interval_at(other, samples(250));
  s.sc->request_start_interval_at(other, samples(500));
  s.sc->request_stop_interval_at(other, samples(750));

  s.tick(0, 1024);
  const auto& tokens = s.clips[0].p->tokens;
  CHECK(tokens.size() == 4);
  std::vector<int64_t> grid;
  ossia::time_value date{};
  int32_t sample = 0;
  double position = 0.;
  for(const auto& t : tokens)
  {
    CHECK(t.prev_date == date);
    CHECK(t.offset == date);
    CHECK(t.start_sample == sample);
    CHECK(std::abs(t.musical_start_position - position) < 1e-6);
    CHECK(t.tempo == 120.);
    CHECK(t.signature == time_signature{4, 4});
    date = t.date;
    sample = t.start_sample + t.length_sample;
    position = t.musical_end_position;
    t.for_each_quantification_date(16., [&](const quantification_point& p) {
      grid.push_back(std::llround(p.position * 1000.));
      CHECK(std::abs(p.date.impl - samples(grid.back()).impl) <= 1);
    });
  }
  CHECK(date == samples(1024));
  CHECK(sample == 1024);
  CHECK(grid == std::vector<int64_t>{0, 250, 500, 750, 1000});
  // Asked of the scenario once
  CHECK(s.sc->node->requested_tokens.size() == 1);
  CHECK(s.sc->event_tick() == 0);
  s.sc->stop();
}

TEST_CASE("a tick without a request after an end is not cut", "[scenario][launch]")
{
  scene s;
  s.add(endless);
  s.add(700, 1., true);
  s.sc->start();
  s.sc->request_start_interval_at(*s.clips[0].itv, samples(100));
  s.sc->request_start_interval_at(*s.clips[1].itv, samples(200));
  s.tick(0, 1024);
  s.clear();
  s.tick(1024, 2048);
  CHECK(s.clips[0].p->tokens.size() == 1);

  // Stopped before the loop: nothing depends on it
  s.sc->request_stop_interval_at(*s.clips[1].itv, samples(2100));
  s.clear();
  s.tick(2048, 3072);
  CHECK(s.clips[0].p->tokens.size() == 1);
  s.sc->stop();
}

TEST_CASE("more requests in a tick than it has parts are all carried out", "[scenario][launch]")
{
  scene s;
  s.add(endless);
  s.add(20, 1., true);
  constexpr int count = 30;
  for(int i = 0; i < count; i++)
    s.add(300, 1., true);
  s.sc->start();
  for(auto& c : s.clips)
    s.sc->request_start_interval_at(*c.itv, 0_tv);
  s.tick(0, 64);
  for(int i = 0; i < count; i++)
    s.sc->request_stop_interval_at(*s.clips[2 + i].itv, samples(400 + 10 * i));
  s.clear();
  s.tick(64, 1088);
  CHECK(s.clips[0].p->tokens.size() == 8);
  s.clear();
  s.tick(1088, 2112);
  s.clear();
  s.tick(2112, 3136);
  for(int i = 0; i < count; i++)
  {
    CAPTURE(i);
    CHECK_FALSE(s.clips[2 + i].itv->running());
    CHECK(s.clips[2 + i].p->tokens.empty());
  }
  s.sc->stop();
}

namespace
{
struct counted_expression final : expressions::expression_generic_base
{
  explicit counted_expression(int& n)
      : evaluations{n}
  {
  }
  int& evaluations;
  void update() override { }
  bool evaluate() const override
  {
    evaluations++;
    return false;
  }
  void on_first_callback_added(expressions::expression_generic&) override { }
  void on_removing_last_callback(expressions::expression_generic&) override { }
};
}

TEST_CASE("an expression is evaluated once in a tick with parts", "[scenario][launch]")
{
  scene s;
  s.add(endless);
  s.add(130, 1., true);
  auto& other = *s.add(endless).itv;
  int evaluations = 0;
  s.clips[0].start->set_expression(expressions::make_expression_generic<counted_expression>(evaluations));
  s.sc->start();
  s.sc->request_start_interval_at(*s.clips[1].itv, 0_tv);
  s.tick(0, 64);
  const int alone = evaluations;
  REQUIRE(alone > 0);
  s.sc->request_start_interval_at(other, samples(500));
  s.sc->request_stop_interval_at(other, samples(750));
  s.tick(64, 1088);
  CHECK(evaluations == 2 * alone);
  s.sc->stop();
}
