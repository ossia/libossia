// A buffer that the scenario plays in parts, with real processes: what comes out
// is what smaller buffers give.
#define DR_WAV_IMPLEMENTATION 1
#include "ClipSession.hpp"

#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/dataflow/nodes/timed_messages.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>

#include <algorithm>
#include <functional>
#include <random>
#include <string>

using namespace clip_session;

namespace
{
constexpr int64_t length = 40 * frames;
constexpr int small = 16;

//! What a plug-in is given: a block of the buffer by call
struct counter final : nonowning_graph_node
{
  struct call
  {
    int64_t start, frames;
  };
  std::vector<std::vector<call>> buffers;
  std::vector<call> calls;
  std::string label() const noexcept override { return "counter"; }
  void run(const token_request& tk, exec_state_facade e) noexcept override
  {
    const auto [start, n] = e.timings(tk);
    calls.push_back({start, n});
  }
};

//! Clips launched at `cuts`, while another one loops: each launch after the
//! first loop of a buffer begins a part of it.
struct cut_session : session
{
  explicit cut_session(const std::vector<int64_t>& cuts)
  {
    for(auto at : cuts)
      launched.push_back({&add_interval(50), at});
    loop = &add_interval(97);
    auto back = time_interval::create(
        {}, loop->get_end_event(), loop->get_start_event(), 0_tv, 0_tv, 0_tv);
    back->graphal = true;
    sc->add_time_interval(back);
    add_node(back->node);
    counted = std::make_shared<counter>();
    auto& itv = add_interval();
    add_node(counted);
    itv.add_time_process(std::make_shared<node_process>(counted));
    launched.push_back({&itv, 0});
    launched.push_back({loop, 0});
  }
  void begin()
  {
    start();
    for(auto [itv, at] : launched)
      launch(*itv, at);
  }
  void play(int64_t until, int buffer)
  {
    while(now < until)
    {
      counted->calls.clear();
      tick(buffer);
      counted->buffers.push_back(counted->calls);
    }
  }
  std::vector<std::pair<time_interval*, int64_t>> launched;
  time_interval* loop{};
  std::shared_ptr<counter> counted;
};

//! One to three in each buffer, after the first loop in it
std::vector<int64_t> some_cuts(unsigned seed)
{
  std::mt19937 rng{seed};
  std::vector<int64_t> res;
  for(int64_t b = 2 * frames; b < length; b += frames)
    for(int i = 1 + rng() % 3; i > 0; i--)
      res.push_back(b + 100 + rng() % (frames - 100));
  return res;
}

//! What differs from `b`, in dB
double residue(const std::vector<double>& a, const std::vector<double>& b)
{
  double error = 0., energy = 0.;
  for(std::size_t i = 0; i < b.size(); i++)
  {
    error += (a[i] - b[i]) * (a[i] - b[i]);
    energy += b[i] * b[i];
  }
  return 10. * std::log10(error / energy);
}

std::string text(const std::pair<int64_t, int>& v)
{
  return std::to_string(v.second) + " at " + std::to_string(v.first);
}
std::string text(const midi_sink::event& n)
{
  return std::to_string(n.note) + (n.on ? " on" : " off") + " at "
         + std::to_string(n.date);
}

//! The first that differs, empty for none
template <typename T>
std::string difference(const std::vector<T>& a, const std::vector<T>& b)
{
  for(std::size_t i = 0; i < std::max(a.size(), b.size()); i++)
    if(i >= a.size() || i >= b.size() || a[i] != b[i])
      return (i < a.size() ? text(a[i]) : "nothing") + ", "
             + (i < b.size() ? text(b[i]) : "nothing");
  return {};
}

int parts(const cut_session& s)
{
  int res = 0;
  for(const auto& b : s.counted->buffers)
    res = std::max(res, int(b.size()));
  return res;
}
}

TEST_CASE("The parts of a buffer give a node all of it once", "[dataflow][parts]")
{
  const auto played = std::make_unique<cut_session>(some_cuts(1));
  auto& s = *played;
  s.begin();
  s.play(length, frames);
  CHECK(parts(s) == 4);
  for(const auto& calls : s.counted->buffers)
  {
    int64_t at = 0;
    for(const auto& c : calls)
    {
      CHECK(c.start == at);
      CHECK(c.frames > 0);
      at += c.frames;
    }
    CHECK(at == frames);
  }
  s.sc->stop();
}

