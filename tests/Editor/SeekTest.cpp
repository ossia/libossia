// After a seek each address has the value that playing up to there would have
// left, and gets nothing else: whatever sets it, in any nesting.
#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/dataflow/nodes/timed_messages.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/editor/scenario/track.hpp>
#include <ossia/editor/state/message.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>

#include "include_catch.hpp"

#include <array>
#include <initializer_list>
#include <numeric>
#include <random>
#include <sstream>
#include <string>

using namespace ossia;

namespace
{
using sends = std::vector<std::pair<char, int>>;

std::shared_ptr<time_event> add_event(time_sync& sync)
{
  auto e = std::make_shared<time_event>(
      time_event::exec_callback{}, sync, expressions::make_expression_true());
  sync.insert(sync.get_time_events().end(), e);
  return e;
}

struct entry
{
  int64_t date;
  int target;
  int value;
};

struct score
{
  net::generic_device device{"test"};
  std::array<net::parameter_base*, 3> params{
      parameter('a'), parameter('b'), parameter('c')};
  sends sent;

  execution_state st;
  std::shared_ptr<graph_interface> graph = make_graph({});
  std::vector<std::shared_ptr<time_interval>> intervals;
  std::vector<std::shared_ptr<time_sync>> syncs;
  std::vector<std::shared_ptr<clip>> clips;

  std::shared_ptr<time_sync> start = add_sync();
  std::shared_ptr<time_sync> end = add_sync();
  std::shared_ptr<time_interval> root
      = make_interval(*add_event(*start), *add_event(*end), 1000000);

  score()
  {
    st.register_device(&device);
    st.apply_device_changes();
  }
  ~score()
  {
    root->stop();
    graph->clear();
    for(auto& c : clips)
      c->cleanup();
    for(auto& i : intervals)
      i->cleanup();
    for(auto& s : syncs)
      s->cleanup();
    st.unregister_device(&device);
    st.apply_device_changes();
  }

  net::parameter_base* parameter(char name)
  {
    auto p = device.create_child(std::string{name})->create_parameter(val_type::INT);
    p->add_callback([this, name](const ossia::value& v) {
      sent.emplace_back(name, ossia::convert<int>(v));
    });
    return p;
  }
  std::shared_ptr<time_sync> add_sync()
  {
    return syncs.emplace_back(std::make_shared<time_sync>());
  }
  std::shared_ptr<time_interval>
  make_interval(time_event& from, time_event& to, int64_t duration)
  {
    const ossia::time_value d{duration};
    auto itv = time_interval::create({}, from, to, d, d, d);
    graph->add_node(itv->node);
    return intervals.emplace_back(itv);
  }

  std::shared_ptr<timed_messages_process> messages(std::vector<entry> entries)
  {
    std::vector<timed_message_list::target> targets;
    for(auto p : params)
      targets.push_back({.destination = destination{*p}});
    std::vector<timed_message_list::event> events;
    for(auto [date, target, value] : entries)
      events.push_back({ossia::time_value{date}, uint32_t(target), value});
    auto list
        = std::make_unique<timed_message_list>(std::move(targets), std::move(events));
    auto n = std::make_shared<nodes::timed_messages>();
    n->swap_messages(list);
    graph->add_node(n);
    return std::make_shared<timed_messages_process>(n);
  }
  ossia::state state(std::vector<std::pair<int, int>> values)
  {
    ossia::state s;
    for(auto [target, value] : values)
      s.add(message{destination{*params[target]}, value, {}});
    return s;
  }
  std::shared_ptr<nodes::state_writer>
  add_state(time_event& ev, std::vector<std::pair<int, int>> values)
  {
    auto n = std::make_shared<nodes::state_writer>(state(std::move(values)));
    graph->add_node(n);
    ev.add_time_process(std::make_shared<nodes::state_process>(n));
    return n;
  }

  void tick(int64_t duration = 1)
  {
    st.begin_tick();
    token_request parent;
    parent.start_sample = 0;
    parent.length_sample = 64;
    st.samples_since_start += 64;
    root->tick(ossia::time_value{duration}, parent);
    graph->state(st);
    st.commit();
  }
  void seek(int64_t date, bool by_offset)
  {
    if(by_offset)
      root->offset(ossia::time_value{date});
    else
      root->transport(ossia::time_value{date});
  }
  sends take() { return std::exchange(sent, {}); }
};

//! A document made from a seed. The dates of the messages are even, those of the
//! events odd: playback handles an event at the end of the tick before its date,
//! and the messages of a date in the next one. No scenario has an event where the
//! interval it is in ends: a seek to that very date sends the state of the inner
//! one first, and playback in the order of the nodes.
struct random_score : score
{
  std::mt19937 rng;
  std::mt19937 parts_rng;
  bool parts{};
  int value{};
  //! When the clips of the tracks of the root start
  std::vector<int64_t> starts;
  //! What is in it, to read a failure
  std::ostringstream text;
  int indent{};
  std::ostream& line() { return text << '\n' << std::string(indent * 2, ' '); }
  std::vector<std::pair<std::shared_ptr<time_event>, std::vector<std::pair<int, int>>>>
      states;

  //! With `parts`, only a part of the content of the clips loops.
  explicit random_score(uint32_t seed, bool parts = false)
      : rng{seed}
      , parts_rng{seed}
      , parts{parts}
  {
    root_processes();
    // The states run after the messages of the same tick
    for(auto& [ev, values] : states)
      add_state(*ev, values);
  }

  int in(int from, int to) { return std::uniform_int_distribution{from, to}(rng); }
  bool chance(int percent) { return in(0, 99) < percent; }

  std::vector<entry> entries(int64_t length, int odd, int64_t from = 0)
  {
    std::vector<entry> res;
    for(int i = in(1, 4); i-- > 0;)
      if(const int64_t date = in(0, length / 2 - 1) * 2 + odd; date >= from)
        res.push_back({date, in(0, 2), ++value});
    return res;
  }

  auto some_messages(int64_t length, bool odd, bool before)
  {
    const bool loops = chance(40);
    const int64_t offset = chance(30) ? in(1, 6) * 2 : 0;
    const int64_t loop = in(3, 12) * 2;
    const auto list
        = entries((loops ? loop : length) + offset, odd, before ? 0 : offset);
    line() << "messages offset " << offset << " loop " << (loops ? loop : 0);
    for(auto [date, target, v] : list)
      text << " | " << date << ": " << char('a' + target) << '=' << v;
    auto p = messages(list);
    p->set_start_offset(ossia::time_value{offset});
    p->set_loops(loops);
    p->set_loop_duration(ossia::time_value{loop});
    return p;
  }

