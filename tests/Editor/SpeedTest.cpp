// The speed of an interval is anything at any moment: what plays in it stays
// finite and bounded, a buffer costs a bounded time, nothing is left on, and
// back at speed 1 all is as after a seek to that date.
#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_static.hpp>
#include <ossia/dataflow/graph/tick_methods.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/nodes/midi.hpp>
#include <ossia/dataflow/nodes/sound_ref.hpp>
#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/editor/curve/curve_segment/linear.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/expression/expression_generic.hpp>
#include <ossia/editor/scenario/launcher.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/editor/scenario/track.hpp>
#include <ossia/math/safe_math.hpp>

#include <libremidi/libremidi.hpp>

#if __has_include(<catch2/catch_test_macros.hpp>)
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#else
#include "include_catch.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace
{
using namespace ossia;
constexpr int rate = 48000;
constexpr int64_t flicks = flicks_per_second<int64_t> / rate;
constexpr int quarter = 1000;
constexpr double level = 0.25;

ossia::time_value at(double samples)
{
  return ossia::time_value{int64_t(samples * flicks)};
}

struct audio_sink final : nonowning_graph_node
{
  audio_inlet in;
  std::vector<double> samples;
  audio_sink() { m_inlets.push_back(&in); }
  std::string label() const noexcept override { return "audio_sink"; }
  void run(const token_request&, exec_state_facade e) noexcept override
  {
    const auto begin = samples.size();
    samples.resize(begin + e.bufferSize());
    if(in->channels() > 0)
      std::copy_n(
          in->channel(0).begin(),
          std::min<std::size_t>(in->channel(0).size(), e.bufferSize()),
          samples.begin() + begin);
  }
};

struct midi_sink final : nonowning_graph_node
{
  midi_inlet in;
  //! Note ons without their off, by pitch
  std::map<int, int> held;
  int most_held{};
  midi_sink() { m_inlets.push_back(&in); }
  std::string label() const noexcept override { return "midi_sink"; }
  void run(const token_request&, exec_state_facade) noexcept override
  {
    for(auto& m : in->messages)
    {
      const auto m1 = libremidi::midi1_from_ump(m);
      if(!m1.is_note_on_or_off())
        continue;
      const bool on = m1.get_message_type() == libremidi::message_type::NOTE_ON
                      && m1.bytes[2] > 0;
      auto& n = held[m1.bytes[1]];
      n = on ? n + 1 : 0;
      most_held = std::max(most_held, n);
    }
  }
  int on() const
  {
    int res = 0;
    for(auto [p, n] : held)
      res += n;
    return res;
  }
};

//! Sounds as the place it is at, exactly
struct place final : nonowning_graph_node
{
  audio_outlet out;
  place() { m_outlets.push_back(&out); }
  std::string label() const noexcept override { return "place"; }
  static double sound(double sample) { return level * (0.6 + 0.4 * std::sin(sample * 0.005)); }
  void run(const token_request& t, exec_state_facade e) noexcept override
  {
    out->set_channels(1);
    auto& c = out->channel(0);
    c.resize(e.bufferSize());
    const auto [start, n] = e.timings(t);
    const double by = n > 0 ? double((t.date - t.prev_date).impl) / flicks / n : 0.;
    for(int64_t i = 0; i < n; i++)
      c[start + i] = sound(double(t.prev_date.impl) / flicks + by * i);
  }
};

//! Holds a note from where it starts until something else ends it
struct drone final : nonowning_graph_node
{
  midi_outlet out;
  uint8_t pitch{};
  bool on{};
  drone() { m_outlets.push_back(&out); }
  std::string label() const noexcept override { return "drone"; }
  void all_notes_off() noexcept override { on = false; }
  void run(const token_request& t, exec_state_facade e) noexcept override
  {
    const auto [start, n] = e.timings(t);
    if(n <= 0)
      return;
    if(on && t.discontinuity)
    {
      out->messages.push_back(libremidi::from_midi1::note_off(1, pitch, 0));
      out->messages.back().timestamp = start;
      on = false;
    }
    if(!std::exchange(on, true))
    {
      out->messages.push_back(libremidi::from_midi1::note_on(1, pitch, 100));
      out->messages.back().timestamp = start;
    }
  }
};

//! What an interval is asked to play
struct probe final : time_process
{
  token_request last{};
  int64_t count{};
  bool bad{};
  void state(const token_request& tk) override
  {
    last = tk;
    count++;
    bad |= tk.prev_date < 0_tv || tk.date < 0_tv || !ossia::safe_isfinite(tk.speed)
           || !ossia::safe_isfinite(tk.tempo)
           || !ossia::safe_isfinite(tk.musical_start_position)
           || !ossia::safe_isfinite(tk.musical_end_position);
  }
  void offset_impl(ossia::time_value) override { }
  void transport_impl(ossia::time_value) override { }
};

//! An interval that plays, in one whose speed can change too
struct world
{
  std::shared_ptr<execution_state> st = std::make_shared<execution_state>();
  tc_graph g;
  std::shared_ptr<scenario> top = std::make_shared<scenario>();
  std::shared_ptr<scenario> inner = std::make_shared<scenario>();
  std::shared_ptr<time_interval> root;
  std::shared_ptr<time_interval> box;
  std::shared_ptr<audio_sink> out = std::make_shared<audio_sink>();
  std::shared_ptr<midi_sink> notes = std::make_shared<midi_sink>();
  std::shared_ptr<probe> asked = std::make_shared<probe>();
  std::shared_ptr<ossia::track> track;
  std::shared_ptr<scene_clock> clock;
  std::shared_ptr<ossia::launcher> launcher;
  std::vector<track_clip> clips;
  std::vector<std::pair<std::shared_ptr<lane_feedback>, lane_status>> feedback;
  std::unique_ptr<buffer_tick> tick;
  //! Sound files and notes of score, rather than exact ones
  bool real{};
  audio_stretch_mode stretch{audio_stretch_mode::None};
  int64_t played{};
  double longest{};
  double total{};

  static std::shared_ptr<time_event> add_event(time_sync& s)
  {
    return *s.emplace(
        s.get_time_events().begin(), [](auto&&...) {}, expressions::make_expression_true());
  }
  static std::shared_ptr<time_interval>
  add_interval(scenario& sc, ossia::time_value nominal)
  {
    auto end = std::make_shared<time_sync>();
    end->set_expression(expressions::make_expression_false());
    sc.add_time_sync(end);
    auto itv = time_interval::create(
        {}, *add_event(*sc.get_start_time_sync()), *add_event(*end), nominal, 0_tv,
        Infinite);
    sc.add_time_interval(itv);
    return itv;
  }

  world()
  {
    st->bufferSize = 64;
    st->sampleRate = rate;
    st->modelToSamplesRatio = rate / flicks_per_second<double>;
    st->samplesToModelRatio = flicks_per_second<double> / rate;
    root = add_interval(*top, at(100000));
    root->set_time_signature_map(
        time_signature_map{{ossia::time_value{}, time_signature{4, 4}}});
    root->set_quarter_duration(double(at(quarter).impl));
    box = add_interval(*inner, at(100000));
    root->add_time_process(inner);
    for(const node_ptr& n :
        {top->node, root->node, inner->node, box->node, node_ptr{out}, node_ptr{notes}})
      g.add_node(n);
    box->add_time_process(asked);
    tick = std::make_unique<buffer_tick>(
        *st, static_cast<graph_interface&>(g), *top, transport_info_fun{});
  }
  ~world()
  {
    root->stop();
    g.clear();
  }

  void connect(outlet* o, inlet* i, node_ptr on, node_ptr in)
  {
    g.connect(g.allocate_edge(immediate_glutton_connection{}, o, i, on, in));
  }

  void hear(const node_ptr& n) { connect(n->root_outputs()[0], &out->in, n, out); }

  //! Slow enough that a sample more or less is the same sound
  void add_sound(time_interval& itv, int size)
  {
    if(!real)
    {
      auto n = std::make_shared<place>();
      g.add_node(n);
      connect(&n->out, itv.node->root_inputs()[0], n, itv.node);
      itv.add_time_process(std::make_shared<node_process>(n));
      return;
    }
    auto snd = std::make_shared<nodes::sound_ref>();
    auto data = std::make_shared<audio_data>();
    data->data.resize(1);
    data->data[0].resize(size);
    for(int i = 0; i < size; i++)
      data->data[0][i] = float(level * (0.6 + 0.4 * std::sin(i * 0.005)));
    snd->set_sound(data, 1, rate);
    snd->m_resampler.reset(0, stretch, 1, rate, rate);
    g.add_node(snd);
    connect(&snd->audio_out, itv.node->root_inputs()[0], snd, itv.node);
    itv.add_time_process(std::make_shared<sound_process>(snd));
  }

  void add_notes(time_interval& itv, int size, int pitch)
  {
    if(!real)
    {
      auto n = std::make_shared<drone>();
      n->pitch = pitch;
      g.add_node(n);
      connect(&n->out, &notes->in, n, notes);
      itv.add_time_process(std::make_shared<node_process>(n));
      return;
    }
    auto n = std::make_shared<nodes::midi>(64);
    n->set_channel(1);
    nodes::midi::note_set set;
    for(int i = 0; i * 150 < size; i++)
      set.insert(nodes::note_data{
          at(i * 150), at(i % 3 == 0 ? 150 : 90), uint8_t(pitch + i % 4), 100});
    n->set_notes(std::move(set));
    g.add_node(n);
    connect(n->root_outputs()[0], &notes->in, n, notes);
    itv.add_time_process(std::make_shared<nodes::midi_node_process>(n));
  }

  std::shared_ptr<clip> make_clip(int size, int pitch)
  {
    auto c = std::make_shared<clip>(at(size));
    g.add_node(c->node);
    add_sound(*c->content(), size);
    add_notes(*c->content(), size, pitch);
    return c;
  }

  //! With clips that wait at their start or their end, and one that is refused
  void add_track(bool waits = false)
  {
    track = std::make_shared<ossia::track>();
    box->add_time_process(track);
    g.add_node(track->node);
    hear(track->node);
    const auto add = [&](double start, int size, clip_settings s, double speed = 1.) {
      auto c = make_clip(size, 20 + 8 * int(clips.size()));
      connect(c->node->root_outputs()[0], track->node->root_inputs()[0], c->node,
          track->node);
      c->content()->set_speed(speed);
      clips.push_back({c, s, at(start), false});
    };
    using enum clip_end_mode;
    add(0, 3000, {.length = at(3000)});
    add(3000, 500, {.content_start = at(120), .length = at(2100), .end = loop});
    add(5100, 4000,
        {.content_start = at(300),
         .length = at(3000),
         .fade_in = at(700),
         .fade_out = at(900),
         .fade_in_power = 2.});
    // Across the one before
    add(7200, 700,
        {.content_start = at(50),
         .length = at(2800),
         .loop_start = at(200),
         .loop_length = at(300),
         .fade_in = at(900),
         .end = loop});
    add(10000, 600, {.length = at(1500), .end = hold});
    add(12000, 1500, {.content_start = at(-400), .length = at(1500)}, 0.5);
    add(14000, 40, {.length = at(1700), .end = loop});
    add(16000, 2000, {.length = at(4000), .gain = 0.7}, 2.);
    add(50000, 9000, {.length = at(9000)});
    if(waits)
    {
      for(int i = 0; i < 4; i++)
      {
        add(20000 + 2000 * i, 3000,
            {.length = at(1500),
             .min_length = at(200),
             .max_length = i % 2 ? ossia::time_value{Infinite} : at(1900),
             .fade_out = at(100 * i)});
        auto& c = clips.back();
        c.ends = std::make_shared<clip_ends>();
        c.until = c.start + at(1990);
        if(i < 3)
          c.ends->start_sync->set_expression(expressions::make_expression_false());
        else
          c.ends->start->set_expression(expressions::make_expression_false());
        if(i > 0)
          c.ends->end_sync->set_expression(expressions::make_expression_false());
        if(i == 1)
          c.ends->start_sync->set_sync_rate(4.);
      }
    }

    auto content = std::make_unique<track_content>();
    for(auto& c : clips)
      content->add(c);
    content->finish();
    track->swap_content(content);
  }

  void add_scenes(bool markers)
  {
    clock = std::make_shared<scene_clock>(st);
    box->set_scene_clock(clock);
    std::vector<scene_clock::entry> entries;
    for(int s = 1; s <= 4; s++)
      entries.push_back({.id = s});
    clock->swap_scenes(entries);
    if(!markers)
      return;
    std::vector<scene_marker> m;
    for(int i = 0; i < 40; i++)
      m.emplace_back(at(500 + i * 1700), 1 + i % 4);
    clock->swap_markers(m);
  }

  void add_launcher()
  {
    launcher = std::make_shared<ossia::launcher>(st);
    if(clock)
    {
      auto c = clock;
      launcher->set_scenes(c);
    }
    box->add_time_process(launcher);
    g.add_node(launcher->node);
    g.add_node(launcher->inputs());
    hear(launcher->node);
    auto content = std::make_unique<launcher_content>();
    for(int l = 0; l < 4; l++)
    {
      feedback.emplace_back(std::make_shared<lane_feedback>(), lane_status{});
      content->add(launcher_lane{
          .name = std::to_string(l), .feedback = feedback.back().first, .id = l});
    }
    for(int s = 1; s <= 4; s++)
      content->add_scene(s, std::to_string(s));
    int id = 1;
    for(int l = 0; l < 4; l++)
      for(int s = 1; s <= 4; s++, id++)
      {
        const int size = 200 + 370 * ((id * 7) % 5);
        auto c = make_clip(size, 20 + 4 * id);
        connect(
            c->node->root_outputs()[0], launcher->node->root_inputs()[0], c->node,
            launcher->node);
        launcher_clip lc{.player = c, .name = "c" + std::to_string(id), .id = id, .scene = s};
        lc.settings.length = at(id % 3 ? size : 2.5 * size);
        lc.settings.end = id % 4 ? clip_end_mode::loop : clip_end_mode::stop;
        if(id % 5 == 0)
          lc.settings.fade_out = at(150);
        lc.launch.rate = std::array{0., 1., 4., 16.}[id % 4];
        lc.launch.legato = id % 6 == 0;
        lc.launch.follow
            = std::array{follow_kind::none, follow_kind::next, follow_kind::random}[id % 3];
        lc.launch.follow_loops = 1 + id % 2;
        content->add(l, std::move(lc));
      }
    content->finish();
    launcher->swap_content(content);
  }

  //! From a quarter of the speed to four times
  void change_tempo()
  {
    ossia::tempo_curve tempo;
    tempo.set_x0(0);
    tempo.set_y0(30.);
    tempo.add_point(ossia::curve_segment_linear<double>{}, at(20000).impl, 480.);
    box->set_tempo_curve(std::move(tempo));
  }

  void start() { top->start(); }

  void play(int size, double speed, double inner_speed = 1.)
  {
    root->set_speed(speed);
    box->set_speed(inner_speed);
    token_request all{};
    all.date = at(size);
    all.start_sample = 0;
    all.length_sample = size;
    out->request(all);
    notes->request(all);
    const auto t0 = std::chrono::steady_clock::now();
    (*tick)(size, double(played) / rate);
    const std::chrono::duration<double> d = std::chrono::steady_clock::now() - t0;
    played += size;
    if(d.count() > longest)
      longest = d.count();
    total += d.count();
  }
  //! Seeks, pauses and starts again. A clip that did not play during a bypass
  //! fades in when it does.
  void disturb(std::mt19937_64& rng, bool bypasses = true)
  {
    auto& played = track ? static_cast<time_process&>(*track) : *launcher;
    switch(rng() % 60)
    {
      case 6:
      case 7:
        played.mute(true);
        run(64, 1 + rng() % 3);
        played.mute(false);
        break;
      case 8:
      case 9:
        if(!bypasses)
          break;
        played.bypass(true);
        run(64, 1 + rng() % 3);
        played.bypass(false);
        break;
      case 0:
      case 1:
        root->transport(at(rng() % 20000));
        break;
      case 2:
      case 3:
        root->offset(at(rng() % 20000));
        break;
      case 4:
        top->pause();
        run(64, 2, 0.);
        top->resume();
        break;
      case 5:
        top->stop();
        run(64, 1);
        top->start();
        break;
    }
  }
  void run(int size, int count, double speed = 1.)
  {
    for(int i = 0; i < count; i++)
      play(size, speed);
  }
};

struct speeds
{
  std::mt19937_64 rng;
  double max{};
  bool wild{};
  double walk{1.};
  double held{1.};
  int left{};
  int mode{};

  double pick()
  {
    static constexpr double all[]{
        0.,    -0.,    1.,    1.,     1.,      -1.,    -1.,     0.5,
        -0.5,  0.001,  -0.001, 5.,    -5.,     20.,    -20.,    1000.,
        -1000., 2.,    1e-9,  -1e-9,  5e-324,  -5e-324, 1e-310};
    if(wild && rng() % 6 == 0)
    {
      static constexpr double limit = std::numeric_limits<double>::infinity();
      static constexpr double others[]{
          1e6,   -1e6, 1e12, -1e12, 1e300, -1e300, 1.7e308, limit,
          -limit, std::numeric_limits<double>::quiet_NaN()};
      return others[rng() % std::size(others)];
    }
    const double s = all[rng() % std::size(all)];
    return std::clamp(s, -max, max);
  }
  double next(const world& w, int size)
  {
    if(left-- <= 0)
    {
      left = 1 + rng() % 12;
      mode = rng() % 6;
      held = pick();
    }
    switch(mode)
    {
      case 0:
        return pick();
      case 1:
        walk += (double(rng() % 2001) - 1000.) / 1000.;
        walk = std::clamp(walk, -3., 3.);
        return walk;
      case 2:
        return left % 2 ? 1. : -1.;
      case 3:
      {
        static constexpr double edges[]{0,    3000,  5100,  7200,  8100,
                                        10000, 11500, 12000, 14000, 500, 2200};
        const double to = edges[rng() % std::size(edges)] * flicks;
        const double s = (to - double(w.root->get_date().impl)) / double(at(size).impl);
        return std::clamp(s, -max, max);
      }
      default:
        return held;
    }
  }
  int size()
  {
    static constexpr int all[]{32, 64, 512, 2048};
    const int i = rng() % 5;
    return i < 4 ? all[i] : 1 + int(rng() % 2048);
  }
};
}