TEST_CASE("A sound goes on through the parts of a buffer", "[dataflow][parts][sound]")
{
  const auto sound = make_sound(4 * rate);
  struct
  {
    const char* name;
    audio_stretch_mode mode;
    double tempo;
    bool exact;
  } constexpr modes[]{
      {"raw", audio_stretch_mode::None, 120., true},
      {"repitch", audio_stretch_mode::Repitch, 97., true},
      {"repitch medium", audio_stretch_mode::RepitchMediumQ, 97., true},
      {"repitch fastest", audio_stretch_mode::RepitchFastestQ, 97., false},
      {"rubberband", audio_stretch_mode::RubberBandStandard, 97., true},
      {"rubberband percussive", audio_stretch_mode::RubberBandPercussive, 97., true},
      {"rubberband hq", audio_stretch_mode::RubberBandStandardHQ, 97., false},
      {"rubberband percussive hq", audio_stretch_mode::RubberBandPercussiveHQ, 97., false}};
  for(const auto& [name, mode, tempo, exact] : modes)
  {
    const auto play = [&](const std::vector<int64_t>& cuts, int buffer, bool effect) {
      const auto played = std::make_unique<cut_session>(cuts);
      auto& s = *played;
      auto clip = s.add_clip(
          make_sound_node(sound, mode, tempo),
          effect ? std::make_shared<delay_node>() : nullptr);
      s.begin();
      s.launch(*clip.itv, 700);
      s.play(length, buffer);
      s.sc->stop();
      return clip.sink->out;
    };
    for(bool effect : {false, true})
    {
      const auto cuts = some_cuts(2);
      const auto whole = play({}, frames, effect);
      const auto cut = play(cuts, frames, effect);
      INFO(name << (effect ? ", with an effect" : ""));
      if(exact)
      {
        CHECK(first_difference(cut, whole) == -1);
        CHECK(first_difference(cut, play(cuts, small, effect)) == -1);
      }
      else
      {
        // What these give depends on the size of the buffers, a little
        CHECK(residue(cut, whole) < -30.);
        CHECK(residue(play(cuts, small, effect), whole) < -30.);
      }
    }
  }
}

namespace
{
struct recorder final : direct_target
{
  const session* s{};
  std::vector<std::pair<int64_t, int>> out;
  void write(const ossia::value& v, int32_t sample) noexcept override
  {
    out.push_back({s->now + sample, ossia::convert<int>(v)});
  }
};

struct content
{
  std::vector<std::pair<int64_t, int>> direct;
  std::vector<int> sent;
  std::vector<double> sound;
  std::vector<midi_sink::event> notes;
  std::vector<int64_t> ends;
  int parts{};
};

//! A clip with a scenario of three intervals, whose ends are inside parts: a
//! state at each end, messages, a sound and notes
content play_nested(unsigned seed, const std::vector<int64_t>& cuts, int buffer)
{
  static const auto sound = make_sound(4 * rate);
  std::mt19937 rng{seed};
  content res;
  net::generic_device device{"test"};
  auto* p = device.create_child("p")->create_parameter(val_type::INT);
  p->add_callback([&](const ossia::value& v) { res.sent.push_back(convert<int>(v)); });

  const auto played = std::make_unique<cut_session>(cuts);
  auto& s = *played;
  s.e.register_device(&device);
  s.e.apply_device_changes();
  auto target = std::make_shared<recorder>();
  target->s = &s;
  auto& holder = s.add_interval();
  auto inner = std::make_shared<scenario>();
  s.add_node(inner->node);
  holder.add_time_process(inner);

  std::vector<std::shared_ptr<audio_sink>> sounds;
  std::vector<std::shared_ptr<midi_sink>> notes;
  auto from = inner->get_start_time_sync();
  int value = 0;
  for(int i = 0; i < 12; i++)
  {
    // They end at odd samples, and nothing is cut there: a state at the very end
    // of a buffer, or of a part, is written where that one begins
    const int64_t duration = 200 + 2 * (rng() % 1250) + (i == 0);
    res.ends.push_back(duration + (i ? res.ends.back() : 0));
    auto to = std::make_shared<time_sync>();
    inner->add_time_sync(to);
    auto end = s.add_event(*to);
    const auto d = samples(duration);
    auto itv = time_interval::create({}, *s.add_event(*from), *end, d, d, d);
    inner->add_time_interval(itv);
    s.add_node(itv->node);

    auto snd = make_sound_node(sound, audio_stretch_mode::None, 120.);
    s.add_node(snd);
    itv->add_time_process(std::make_shared<sound_process>(snd));
    auto& sink = sounds.emplace_back(std::make_shared<audio_sink>());
    s.add_node(sink);
    s.sinks.push_back(sink);
    s.connect(snd, snd->audio_out, sink, sink->in);

    auto midi = std::make_shared<nodes::midi>(16);
    nodes::midi::note_set set;
    // Inside samples: on the limit of two, the size of the buffer decides
    const auto inside
        = [&](int64_t n) { return ossia::time_value{n * sample + sample / 2}; };
    set.insert({inside(rng() % 100), samples(duration * 2), 40, 100});
    for(int n = 0; n < 6; n++)
      set.insert(
          {inside(rng() % (duration - 2)), samples(1 + rng() % 700), uint8_t(50 + n), 100});
    midi->set_notes(std::move(set));
    notes.push_back(s.add_midi(*itv, midi));

    std::vector<timed_message_list::event> events;
    for(int n = 0; n < 4; n++)
      events.push_back({samples(rng() % duration), 0, ++value});
    std::vector<timed_message_list::target> targets;
    targets.push_back({.destination = destination{*p}, .other = target});
    auto list = std::make_unique<timed_message_list>(std::move(targets), std::move(events));
    auto messages = std::make_shared<nodes::timed_messages>();
    messages->swap_messages(list);
    s.add_node(messages);
    itv->add_time_process(std::make_shared<timed_messages_process>(messages));

    ossia::state st;
    st.add(message{destination{*p}, ++value, {}});
    auto state = std::make_shared<nodes::state_writer>(std::move(st));
    state->others.push_back({target, value});
    s.add_node(state);
    end->add_time_process(std::make_shared<nodes::state_process>(state));
    from = to;
  }

  s.begin();
  s.launch(holder, 0);
  s.play(length, buffer);
  s.sc->stop();

  res.parts = parts(s);
  res.direct = target->out;
  res.sound.resize(length);
  for(auto& sink : sounds)
    for(int64_t i = 0; i < length; i++)
      res.sound[i] += sink->out[i];
  for(auto& sink : notes)
    res.notes.insert(res.notes.end(), sink->out.begin(), sink->out.end());
  s.e.unregister_device(&device);
  s.e.apply_device_changes();
  return res;
}
}