  void some_state(const std::shared_ptr<time_event>& ev)
  {
    if(chance(60))
    {
      states.push_back({ev, {{in(0, 2), ++value}}});
      const auto [target, v] = states.back().second[0];
      line() << "state " << char('a' + target) << '=' << v;
    }
  }

  std::shared_ptr<scenario> some_scenario(int64_t length, bool odd, int depth)
  {
    auto sc = std::make_shared<scenario>();
    graph->add_node(sc->node);
    const auto first = sc->get_start_time_sync();
    auto start_event = add_event(*first);
    line() << "scenario";
    indent++;
    // At the start, it is sent with the messages
    if(!odd)
    {
      const auto later = std::move(states);
      states.clear();
      some_state(start_event);
      for(auto& [ev, values] : states)
        add_state(*ev, values);
      states = later;
    }

    for(int branch = in(1, 3); branch-- > 0;)
    {
      auto from = start_event;
      int64_t date = 0;
      for(int i = in(1, 3); i-- > 0;)
      {
        // An odd date for the root
        int64_t next = date + in(1, length / 4) * 2;
        next += (next + odd) % 2 == 0;
        if(next == length)
          next += 2;
        auto sync = add_sync();
        sc->add_time_sync(sync);
        auto to = add_event(*sync);
        line() << "interval " << date << " to " << next;
        some_state(to);
        auto itv = make_interval(*from, *to, next - date);
        fill(*itv, next - date, (date + odd) % 2, depth + 1);
        sc->add_time_interval(itv);
        from = to;
        date = next;
      }
    }
    indent--;
    return sc;
  }

  std::shared_ptr<ossia::track> some_track()
  {
    auto t = std::make_shared<ossia::track>();
    graph->add_node(t->node);
    line() << "track";
    auto content = std::make_unique<track_content>();
    std::vector<int64_t> own_starts;
    int64_t date = 0, last_clip = -1;
    for(int i = in(1, 4); i-- > 0;)
    {
      date += in(0, 5) * 2;
      clip_settings s;
      s.length = ossia::time_value{in(1, 12) * 2};
      if(chance(30))
      {
        // Not known to a seek: which one the track plays first
        if(date == last_clip)
          date += 2;
        auto cue = std::make_shared<clip_states>();
        const auto st = state({{in(0, 2), ++value}});
        cue->start.add(st);
        content->add_state(ossia::time_value{date}, true, st);
        content->add({nullptr, s, ossia::time_value{date}, false, cue});
        line() << "cue at " << date << " value " << value;
        continue;
      }
      last_clip = date;
      const int64_t duration = in(2, 12) * 2;
      s.content_start = ossia::time_value{in(0, 1) * in(0, duration / 2 - 1) * 2};
      s.end = chance(50) ? clip_end_mode::loop : clip_end_mode::stop;
      if(s.end == clip_end_mode::loop && parts)
      {
        const auto some = [&](int64_t from, int64_t to) {
          return ossia::time_value{
              2 * std::uniform_int_distribution{from, to}(parts_rng)};
        };
        s.loop_start = some(0, duration / 2 - 1);
        s.loop_length = some(1, 6);
      }
      auto c = clips.emplace_back(std::make_shared<clip>(ossia::time_value{duration}));
      graph->add_node(c->node);
      line() << "clip at " << date << " length " << s.length.impl << " content "
             << duration << " from " << s.content_start.impl
             << (s.end == clip_end_mode::loop ? " loops " : "") << s.loop_start.impl
             << "+" << s.loop_length.impl;
      fill(*c->content(), duration, false, 2);
      content->add({c, s, ossia::time_value{date}, false});
      own_starts.push_back(date);
    }
    content->finish();
    t->swap_content(content);
    if(chance(40))
    {
      t->set_loops(true);
      t->set_loop_duration(ossia::time_value{in(5, 15) * 2});
      line() << "track loops " << t->loop_duration().impl;
    }
    for(const int64_t d : own_starts)
    {
      if(!t->loops())
        starts.push_back(d);
      else if(const int64_t loop = t->loop_duration().impl; d < loop)
        starts.insert(starts.end(), {d, d + loop, d + 2 * loop});
    }
    return t;
  }

  void fill(time_interval& itv, int64_t length, bool odd, int depth)
  {
    indent++;
    for(int i = in(0, 2); i-- > 0;)
      itv.add_time_process(some_messages(std::max<int64_t>(length, 2), odd, false));
    if(depth < 3 && length >= 8 && chance(40))
      itv.add_time_process(some_scenario(length, odd, depth));
    indent--;
  }

  void root_processes()
  {
    for(int i = in(1, 3); i-- > 0;)
      root->add_time_process(some_messages(60, false, true));
    for(int i = in(0, 2); i-- > 0;)
    {
      auto sc = some_scenario(40, false, 0);
      if(chance(50))
      {
        sc->set_loops(true);
        sc->set_loop_duration(ossia::time_value{in(5, 20) * 2});
        line() << "scenario loops " << sc->loop_duration().impl;
      }
      root->add_time_process(sc);
    }
    for(int i = in(0, 2); i-- > 0;)
      root->add_time_process(some_track());
  }

  std::array<int, 3> values()
  {
    std::array<int, 3> res{};
    for(auto [p, v] : take())
      res[p - 'a'] = v;
    return res;
  }
};
}

namespace
{
//! The first ones, and those that found something
std::vector<uint32_t> seeds(uint32_t count, std::initializer_list<uint32_t> found)
{
  std::vector<uint32_t> res(count);
  std::iota(res.begin(), res.end(), 0);
  res.insert(res.end(), found);
  return res;
}
}

TEST_CASE("A seek leaves what playing up to there leaves", "[seek]")
{
  const bool parts = GENERATE(false, true);
  CAPTURE(parts);
  for(const uint32_t seed : seeds(400, {6081, 6722, 7147}))
  {
    std::mt19937 rng{seed + 1000000};
    const int to = std::uniform_int_distribution{1, 110}(rng);
    INFO("seed " << seed << " to " << to);

    random_score linear{seed, parts};
    INFO(linear.text.str());
    linear.root->start();
    for(int i = 1; i < to; i++)
      linear.tick();
    auto expected = linear.values();
    linear.tick();
    // The states at the position were reached at the end of this tick
    const auto reached = linear.values();
    linear.tick();
    const auto at_date = linear.values();
    for(int i = 0; i < 3; i++)
      if(const int last = at_date[i] ? at_date[i] : reached[i])
        expected[i] = last;
    const auto only_there = [&](const std::array<int, 3>& got) {
      for(int i = 0; i < 3; i++)
        if(got[i] != at_date[i] && (at_date[i] || got[i] != reached[i]))
          return false;
      return true;
    };

    for(bool by_offset : {true, false})
    {
      INFO((by_offset ? "offset" : "transport"));
      random_score sought{seed, parts};
      sought.root->start();
      sought.seek(to, by_offset);
      sought.tick();
      const auto got = sought.values();
      CAPTURE(got, expected, reached, at_date);
      CHECK((by_offset ? got == expected : only_there(got)));
    }

    // While it plays
    random_score played{seed, parts};
    played.root->start();
    for(int i = std::uniform_int_distribution{1, 110}(rng); i-- > 0;)
      played.tick();
    played.take();
    played.seek(to, false);
    played.tick();
    const auto got = played.values();
    CAPTURE(got, reached, at_date);
    CHECK(only_there(got));
  }
}