namespace
{
struct levels
{
  double max{};
  bool finite{true};
};
levels levels_of(std::span<const double> samples)
{
  levels res;
  for(double x : samples)
  {
    res.finite &= ossia::safe_isfinite(x);
    res.max = std::max(res.max, std::abs(x));
  }
  return res;
}
}

TEST_CASE("speeds: a track", "[speed][track]")
{
  const auto seed = GENERATE(range(0, 60));
  CAPTURE(seed);
  auto ptr = std::make_unique<world>();
  auto& w = *ptr;
  // What waited, or went at its own speed, is where it is
  const bool compares = seed % 3;
  w.add_track(!compares);
  const auto shape = [&](world& w) {
    if(seed % 5 == 1)
    {
      w.track->set_loops(true);
      w.track->set_loop_duration(at(9000));
    }
    if(seed % 5 == 2)
      w.change_tempo();
  };
  shape(w);
  w.start();
  speeds s{.rng = std::mt19937_64{unsigned(seed)}, .max = 1000., .wild = seed % 4 == 0 && seed % 5 != 1};
  for(int i = 0; i < 300; i++)
  {
    const int size = s.size();
    if(!compares)
    {
      auto& c = w.clips[s.rng() % w.clips.size()];
      if(s.rng() % 3 == 0)
        c.player->content()->set_speed(s.pick());
      if(c.ends && s.rng() % 2)
        (s.rng() % 2 ? c.ends->start_sync : c.ends->end_sync)->start_trigger_request();
    }
    w.disturb(s.rng, !compares);
    w.play(size, s.next(w, size), s.rng() % 4 ? 1. : s.pick());
  }
  CHECK(!w.asked->bad);
  const auto l = levels_of(w.out->samples);
  CHECK(l.finite);
  CHECK(l.max > 0.);
  CHECK(l.max <= 2 * level);
  // Past sixteen passes in a buffer, an end can come after the next start
  CHECK(w.notes->most_held <= 2);
  for(auto& c : w.clips)
    if(!compares)
      c.player->content()->set_speed(1.);

  // Then as from a seek
  if(w.root->get_date() > at(18000))
    for(int i = 0; i < 100 && w.root->get_date() > at(18000); i++)
      w.play(512, -20.);
  w.play(64, 1.);
  const auto inside = w.box->get_date();
  const auto heard = w.out->samples.size();
  w.run(64, 300);

  if(compares)
  {
    auto other = std::make_unique<world>();
    auto& o = *other;
    o.add_track();
    shape(o);
    o.start();
    o.play(64, 1.);
    o.box->transport(inside);
    const auto begin = o.out->samples.size();
    o.run(64, 300);
    CHECK(std::abs((o.box->get_date() - w.box->get_date()).impl) < flicks / 100);
    int differ = 0, first = -1;
    for(int i = 0; i < 64 * 300; i++)
      if(std::abs(w.out->samples[heard + i] - o.out->samples[begin + i]) > 0.01)
      {
        if(first < 0)
          first = i;
        differ++;
      }
    CAPTURE(first, double(inside.impl) / flicks);
    CHECK(differ <= 20);
  }

  w.top->stop();
  w.run(64, 2);
  CHECK(w.notes->on() == 0);
  CHECK(std::ranges::all_of(
      w.out->samples.end() - 64, w.out->samples.end(), [](double x) { return x == 0.; }));
}
TEST_CASE("speeds: the markers of the scenes", "[speed][scenes]")
{
  const auto seed = GENERATE(range(0, 100));
  CAPTURE(seed);
  auto ptr = std::make_unique<world>();
  auto& w = *ptr;
  w.add_scenes(true);
  w.start();
  speeds s{.rng = std::mt19937_64{unsigned(seed)}, .max = 1000.};
  for(int i = 0; i < 400; i++)
  {
    const int size = s.size();
    const auto from = w.box->get_date();
    w.play(size, s.next(w, size));
    const auto date = w.box->get_date();
    int expected = -1;
    for(int m = 0; m < 40; m++)
      if(at(500 + m * 1700) < date)
        expected = 1 + m % 4;
    // One that rounds to the end of the buffer comes with the next
    const double sample = std::abs(double((date - from).impl)) / flicks / size;
    const bool on_one
        = std::abs(std::remainder(double(date.impl) / flicks - 500, 1700)) <= sample + 1;
    CAPTURE(i, size, double(from.impl) / flicks, double(date.impl) / flicks);
    if(expected > 0 && !on_one)
      REQUIRE(w.clock->current() == expected);
  }
}