TEST_CASE("A scenario in a clip plays the same in parts", "[dataflow][parts][scenario]")
{
  for(unsigned seed = 0; seed < 30; seed++)
  {
    INFO("seed " << seed);
    auto cuts = some_cuts(seed);
    for(auto& at : cuts)
      at &= ~int64_t(1);
    const auto cut = play_nested(seed, cuts, frames);
    const auto whole = play_nested(seed, {}, frames);
    const auto fine = play_nested(seed, cuts, small);
    CHECK(cut.parts > 2);
    CHECK(whole.parts == 1);
    CHECK(cut.direct.size() > 20);
    CHECK(difference(cut.direct, fine.direct) == "");
    CHECK(difference(cut.direct, whole.direct) == "");
    CHECK(cut.sent == whole.sent);
    // A sound that is cut fades out over the last token of its buffer
    int64_t different = 0;
    for(int64_t i = 0; i < length; i++)
      if(cut.sound[i] != whole.sound[i]
         && std::ranges::none_of(cut.ends, [&](int64_t end) {
              return i < end && i >= end / frames * frames;
            }))
        different++;
    CHECK(different == 0);
    CHECK(std::ranges::none_of(cut.ends, [&](int64_t end) {
      return end < length && (cut.sound[end - 1] == 0.) != (whole.sound[end - 1] == 0.);
    }));
    CHECK(difference(cut.notes, whole.notes) == "");
    CHECK(difference(cut.notes, fine.notes) == "");
  }
}

TEST_CASE("Notes held through the parts of a buffer", "[dataflow][parts][midi]")
{
  using ev = midi_sink::event;
  const int64_t b = 4 * frames;
  // The first note is held over all of them, others start and end where the
  // parts do
  const std::vector<int64_t> cuts{b + 150, b + 300, b + 301, b + 450};
  std::vector<nodes::note_data> data{
      {samples(b - 100), samples(700), 60, 100},
      {samples(b + 150), samples(150), 61, 100},
      {samples(b + 300), samples(1), 62, 100},
      {samples(b + 200), samples(100), 63, 100},
      {samples(b + 449), samples(2), 64, 100}};
  const auto play = [&](const std::vector<int64_t>& cuts, int buffer) {
    const auto played = std::make_unique<cut_session>(cuts);
    auto& s = *played;
    auto midi = std::make_shared<nodes::midi>(16);
    nodes::midi::note_set notes;
    notes.insert(data.begin(), data.end());
    midi->set_notes(std::move(notes));
    auto& itv = s.add_interval();
    auto sink = s.add_midi(itv, midi);
    s.begin();
    s.launch(itv, 0);
    s.play(8 * frames, buffer);
    s.sc->stop();
    if(!cuts.empty() && buffer == frames)
      CHECK(parts(s) == 5);
    std::stable_sort(sink->out.begin(), sink->out.end(), [](const ev& a, const ev& b) {
      return std::tuple{a.date, a.on, a.note} < std::tuple{b.date, b.on, b.note};
    });
    return sink->out;
  };
  std::vector<ev> expected;
  for(const auto& n : data)
  {
    expected.push_back({n.start.impl / sample, true, n.pitch});
    expected.push_back({note_end(n).impl / sample, false, n.pitch});
  }
  std::sort(expected.begin(), expected.end(), [](const ev& a, const ev& b) {
    return std::tuple{a.date, a.on, a.note} < std::tuple{b.date, b.on, b.note};
  });
  for(const auto& out : {play(cuts, frames), play(cuts, small), play({}, frames)})
  {
    CHECK(difference(out, expected) == "");
  }
}