TEST_CASE("A seek to where a clip starts leaves what playing leaves", "[seek][track]")
{
  const bool parts = GENERATE(false, true);
  CAPTURE(parts);
  for(const uint32_t seed : seeds(400, {4254}))
  {
    random_score linear{seed, parts};
    INFO("seed " << seed << linear.text.str());
    auto dates = linear.starts;
    std::sort(dates.begin(), dates.end());
    dates.erase(std::unique(dates.begin(), dates.end()), dates.end());

    linear.root->start();
    std::array<int, 3> expected{};
    int64_t date = 0;
    for(const int64_t to : dates)
    {
      if(to == 0)
        continue;
      for(; date <= to; date++)
      {
        linear.tick();
        const auto now = linear.values();
        for(int i = 0; i < 3; i++)
          if(now[i])
            expected[i] = now[i];
      }

      INFO("to " << to);
      random_score sought{seed, parts};
      sought.root->start();
      sought.seek(to, true);
      sought.tick();
      CHECK(sought.values() == expected);
    }
  }
}

TEST_CASE("What a clip starts with is newer than what the others hold", "[seek][track]")
{
  const bool newer_first = GENERATE(true, false);
  const bool loops = GENERATE(false, true);
  const int older = GENERATE(12, 14);
  CAPTURE(newer_first, loops, older);

  const auto sent = [&](bool seeks) {
    score f;
    const auto add = [&](int64_t start, int64_t length, entry e, bool loop) {
      auto t = std::make_shared<ossia::track>();
      f.graph->add_node(t->node);
      auto c = f.clips.emplace_back(std::make_shared<clip>(20_tv));
      f.graph->add_node(c->node);
      c->content()->add_time_process(f.messages({e}));
      clip_settings s;
      s.length = ossia::time_value{length};
      s.end = clip_end_mode::stop;
      auto content = std::make_unique<track_content>();
      content->add({c, s, ossia::time_value{start}, false});
      content->finish();
      t->swap_content(content);
      t->set_loops(loop);
      t->set_loop_duration(14_tv);
      f.root->add_time_process(t);
    };
    const auto newer = [&] { add(loops ? 0 : 14, 8, {0, 0, 20}, loops); };
    if(newer_first)
      newer();
    add(10, 14, {older - 10, 0, 30}, false);
    if(!newer_first)
      newer();

    f.root->start();
    if(seeks)
      f.seek(14, true);
    else
      for(int i = 0; i < 14; i++)
        f.tick();
    if(!seeks)
      f.take();
    f.tick();
    return f.take();
  };

  const auto played = sent(false), sought = sent(true);
  CAPTURE(played, sought);
  REQUIRE(!sought.empty());
  CHECK(sought.back() == played.back());
  if(older < 14)
    CHECK(sought == sends{{'a', 20}});
}

TEST_CASE("A seek follows the order of what is close in time", "[seek][track]")
{
  const bool swapped = GENERATE(false, true);
  CAPTURE(swapped);
  struct placed
  {
    int64_t start, length, content_start;
    clip_end_mode end;
    entry message;
    int64_t loop_start{}, loop_length{};
  };
  constexpr auto stop = clip_end_mode::stop, loop = clip_end_mode::loop;
  const auto sent = [&](placed a, placed b, int64_t to, int64_t tick, bool seeks) {
    score f;
    if(swapped)
      std::swap(a, b);
    for(const auto& p : {a, b})
    {
      auto t = std::make_shared<ossia::track>();
      f.graph->add_node(t->node);
      auto c = f.clips.emplace_back(std::make_shared<clip>(20_tv));
      f.graph->add_node(c->node);
      c->content()->add_time_process(f.messages({p.message}));
      auto content = std::make_unique<track_content>();
      content->add(
          {c,
           {.content_start = ossia::time_value{p.content_start},
            .length = ossia::time_value{p.length},
            .loop_start = ossia::time_value{p.loop_start},
            .loop_length = ossia::time_value{p.loop_length},
            .end = p.end},
           ossia::time_value{p.start},
           false});
      content->finish();
      t->swap_content(content);
      f.root->add_time_process(t);
    }
    f.root->start();
    if(seeks)
      f.seek(to, true);
    else
      for(int i = 0; i < to; i++)
        f.tick();
    f.tick(tick);
    REQUIRE(!f.sent.empty());
    return f.sent.back();
  };
  const auto same = [&](placed a, placed b, int64_t to, int64_t tick, int expected) {
    CHECK(sent(a, b, to, tick, false) == std::pair{'a', expected});
    CHECK(sent(a, b, to, tick, true) == std::pair{'a', expected});
  };

  SECTION("what is where a clip ends is before what starts there")
  {
    same({2, 8, 0, stop, {8, 0, 1}}, {10, 10, 0, stop, {0, 0, 2}}, 12, 1, 2);
    same({2, 8, 0, stop, {8, 0, 1}}, {8, 10, 0, stop, {2, 0, 2}}, 12, 1, 2);
  }
  SECTION("the first tick is after all that was before the seek")
  {
    same({0, 40, 0, stop, {16, 0, 1}}, {0, 40, 0, stop, {10, 0, 2}}, 14, 4, 1);
    same({0, 16, 0, stop, {16, 0, 1}}, {0, 40, 0, stop, {10, 0, 2}}, 15, 1, 1);
  }
  SECTION("what a clip starts with, after several passes of its loop")
  {
    // At the same date, the last node counts
    const placed looped{10, 40, 14, loop, {2, 0, 1}, 12, 4};
    const placed other{0, 40, 0, stop, {10, 0, 2}};
    same(looped, other, 30, 1, swapped ? 1 : 2);
  }
}