TEST_CASE("speeds: a launcher", "[speed][launcher]")
{
  const auto seed = GENERATE(range(0, 60));
  CAPTURE(seed);
  auto ptr = std::make_unique<world>();
  auto& w = *ptr;
  const bool scenes = seed % 2;
  if(scenes)
    w.add_scenes(seed % 4 == 1);
  w.add_launcher();
  auto log = std::make_shared<performance_log>();
  {
    auto l = log;
    w.launcher->set_log(l);
  }
  w.start();
  speeds s{.rng = std::mt19937_64{unsigned(seed)}, .max = 1000., .wild = seed % 3 == 0};
  auto& r = s.rng;
  const auto ask = [&] {
    if(r() % 3 == 0)
      w.launcher->request(
          {.rate = r() % 2 ? -1. : 4.,
           .clip = int32_t(1 + r() % 16),
           .lane = int32_t(r() % 4),
           .sample = int32_t(r() % 512),
           .kind = std::array{
               launcher_request::press, launcher_request::start, launcher_request::start,
               launcher_request::stop, launcher_request::stop_lane,
               launcher_request::release}[r() % 6]});
    if(scenes && r() % 5 == 0)
    {
      scene_request q{
          .rate = r() % 2 ? 0. : 1.,
          .scene = int32_t(1 + r() % 4),
          .sample = int32_t(r() % 512)};
      constexpr std::array kinds{
          scene_request::launch,   scene_request::launch, scene_request::next,
          scene_request::previous, scene_request::cancel, scene_request::back};
      if(const auto what = r() % 8; what < kinds.size())
      {
        q.kind = kinds[what];
        w.clock->request(q);
      }
      else
      {
        w.clock->follow_markers(what % 2);
      }
    }
  };
  for(int i = 0; i < 300; i++)
  {
    ask();
    w.disturb(r);
    const int size = s.size();
    const double before = w.longest;
    const auto heard = w.out->samples.size();
    w.play(size, s.next(w, size), r() % 4 ? 1. : s.pick());
  }
  const auto l = levels_of(w.out->samples);
  CHECK(!w.asked->bad);
  CHECK(l.finite);
  CHECK(l.max <= 4 * level * 2);
  // Past sixteen passes in a buffer, an end can come after the next start
  CHECK(w.notes->most_held <= 2);

  // What is written down goes on in time, whichever way the interval went
  std::shared_ptr<performance_log> none;
  w.launcher->set_log(none);
  int64_t last = 0;
  for(performance_event e; log->events.try_dequeue(e);)
  {
    REQUIRE(e.time >= last);
    REQUIRE(e.position >= 0);
    last = e.time;
  }

  for(int i = 0; i < 100 && w.root->get_date() > at(90000); i++)
    w.play(512, -20.);
  w.run(512, 30);
  // What plays is what is told, and what is heard
  int playing = 0;
  const auto told = [&] {
    playing = 0;
    for(auto& f : w.feedback)
    {
      lane_status st = f.second;
      if(f.first->consume(st))
        f.second = st;
      playing += st.playing > 0;
      CHECK(st.position >= 0);
      CHECK((st.length <= 0 || st.position <= st.length));
      CHECK(st.passes >= 0);
    }
  };
  // Those that fade out hold their notes until they are silent
  int extra = 1;
  for(int i = 0; i < 8 && extra; i++)
  {
    w.run(64, 3);
    told();
    extra = w.notes->on() - playing;
  }
  CHECK(playing == w.notes->on());
  const auto from = w.out->samples.size();
  w.run(512, 10);
  CHECK(levels_of(std::span{w.out->samples}.subspan(from)).max <= 4 * level * 1.5);
  CHECK((playing == 0 || levels_of(std::span{w.out->samples}.subspan(from)).max > 0.));

  w.top->stop();
  w.run(64, 2);
  CHECK(w.notes->on() == 0);
  CHECK(levels_of(std::span{w.out->samples}.last(64)).max == 0.);
}