TEST_CASE("Scenarios in each other have room for their parts", "[dataflow][parts][scenario]")
{
  // Each level asks for as many parts as a buffer can have
  const auto sound = make_sound(4 * rate);
  const auto play = [&](bool requests) {
    std::vector<int64_t> cuts;
    if(requests)
      for(int i = 0; i < 12; i++)
        cuts.push_back(4 * frames + 110 + 30 * i);
    const auto played = std::make_unique<cut_session>(cuts);
    auto& s = *played;
    struct level
    {
      std::shared_ptr<scenario> sc;
      std::vector<std::shared_ptr<time_interval>> others;
    };
    std::vector<level> levels;
    time_interval* holder = &s.add_interval();
    auto* const outer = holder;
    const auto add = [&](scenario& sc, time_sync& start, int64_t d) {
      auto end = std::make_shared<time_sync>();
      sc.add_time_sync(end);
      auto itv = time_interval::create(
          {}, *s.add_event(start), *s.add_event(*end), samples(d), samples(d), samples(d));
      sc.add_time_interval(itv);
      s.add_node(itv->node);
      return itv;
    };
    for(int l = 0; l < 3; l++)
    {
      auto& lv = levels.emplace_back();
      lv.sc = std::make_shared<scenario>();
      s.add_node(lv.sc->node);
      holder->add_time_process(lv.sc);
      auto& start = *lv.sc->get_start_time_sync();
      // Started by itself, and alone: what its loop goes back to starts again
      auto own = std::make_shared<time_sync>();
      own->set_start(true);
      own->set_expression(expressions::make_expression_true());
      lv.sc->add_time_sync(own);
      auto loop = add(*lv.sc, *own, 89 + l);
      auto back = time_interval::create(
          {}, loop->get_end_event(), loop->get_start_event(), 0_tv, 0_tv, 0_tv);
      back->graphal = true;
      lv.sc->add_time_interval(back);
      s.add_node(back->node);
      for(int i = 0; i < 12; i++)
      {
        auto sync = std::make_shared<time_sync>();
        sync->set_start(true);
        sync->set_expression(expressions::make_expression_false());
        lv.sc->add_time_sync(sync);
        lv.others.push_back(add(*lv.sc, *sync, 20));
      }
      holder = add(*lv.sc, start, 50 * rate).get();
    }
    auto snd = make_sound_node(sound, audio_stretch_mode::None, 120.);
    s.add_node(snd);
    holder->add_time_process(std::make_shared<sound_process>(snd));
    auto count = std::make_shared<counter>();
    s.add_node(count);
    holder->add_time_process(std::make_shared<node_process>(count));
    auto sink = std::make_shared<audio_sink>();
    s.add_node(sink);
    s.sinks.push_back(sink);
    s.connect(snd, snd->audio_out, sink, sink->in);
    s.begin();
    s.launch(*outer, 0);
    s.play(4 * frames, frames);
    if(requests)
      for(std::size_t l = 0; l < levels.size(); l++)
        for(int i = 0; i < 12; i++)
          levels[l].sc->request_start_interval_at(
              *levels[l].others[i], samples(4 * frames + 115 + 7 * l + 30 * i));
    count->calls.clear();
    s.play(5 * frames, frames);
    int64_t at = 0;
    for(const auto& c : count->calls)
    {
      CHECK(c.start == at);
      at += c.frames;
    }
    CHECK(at == frames);
    CHECK(int(count->calls.size()) == (requests ? scenario::max_tick_parts : 1));
    s.play(8 * frames, frames);
    if(requests)
      for(auto& l : levels)
        for(auto& itv : l.others)
          CHECK(itv->runs() == 1);
    s.sc->stop();
    return sink->out;
  };
  CHECK(first_difference(play(true), play(false)) == -1);
}