TEST_CASE("What a clip starts with is sent when its track starts it", "[seek][track]")
{
  const bool cue_first = GENERATE(true, false);
  const int to = GENERATE(8, 10);
  CAPTURE(cue_first, to);

  const auto sent = [&](bool seeks) {
    score f;
    const auto add_track = [&](auto fill) {
      auto t = std::make_shared<ossia::track>();
      f.graph->add_node(t->node);
      auto content = std::make_unique<track_content>();
      fill(*content);
      content->finish();
      t->swap_content(content);
      f.root->add_time_process(t);
    };
    const auto cue = [&](track_content& content) {
      auto states = std::make_shared<clip_states>();
      const auto st = f.state({{0, 1}});
      states->start.add(st);
      content.add_state(8_tv, true, st);
      content.add({nullptr, {.length = 4_tv}, 8_tv, false, states});
    };

    if(cue_first)
      add_track(cue);
    std::shared_ptr<time_event> last;
    add_track([&](track_content& content) {
      auto c = f.clips.emplace_back(std::make_shared<clip>(20_tv));
      f.graph->add_node(c->node);
      auto sc = std::make_shared<scenario>();
      f.graph->add_node(sc->node);
      auto sync = f.add_sync();
      sc->add_time_sync(sync);
      last = add_event(*sync);
      sc->add_time_interval(
          f.make_interval(*add_event(*sc->get_start_time_sync()), *last, 7));
      c->content()->add_time_process(sc);
      content.add(
          {c,
           {.content_start = 8_tv, .length = 12_tv, .end = clip_end_mode::stop},
           8_tv,
           false});
    });
    if(!cue_first)
      add_track(cue);
    f.add_state(*last, {{0, 2}});

    f.root->start();
    if(seeks)
      f.seek(to, true);
    else
      for(int i = 0; i < to; i++)
        f.tick();
    f.tick();
    REQUIRE(!f.sent.empty());
    return f.sent.back();
  };
  CHECK(sent(false) == std::pair{'a', cue_first ? 2 : 1});
  CHECK(sent(true) == std::pair{'a', cue_first ? 2 : 1});
}

namespace
{
//! An interval of 10, a state, and an interval after it
struct state_at_10 : score
{
  std::shared_ptr<scenario> sc = std::make_shared<scenario>();
  std::shared_ptr<time_event> reached;
  std::shared_ptr<time_interval> next;
  std::shared_ptr<nodes::state_writer> writer;

  explicit state_at_10(ossia::state sent, bool added_first = true)
  {
    graph->add_node(sc->node);
    auto s1 = add_sync(), s2 = add_sync();
    sc->add_time_sync(s1);
    sc->add_time_sync(s2);
    reached = add_event(*s1);
    sc->add_time_interval(
        make_interval(*add_event(*sc->get_start_time_sync()), *reached, 10));
    next = make_interval(*reached, *add_event(*s2), 100);
    sc->add_time_interval(next);
    writer = std::make_shared<nodes::state_writer>(std::move(sent));
    if(added_first)
      add();
  }
  explicit state_at_10(int value, bool added_first = true)
      : state_at_10{ossia::state{}, added_first}
  {
    writer->data = state({{0, value}});
  }
  void add()
  {
    graph->add_node(writer);
    reached->add_time_process(std::make_shared<nodes::state_process>(writer));
  }
};
}

TEST_CASE("The state a seek goes to is before what plays there", "[seek]")
{
  const bool state_first = GENERATE(false, true);
  const bool in_next = GENERATE(false, true);
  const int date = GENERATE(10, 12);
  const bool by_offset = GENERATE(false, true);
  CAPTURE(state_first, in_next, date, by_offset);

  state_at_10 f{1, state_first};
  if(in_next)
    f.next->add_time_process(f.messages({{date - 10, 0, 2}}));
  else
    f.root->add_time_process(f.messages({{date, 0, 2}}));
  if(!state_first)
    f.add();
  f.root->add_time_process(f.sc);
  f.root->start();

  f.seek(10, by_offset);
  f.tick(4);
  const auto got = f.take();
  REQUIRE(!got.empty());
  CHECK(got.back() == std::pair{'a', 2});
  CHECK(got.size() <= 2);
}

TEST_CASE("The state a seek goes to is sent once, and again by later passes", "[seek]")
{
  const bool by_offset = GENERATE(false, true);
  CAPTURE(by_offset);
  state_at_10 f{1};
  f.root->add_time_process(f.sc);

  SECTION("in a loop")
  {
    f.sc->set_loops(true);
    f.sc->set_loop_duration(20_tv);
    f.root->start();
    f.seek(10, by_offset);
    for(int i = 0; i < 5; i++)
      f.tick();
    CHECK(f.take() == sends{{'a', 1}});
    for(int i = 0; i < 20; i++)
      f.tick();
    CHECK(f.take() == sends{{'a', 1}});
  }
  SECTION("moved away before a tick")
  {
    f.root->start();
    f.seek(10, by_offset);
    f.take();
    f.seek(5, by_offset);
    f.tick(10);
    CHECK(f.take() == sends{{'a', 1}});
  }
  SECTION("stopped before a tick")
  {
    f.root->start();
    f.seek(10, by_offset);
    f.take();
    f.root->stop();
    f.root->start();
    f.tick(15);
    CHECK(f.take() == sends{{'a', 1}});
  }
  SECTION("muted, then not")
  {
    f.root->start();
    f.writer->set_mute(true);
    f.seek(10, by_offset);
    f.writer->set_mute(false);
    f.tick();
    CHECK(f.take() == sends{{'a', 1}});
  }
}

TEST_CASE("The state a seek goes to waits for playback to go on", "[seek]")
{
  const bool by_offset = GENERATE(false, true);
  CAPTURE(by_offset);
  state_at_10 f{1};
  f.root->add_time_process(f.sc);
  f.root->start();
  f.tick(2);
  f.root->pause();
  f.seek(10, by_offset);
  CHECK(f.take() == sends{});

  SECTION("as it was")
  {
    f.root->resume();
    f.tick();
    CHECK(f.take() == sends{{'a', 1}});
    f.tick();
    CHECK(f.take() == sends{});
  }
  SECTION("moved there again")
  {
    f.seek(10, by_offset);
    CHECK(f.take() == sends{});
    f.root->resume();
    f.tick();
    CHECK(f.take() == sends{{'a', 1}});
  }
  SECTION("moved away")
  {
    f.seek(5, by_offset);
    f.root->resume();
    f.tick();
    CHECK(f.take() == sends{});
    f.tick(10);
    CHECK(f.take() == sends{{'a', 1}});
  }
  SECTION("with another value since")
  {
    const bool new_room = GENERATE(false, true);
    f.writer->data = f.state({{1, 3}});
    if(new_room)
      f.writer->seek = nodes::state_seek{f.writer->data, {}, {}};
    f.root->resume();
    f.tick();
    CHECK(f.take() == sends{{'b', 3}});
  }
  SECTION("another score is moved")
  {
    state_at_10 other{4};
    other.root->add_time_process(other.sc);
    other.root->start();
    other.seek(10, by_offset);
    f.root->resume();
    f.tick();
    CHECK(f.take() == sends{{'a', 1}});
    other.tick();
    CHECK(other.take() == sends{{'a', 4}});
  }
}