TEST_CASE("speeds: one that is not a number changes nothing", "[speed]")
{
  auto ptr = std::make_unique<world>();
  auto& w = *ptr;
  w.start();
  w.play(64, 1.);
  const double other = GENERATE(
      std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
      -std::numeric_limits<double>::infinity());
  w.play(64, other);
  w.play(64, 1., other);
  CHECK(!w.asked->bad);
  CHECK(w.box->get_date() == at(192));
}

TEST_CASE("speeds: the largest ones are held to what the dates can do", "[speed]")
{
  auto ptr = std::make_unique<world>();
  auto& w = *ptr;
  w.start();
  for(int i = 0; i < 100; i++)
    w.play(2048, 1e300, 1e300);
  CHECK(!w.asked->bad);
  for(int i = 0; i < 200; i++)
    w.play(2048, -1e300, -1e300);
  CHECK(w.box->get_date() == 0_tv);
  w.play(64, 1.);
  CHECK(w.box->get_date() == at(64));
}

TEST_CASE("speeds: sound files and notes", "[speed][sound]")
{
  const auto seed = GENERATE(range(0, 40));
  CAPTURE(seed);
  auto ptr = std::make_unique<world>();
  auto& w = *ptr;
  w.real = true;
  w.stretch = std::array{
      audio_stretch_mode::None, audio_stretch_mode::Repitch,
      audio_stretch_mode::RubberBandStandard}[seed % 3];
  const bool track = seed % 2;
  if(track)
    w.add_track();
  else
    w.add_launcher();
  w.start();
  speeds s{.rng = std::mt19937_64{unsigned(seed)}, .max = 1000., .wild = seed % 5 == 0};
  for(int i = 0; i < 150; i++)
  {
    if(!track && s.rng() % 4 == 0)
      w.launcher->request({.clip = int32_t(1 + s.rng() % 16), .kind = launcher_request::start});
    const int size = s.size();
    const auto heard = w.out->samples.size();
    w.play(size, s.next(w, size), s.rng() % 4 ? 1. : s.pick());
  }
  const auto l = levels_of(w.out->samples);
  CHECK(l.finite);
  CHECK(l.max <= (track ? 2.5 : 8.) * level);
  w.top->stop();
  w.run(64, 2);
  CHECK(w.notes->on() == 0);
  CHECK(levels_of(std::span{w.out->samples}.last(64)).max == 0.);
}