TEST_CASE("The parts set where a seek goes are sent as one value", "[seek]")
{
  state_at_10 f{ossia::state{}};
  auto xy = f.device.create_child("xy")->create_parameter(val_type::VEC2F);
  xy->push_value(make_vec(1.f, 2.f));
  int count = 0;
  xy->add_callback([&](const ossia::value&) { count++; });
  auto second = std::make_shared<nodes::state_writer>();
  f.writer->data.add(message{destination{*xy, destination_index{0}}, 5.f, {}});
  second->data.add(message{destination{*xy, destination_index{1}}, 6.f, {}});
  f.graph->add_node(second);
  f.reached->add_time_process(std::make_shared<nodes::state_process>(second));
  f.root->add_time_process(f.sc);
  f.root->start();
  f.seek(10, GENERATE(false, true));
  CHECK(count == 0);
  f.tick();
  CHECK(xy->value() == ossia::value{make_vec(5.f, 6.f)});
  CHECK(count == 1);
}

TEST_CASE("A transport sends only the state at the position, once", "[seek]")
{
  state_at_10 f{1};
  auto before = std::make_shared<scenario>();
  f.graph->add_node(before->node);
  auto s1 = f.add_sync(), s2 = f.add_sync();
  before->add_time_sync(s1);
  before->add_time_sync(s2);
  auto e1 = add_event(*s1);
  before->add_time_interval(
      f.make_interval(*add_event(*before->get_start_time_sync()), *e1, 6));
  before->add_time_interval(f.make_interval(*e1, *add_event(*s2), 100));
  f.add_state(*e1, {{0, 5}, {1, 6}});
  f.root->add_time_process(before);
  f.root->add_time_process(f.messages({{4, 0, 7}, {8, 2, 8}}));
  f.root->add_time_process(f.sc);
  f.root->start();

  for(const int to : {10, 12, 10})
  {
    CAPTURE(to);
    f.seek(to, false);
    CHECK(f.take() == sends{});
    for(int i = 0; i < 5; i++)
      f.tick();
    CHECK(f.take() == (to == 10 ? sends{{'a', 1}} : sends{}));
  }
}

namespace
{
struct input_recorder final : nonowning_graph_node
{
  value_inlet in;
  std::vector<int> got;
  input_recorder() { m_inlets.push_back(&in); }
  std::string label() const noexcept override { return "input_recorder"; }
  void run(const token_request&, exec_state_facade) noexcept override
  {
    for(const auto& v : (*in).get_data())
      got.push_back(ossia::convert<int>(v.value));
  }
};
}

TEST_CASE("The state a seek goes to writes to the inlet of a process once", "[seek]")
{
  const bool by_offset = GENERATE(false, true);
  const bool paused = GENERATE(false, true);
  const bool state_first = GENERATE(false, true);
  CAPTURE(by_offset, paused, state_first);

  state_at_10 f{ossia::state{}};
  auto node = std::make_shared<input_recorder>();
  f.graph->add_node(node);
  f.writer->execution
      = std::shared_ptr<const execution_state>{std::shared_ptr<void>{}, &f.st};
  f.writer->inlets.push_back({{.node = node, .inlet = &node->in}, 7});
  auto process = std::make_shared<node_process>(node);
  if(state_first)
    f.root->add_time_process(f.sc);
  f.root->add_time_process(process);
  if(!state_first)
    f.root->add_time_process(f.sc);
  f.root->start();
  f.tick();

  if(paused)
    f.root->pause();
  f.seek(10, by_offset);
  CHECK((*node->in).get_data().empty());
  if(paused)
  {
    f.st.samples_since_start += 640;
    f.root->resume();
  }
  f.tick();
  CHECK(node->got == std::vector{7});
  for(int i = 0; i < 5; i++)
    f.tick();
  CHECK(node->got == std::vector{7});
}

TEST_CASE("The impulses of the state a seek goes to are for the tick", "[seek]")
{
  const bool by_offset = GENERATE(false, true);
  state_at_10 f{1};
  int bangs = 0;
  auto bang = f.device.create_child("bang")->create_parameter(val_type::IMPULSE);
  bang->add_callback([&](const ossia::value&) { bangs++; });
  f.writer->data.add(message{destination{*bang}, ossia::impulse{}, {}});
  f.root->add_time_process(f.sc);
  f.root->start();
  f.seek(10, by_offset);
  CHECK(bangs == 0);
  f.tick();
  CHECK(bangs == 1);
  CHECK(f.take() == sends{{'a', 1}});
}

TEST_CASE("The condition where a seek goes is looked at by the tick", "[seek]")
{
  const bool holds = GENERATE(false, true);
  const bool by_offset = GENERATE(false, true);
  CAPTURE(holds, by_offset);
  state_at_10 f{1};
  f.reached->set_expression(
      holds ? expressions::make_expression_atom(
                  1, expressions::comparator::EQUAL, 1)
            : expressions::make_expression_false());
  f.root->add_time_process(f.messages({{4, 0, 2}}));
  f.root->add_time_process(f.sc);
  f.root->start();
  f.seek(10, by_offset);
  f.tick();
  sends expected;
  if(by_offset)
    expected.emplace_back('a', 2);
  if(holds)
    expected.emplace_back('a', 1);
  CHECK(f.take() == expected);
}

TEST_CASE("A part set later is not lost to the whole value set before", "[seek]")
{
  // At the position, or before it
  const int to = GENERATE(10, 12);
  const bool messages_first = GENERATE(false, true);
  CAPTURE(to, messages_first);
  state_at_10 f{ossia::state{}};
  auto xy = f.device.create_child("xy")->create_parameter(val_type::VEC2F);
  f.writer->data.add(message{destination{*xy, destination_index{1}}, 5.f, {}});

  std::vector<timed_message_list::target> targets{{.destination = destination{*xy}}};
  std::vector<timed_message_list::event> events{{4_tv, 0, make_vec(1.f, 2.f)}};
  auto list
      = std::make_unique<timed_message_list>(std::move(targets), std::move(events));
  auto n = std::make_shared<nodes::timed_messages>();
  n->swap_messages(list);
  f.graph->add_node(n);
  auto p = std::make_shared<timed_messages_process>(n);

  if(messages_first)
    f.root->add_time_process(p);
  f.root->add_time_process(f.sc);
  if(!messages_first)
    f.root->add_time_process(p);
  f.root->start();
  f.seek(to, true);
  f.tick();
  CHECK(xy->value() == ossia::value{make_vec(1.f, 5.f)});
}

TEST_CASE("Playing goes on after a seek as if it had not happened", "[seek]")
{
  const bool parts = GENERATE(false, true);
  CAPTURE(parts);
  for(uint32_t seed = 0; seed < 200; seed++)
  {
    std::mt19937 rng{seed + 2000000};
    const int to = std::uniform_int_distribution{1, 60}(rng);
    INFO("seed " << seed << " to " << to);

    random_score linear{seed, parts};
    linear.root->start();
    for(int i = 0; i <= to; i++)
      linear.tick();
    linear.take();

    random_score sought{seed, parts};
    sought.root->start();
    sought.seek(to, false);
    sought.tick();
    sought.take();
    for(int i = 0; i < 50; i++)
    {
      INFO("tick " << i);
      linear.tick();
      sought.tick();
      REQUIRE(sought.take() == linear.take());
    }
  }
}

TEST_CASE("After a seek each address is sent one value", "[seek]")
{
  score f;
  auto sc = std::make_shared<scenario>();
  f.graph->add_node(sc->node);
  auto s1 = f.add_sync(), s2 = f.add_sync(), s3 = f.add_sync();
  for(auto& s : {s1, s2, s3})
    sc->add_time_sync(s);
  auto e0 = add_event(*sc->get_start_time_sync());
  auto e1 = add_event(*s1), e2 = add_event(*s2), e3 = add_event(*s3);
  auto i1 = f.make_interval(*e0, *e1, 100);
  auto i2 = f.make_interval(*e1, *e2, 100);
  auto i3 = f.make_interval(*e2, *e3, 1000);
  for(auto& i : {i1, i2, i3})
    sc->add_time_interval(i);
  i1->add_time_process(f.messages({{10, 0, 1}, {20, 1, 2}}));
  i2->add_time_process(f.messages({{10, 0, 3}}));
  i3->add_time_process(f.messages({{50, 2, 4}}));
  f.add_state(*e1, {{0, 5}, {1, 6}});
  // It plays all along, and was last set before the rest
  f.root->add_time_process(f.messages({{0, 0, 7}, {5, 1, 8}, {190, 2, 9}}));
  f.root->add_time_process(sc);
  f.root->start();

  f.seek(300, true);
  f.tick();
  auto got = f.take();
  std::sort(got.begin(), got.end());
  CHECK(got == sends{{'a', 3}, {'b', 6}, {'c', 4}});

  f.seek(195, true);
  f.tick();
  got = f.take();
  std::sort(got.begin(), got.end());
  CHECK(got == sends{{'a', 3}, {'b', 6}, {'c', 9}});

  // The value of the messages that play is the latest one
  f.seek(50, true);
  f.tick();
  got = f.take();
  std::sort(got.begin(), got.end());
  CHECK(got == sends{{'a', 1}, {'b', 2}});
}

TEST_CASE("The states of the scenes count in a seek", "[seek][scene_clock]")
{
  score f;
  auto clock = std::make_shared<scene_clock>(
      std::shared_ptr<const execution_state>{std::shared_ptr<void>{}, &f.st});
  f.root->set_scene_clock(clock);
  const auto scene_state = [&](std::vector<std::pair<int, int>> values) {
    auto n = std::make_shared<nodes::state_writer>(f.state(std::move(values)));
    f.graph->add_node(n);
    return std::make_shared<nodes::state_process>(n);
  };
  std::vector<scene_clock::entry> scenes{
      {.id = 1, .state = scene_state({{0, 1}, {1, 2}})},
      {.id = 2, .state = scene_state({{0, 3}})}};
  clock->swap_scenes(scenes);

  std::vector<timed_message_list::target> targets;
  auto& target = targets.emplace_back(
      timed_message_list::target{.destination = destination{*f.params[0]}});
  target.scenes = clock;
  std::vector<timed_message_list::event> launches{{100_tv, 0, 1}, {200_tv, 0, 2}};
  if(GENERATE(false, true))
  {
    launches.clear();
    std::vector<scene_marker> markers{{100_tv, 1}, {200_tv, 2}};
    clock->swap_markers(markers);
  }
  auto list
      = std::make_unique<timed_message_list>(std::move(targets), std::move(launches));
  auto n = std::make_shared<nodes::timed_messages>();
  n->swap_messages(list);
  f.graph->add_node(n);
  f.root->add_time_process(std::make_shared<timed_messages_process>(n));
  f.root->add_time_process(f.messages({{50, 0, 10}, {50, 1, 11}, {150, 0, 12}}));
  f.root->start();

  const auto after = [&](int64_t date, bool by_offset = true) {
    f.seek(date, by_offset);
    f.tick();
    f.tick();
    auto got = f.take();
    std::sort(got.begin(), got.end());
    return got;
  };
  CHECK(after(90) == sends{{'a', 10}, {'b', 11}});
  CHECK(after(120) == sends{{'a', 1}, {'b', 2}});
  CHECK(after(180) == sends{{'a', 12}, {'b', 2}});
  CHECK(clock->current() == 1);
  // The first scene set b, and the second one a
  CHECK(after(250) == sends{{'a', 3}, {'b', 2}});
  CHECK(clock->current() == 2);
  // The scene follows a transport, without what it set
  CHECK(after(120, false).empty());
  CHECK(clock->current() == 1);
}

namespace
{
//! An interval of 10 with two processes that have a message at its end, then
//! another interval
struct ending : score
{
  std::shared_ptr<scenario> sc = std::make_shared<scenario>();
  std::shared_ptr<time_sync> middle = add_sync();
  std::shared_ptr<time_interval> first;

  explicit ending(bool trigger = false)
  {
    graph->add_node(sc->node);
    auto last = add_sync();
    sc->add_time_sync(middle);
    sc->add_time_sync(last);
    auto e0 = add_event(*sc->get_start_time_sync());
    auto e1 = add_event(*middle), e2 = add_event(*last);
    first = make_interval(*e0, *e1, 10);
    if(trigger)
    {
      middle->set_expression(expressions::make_expression_false());
      first->set_min_duration(0_tv);
      first->set_max_duration(Infinite);
    }
    auto second = make_interval(*e1, *e2, 100);
    sc->add_time_interval(first);
    sc->add_time_interval(second);
    first->add_time_process(messages({{0, 2, 1}, {10, 0, 2}, {11, 0, 3}}));
    first->add_time_process(messages({{10, 1, 4}, {20, 1, 5}}));
    auto loop = messages({{0, 2, 6}, {10, 2, 7}});
    loop->set_loops(true);
    loop->set_loop_duration(10_tv);
    first->add_time_process(loop);
    root->add_time_process(sc);
    root->start();
  }
  sends run(int ticks, int64_t duration = 1)
  {
    while(ticks-- > 0)
      tick(duration);
    auto res = take();
    std::sort(res.begin(), res.end());
    return res;
  }
};
}