TEST_CASE("speeds: a tick plays a bounded number of passes of a loop", "[speed][loop]")
{
  const int64_t length = GENERATE(700, 1000000);
  const int64_t from = 12345;
  const int64_t to = GENERATE(as<int64_t>{}, 1000000000, 99999999, -999999999);
  token_request tk{
      ossia::time_value{from}, ossia::time_value{to}, 0_tv, 0_tv, 1., {}, 120.};
  tk.start_sample = 3;
  tk.length_sample = 512;
  int passes = 0;
  std::optional<token_request> last;
  tk.loop(0_tv, ossia::time_value{length}, [&](const token_request& t) {
    passes++;
    CHECK(t.start_sample >= (last ? last->start_sample + last->length_sample : 3));
    last = t;
  }, [](ossia::time_value) { });
  CHECK(passes <= token_request::max_loop_passes + 2);
  REQUIRE(last);
  CHECK(last->start_sample + last->length_sample == 515);
  const int64_t end = ((to % length) + length) % length;
  CHECK(last->date.impl % length == end);
}

TEST_CASE("speeds: what a buffer costs", "[.][speed][benchmark]")
{
  enum
  {
    clips,
    looped,
    launched
  };
  const auto what = GENERATE(clips, looped, launched);
  for(double speed : {1., 20., 1000., 1e6, -1., -1000., -1e6})
  {
    auto ptr = std::make_unique<world>();
    auto& w = *ptr;
    if(what == launched)
      w.add_launcher();
    else
      w.add_track();
    if(what == looped)
    {
      w.track->set_loops(true);
      w.track->set_loop_duration(at(9000));
    }
    w.start();
    if(what == launched)
      for(int i = 0; i < 4; i++)
        w.launcher->request({.clip = 1 + 5 * i, .kind = launcher_request::start});
    w.run(512, 20);
    w.longest = w.total = 0.;
    for(int i = 0; i < 200; i++)
    {
      if(speed < 0. && w.root->get_date() <= 0_tv)
        w.root->transport(at(40000));
      w.play(512, speed);
    }
    const std::array names{"a track", "a track that loops", "a launcher"};
    const double mean = w.total / 200 * 1e6;
    WARN(
        names[what] << " at " << speed << ": mean " << mean << " us, longest "
                    << w.longest * 1e6);
  }
}