TEST_CASE("What is at the end of an interval is sent when it ends", "[end]")
{
  SECTION("at its date")
  {
    const int64_t duration = GENERATE(1, 3, 10, 40);
    ending f;
    CHECK(f.run(50, duration) == sends{{'a', 2}, {'b', 4}, {'c', 1}, {'c', 6}});
  }
  SECTION("by a trigger, early")
  {
    ending f{true};
    CHECK(f.run(5) == sends{{'c', 1}, {'c', 6}});
    f.middle->start_trigger_request();
    CHECK(f.run(50) == sends{{'a', 2}, {'b', 4}});
  }
  SECTION("by a trigger, late")
  {
    ending f{true};
    f.run(10);
    CHECK(f.run(5) == sends{{'a', 2}, {'a', 3}, {'b', 4}, {'c', 6}});
    f.middle->start_trigger_request();
    CHECK(f.run(50).empty());
  }
  SECTION("not when it is stopped")
  {
    ending f;
    f.run(5);
    f.sc->request_stop_interval(*f.first);
    CHECK(f.run(50).empty());
  }
  SECTION("not when all is stopped")
  {
    ending f;
    f.run(5);
    f.root->stop();
    f.tick(0);
    CHECK(f.take().empty());
  }
}

TEST_CASE("A seek counts what is at the end of an interval", "[seek][end]")
{
  const bool by_offset = GENERATE(true, false);
  ending f;
  f.seek(50, by_offset);
  CHECK(f.run(1) == (by_offset ? sends{{'a', 2}, {'b', 4}, {'c', 6}} : sends{}));
  f.seek(9, by_offset);
  CHECK(
      f.run(1)
      == (by_offset ? sends{{'a', 2}, {'b', 4}, {'c', 6}} : sends{{'a', 2}, {'b', 4}}));
  CHECK(f.run(50).empty());
  f.seek(10, by_offset);
  CHECK(
      f.run(50)
      == (by_offset ? sends{{'a', 2}, {'b', 4}, {'c', 6}} : sends{{'a', 2}, {'b', 4}}));
}

TEST_CASE("What is at the end of a clip is sent when it ends", "[end][track]")
{
  score f;
  const auto [mode, window, count]
      = GENERATE(table<clip_end_mode, int64_t, int>({
          {clip_end_mode::stop, 10, 1},
          {clip_end_mode::stop, 25, 1},
          {clip_end_mode::hold, 25, 1},
          {clip_end_mode::loop, 25, 0},
          {clip_end_mode::stop, 5, 0},
      }));
  auto c = f.clips.emplace_back(std::make_shared<clip>(10_tv));
  f.graph->add_node(c->node);
  c->content()->add_time_process(f.messages({{10, 0, 1}, {12, 0, 2}}));
  c->content()->add_time_process(f.messages({{10, 1, 3}}));
  auto t = std::make_shared<ossia::track>();
  f.graph->add_node(t->node);
  clip_settings s;
  s.length = ossia::time_value{window};
  s.end = mode;
  auto content = std::make_unique<track_content>();
  content->add({c, s, 20_tv, false});
  content->finish();
  t->swap_content(content);
  f.root->add_time_process(t);
  f.root->start();

  const int64_t duration = GENERATE(1, 7, 100);
  for(int64_t date = 0; date < 100; date += duration)
    f.tick(duration);
  auto got = f.take();
  std::sort(got.begin(), got.end());
  CHECK(got == (count ? sends{{'a', 1}, {'b', 3}} : sends{}));

  f.seek(32, true);
  f.tick();
  f.tick();
  got = f.take();
  std::sort(got.begin(), got.end());
  CHECK(got == (count ? sends{{'a', 1}, {'b', 3}} : sends{}));
}

namespace
{
//! Messages each 100 in a content, at a speed or a tempo of its own
struct at_speeds : score
{
  std::shared_ptr<clip> outer;
  std::vector<std::shared_ptr<time_interval>> locked;

  std::shared_ptr<ossia::track> track_of(const std::shared_ptr<clip>& c, clip_settings s)
  {
    auto t = std::make_shared<ossia::track>();
    graph->add_node(t->node);
    auto content = std::make_unique<track_content>();
    content->add({c, s, 50_tv, false});
    content->finish();
    t->swap_content(content);
    return t;
  }
  std::shared_ptr<clip> clip_of(int64_t duration, double speed, double tempo)
  {
    auto c = clips.emplace_back(std::make_shared<clip>(ossia::time_value{duration}));
    graph->add_node(c->node);
    c->content()->set_speed(speed);
    if(tempo > 0.)
    {
      tempo_curve curve;
      curve.set_x0(0);
      curve.set_y0(tempo);
      c->content()->set_tempo_curve(curve);
    }
    return c;
  }

  at_speeds(double parent, double nested, double local, double tempo, clip_settings s)
  {
    std::vector<entry> all;
    for(int i = 0; i < 100; i++)
      all.push_back({i * 100, 0, i + 1});
    auto inner = clip_of(6000, local, tempo);
    inner->content()->add_time_process(messages(all));
    auto t = track_of(inner, s);
    root->set_speed(parent);
    if(nested > 0.)
    {
      outer = clip_of(100000, nested, 0.);
      outer->content()->add_time_process(t);
      clip_settings whole;
      whole.length = 100000_tv;
      t = track_of(outer, whole);
    }
    root->add_time_process(t);
    root->start();
  }
  int last(int before = 0)
  {
    for(auto [p, v] : take())
      before = v;
    return before;
  }
};
}

TEST_CASE("A seek counts the speeds of all that a clip is in", "[seek][speed]")
{
  const double parent = GENERATE(0.5, 1., 2.);
  const double nested = GENERATE(0., 0.5, 2.);
  const double local = GENERATE(0.5, 1., 2.);
  const double tempo = GENERATE(0., 90., 120.);
  clip_settings s;
  s.length = 1037_tv;
  s.end = GENERATE(clip_end_mode::stop, clip_end_mode::hold, clip_end_mode::loop);
  CAPTURE(parent, nested, local, tempo, int(s.end));

  // Inside of the clip, then past its end
  for(int64_t date : {744, 4400})
  {
    CAPTURE(date);
    at_speeds linear{parent, nested, local, tempo, s};
    int expected = 0;
    while(linear.root->get_date() < ossia::time_value{date})
    {
      linear.tick(4);
      expected = linear.last(expected);
    }
    REQUIRE(linear.root->get_date() == ossia::time_value{date});
    linear.tick(16);
    // Without the values, only what plays from there
    const int played = linear.last();
    if(played)
      expected = played;

    for(bool by_offset : {true, false})
    {
      CAPTURE(by_offset);
      at_speeds sought{parent, nested, local, tempo, s};
      sought.seek(date, by_offset);
      sought.tick(16);
      CHECK(sought.last() == (by_offset ? expected : played));
    }
  }
}

namespace
{
//! The same three values in a scenario, a lane of messages, the states of clips on
//! a track, and the content of a clip
struct same_content : score
{
  enum kind
  {
    states,
    message_lane,
    clip_cues,
    clip_content
  };

  std::shared_ptr<time_process> process;

  std::shared_ptr<scenario> three_states()
  {
    auto sc = std::make_shared<scenario>();
    graph->add_node(sc->node);
    auto from = add_event(*sc->get_start_time_sync());
    int64_t date = 0;
    int value = 0;
    for(int64_t next : {10, 60, 80, 1000})
    {
      auto sync = add_sync();
      sc->add_time_sync(sync);
      auto to = add_event(*sync);
      sc->add_time_interval(make_interval(*from, *to, next - date));
      if(value < 3)
        add_state(*to, {{value, value + 1}});
      value++;
      from = to;
      date = next;
    }
    return sc;
  }

  std::shared_ptr<ossia::track> track_of(std::unique_ptr<track_content> content)
  {
    auto t = std::make_shared<ossia::track>();
    graph->add_node(t->node);
    content->finish();
    t->swap_content(content);
    return t;
  }

  explicit same_content(kind k)
  {
    switch(k)
    {
      case states:
        process = three_states();
        break;
      case message_lane:
        process = messages({{10, 0, 1}, {60, 1, 2}, {80, 2, 3}});
        break;
      case clip_cues: {
        auto content = std::make_unique<track_content>();
        int value = 0;
        for(int64_t date : {10, 60, 80})
        {
          auto cue = std::make_shared<clip_states>();
          const auto st = state({{value, value + 1}});
          value++;
          cue->start.add(st);
          content->add_state(ossia::time_value{date}, true, st);
          clip_settings s;
          s.length = 5_tv;
          content->add({nullptr, s, ossia::time_value{date}, false, cue});
        }
        process = track_of(std::move(content));
        break;
      }
      case clip_content: {
        auto c = clips.emplace_back(std::make_shared<clip>(1000_tv));
        graph->add_node(c->node);
        c->content()->add_time_process(messages({{10, 0, 1}, {60, 1, 2}, {80, 2, 3}}));
        auto content = std::make_unique<track_content>();
        clip_settings s;
        s.length = 1000_tv;
        content->add({c, s, 0_tv, false});
        process = track_of(std::move(content));
        break;
      }
    }
  }
  void play()
  {
    root->add_time_process(process);
    root->start();
  }
  sends run(int ticks)
  {
    while(ticks-- > 0)
      tick();
    return take();
  }
};
}

TEST_CASE("What is before a jump is treated the same whatever set it", "[seek][transport]")
{
  using enum same_content::kind;
  const auto kind = GENERATE(states, message_lane, clip_cues, clip_content);
  CAPTURE(int(kind));
  same_content f{kind};
  auto& p = *f.process;
  const sends none, all{{'a', 1}, {'b', 2}}, a{{'a', 1}}, b{{'b', 2}}, c{{'c', 3}};
  const auto sorted = [](sends s) {
    std::sort(s.begin(), s.end());
    return s;
  };
  const auto loop = [&](int64_t from, int64_t duration) {
    p.set_start_offset(ossia::time_value{from});
    p.set_loops(true);
    p.set_loop_duration(ossia::time_value{duration});
  };

  SECTION("a start in the middle")
  {
    f.play();
    SECTION("with the values")
    {
      f.seek(70, true);
      CHECK(sorted(f.run(5)) == all);
    }
    SECTION("without them")
    {
      f.seek(70, false);
      CHECK(f.run(5) == none);
    }
    CHECK(f.run(10) == c);
  }
  SECTION("a seek while it plays")
  {
    f.play();
    f.run(5);
    SECTION("with the values")
    {
      f.seek(70, true);
      CHECK(sorted(f.run(5)) == all);
      f.seek(30, true);
      CHECK(f.run(5) == a);
    }
    SECTION("without them")
    {
      f.seek(70, false);
      CHECK(f.run(5) == none);
      f.seek(30, false);
      CHECK(f.run(5) == none);
    }
    CHECK(f.run(40) == b);
  }
  SECTION("what is at the position plays")
  {
    f.play();
    f.run(5);
    f.seek(60, false);
    CHECK(f.run(5) == b);
    f.seek(60, true);
    CHECK(sorted(f.run(5)) == all);
  }
  SECTION("a seek back to the start plays from there")
  {
    f.play();
    f.run(70);
    const bool by_offset = GENERATE(true, false);
    CAPTURE(by_offset);
    f.seek(0, by_offset);
    CHECK(f.run(20) == a);
  }
  SECTION("a loop")
  {
    loop(0, 70);
    f.play();
    CHECK(sorted(f.run(70)) == all);
    CHECK(f.run(5) == none);
    CHECK(f.run(60) == all);
  }
  SECTION("a loop that starts in the middle")
  {
    loop(50, 20);
    f.play();
    CHECK(sorted(f.run(20)) == all);
    CHECK(f.run(20) == b);
    CHECK(f.run(20) == b);
    SECTION("then a seek with the values")
    {
      f.seek(45, true);
      CHECK(sorted(f.run(2)) == all);
    }
    SECTION("then a seek without them")
    {
      f.seek(45, false);
      CHECK(f.run(2) == none);
      CHECK(f.run(10) == b);
    }
  }
}

TEST_CASE("A jump to where a clip starts plays the clip from its start", "[seek][track]")
{
  score f;
  auto c = f.clips.emplace_back(std::make_shared<clip>(1000_tv));
  f.graph->add_node(c->node);
  c->content()->add_time_process(f.messages({{10, 0, 1}, {60, 1, 2}}));
  auto content = std::make_unique<track_content>();
  clip_settings s;
  s.content_start = 50_tv;
  s.length = 100_tv;
  content->add({c, s, 200_tv, false});
  content->finish();
  auto t = std::make_shared<ossia::track>();
  f.graph->add_node(t->node);
  t->swap_content(content);
  f.root->add_time_process(t);
  f.root->start();
  const auto next = [&](int ticks) {
    while(ticks-- > 0)
      f.tick();
    return f.take();
  };
  const bool by_offset = GENERATE(true, false);
  f.seek(200, by_offset);
  CHECK(next(5) == sends{{'a', 1}});
  f.seek(230, by_offset);
  auto got = next(5);
  std::sort(got.begin(), got.end());
  CHECK(got == (by_offset ? sends{{'a', 1}, {'b', 2}} : sends{}));
  f.seek(200, by_offset);
  CHECK(next(20) == sends{{'a', 1}, {'b', 2}});
}
