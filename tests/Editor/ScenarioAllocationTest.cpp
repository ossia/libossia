// What the launches of a scene do in the tick: nothing of it may allocate, as
// the tick runs on the audio thread.

#include <ossia/detail/config.hpp>

#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/token_request.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include "include_catch.hpp"

#include <cstdlib>
#include <new>
#include <vector>

namespace
{
thread_local int allocations = 0;
}

void* operator new(std::size_t n)
{
  allocations++;
  if(void* p = std::malloc(n > 0 ? n : 1))
    return p;
  throw std::bad_alloc{};
}
void operator delete(void* p) noexcept
{
  std::free(p);
}
void operator delete(void* p, std::size_t) noexcept
{
  std::free(p);
}

using namespace ossia;

namespace
{
struct looping_content final : time_process
{
  void state(const token_request&) override { }
  void offset_impl(ossia::time_value) override { }
  void transport_impl(ossia::time_value) override { }
};

struct scene
{
  std::shared_ptr<scenario> sc = std::make_shared<scenario>();
  std::vector<std::shared_ptr<time_interval>> clips;

  static std::shared_ptr<time_event> add_event(time_sync& sync)
  {
    auto e = std::make_shared<time_event>(
        time_event::exec_callback{}, sync, expressions::make_expression_true());
    sync.insert(sync.get_time_events().end(), e);
    return e;
  }

  explicit scene(int count)
  {
    for(int i = 0; i < count; i++)
    {
      auto start = std::make_shared<time_sync>();
      auto end = std::make_shared<time_sync>();
      start->set_start(true);
      start->set_expression(expressions::make_expression_false());
      sc->add_time_sync(start);
      sc->add_time_sync(end);
      const ossia::time_value d{100000};
      clips.push_back(
          time_interval::create({}, *add_event(*start), *add_event(*end), d, d, d));
      sc->add_time_interval(clips.back());
    }
  }

  void tick(int64_t from, int64_t to, double speed = 1.)
  {
    sc->node->requested_tokens.clear();
    token_request tk{
        ossia::time_value{from}, ossia::time_value{to}, ossia::time_value{1000000}, 0_tv, speed,
        time_signature{4, 4}, 120.};
    // A quarter of 1000 flicks
    tk.musical_start_position = from / 1000.;
    tk.musical_end_position = to / 1000.;
    sc->state(tk);
  }

  template <typename F>
  static int allocated_by(F f)
  {
    const int before = allocations;
    f();
    return allocations - before;
  }
};

//! The constructor of a sync allocates, inside of the library. A library that
//! does not take the operator new of the program is not counted, and no check
//! here proves anything: a DLL has its own.
void require_counted_library()
{
#if defined(OSSIA_NO_SMALLVECTOR)
  SKIP("ossia::small_vector is a std::vector here, whose storage is on the heap");
#endif
  const int counted = scene::allocated_by([] { time_sync sync; });
#if !defined(__linux__)
  if(counted == 0)
    SKIP("the allocations of the library are not counted");
#endif
  REQUIRE(counted > 0);
}
}

TEST_CASE("adding clips and their syncs while playing does not allocate", "[scenario][launch]")
{
  require_counted_library();
  const int count = GENERATE(0, 40, 64, 200);
  constexpr int added = 32;
  CAPTURE(count);
  scene s{count};
  std::vector<std::shared_ptr<time_sync>> syncs;
  std::vector<std::shared_ptr<time_interval>> clips;
  for(int i = 0; i < added; i++)
  {
    auto start = syncs.emplace_back(std::make_shared<time_sync>());
    start->set_start(true);
    start->set_expression(expressions::make_expression_false());
    auto end = syncs.emplace_back(std::make_shared<time_sync>());
    const ossia::time_value d{100000};
    clips.push_back(
        time_interval::create({}, *s.add_event(*start), *s.add_event(*end), d, d, d));
  }
  // One in a scenario that plays may not have started yet
  const bool started = GENERATE(false, true);
  CAPTURE(started);
  if(started)
  {
    s.sc->start();
    s.tick(0, 300);
  }

  CHECK(s.allocated_by([&] {
    for(auto& c : clips)
      s.sc->add_time_interval(c);
    for(auto& sync : syncs)
      s.sc->add_time_sync(sync);
  }) == 0);

  if(!started)
  {
    s.sc->start();
    s.tick(0, 300);
  }

  // There is room for a launch of all of them
  s.clips.insert(s.clips.end(), clips.begin(), clips.end());
  for(auto& c : s.clips)
    s.sc->request_start_interval(*c);
  CHECK(s.allocated_by([&] { s.tick(300, 600); }) == 0);
  for(auto& c : s.clips)
    REQUIRE(c->running());
  s.sc->stop();
}

TEST_CASE("launching a whole scene does not allocate", "[scenario][launch]")
{
  require_counted_library();
  const bool recording = GENERATE(false, true);
  INFO((recording ? "recording events" : "not recording events"));
  scene s{200};
  s.sc->set_record_events(recording, 100);
  s.sc->start();
  s.tick(0, 300);
  s.tick(300, 600);

  CHECK(s.allocated_by([&] {
    for(auto& c : s.clips)
      s.sc->request_start_interval_at(*c, ossia::time_value{700});
  }) == 0);
  CHECK(s.allocated_by([&] { s.tick(600, 900); }) == 0);
  for(auto& c : s.clips)
    REQUIRE(c->running());

  CHECK(s.allocated_by([&] {
    for(auto& c : s.clips)
      s.sc->request_stop_interval(*c, 0., interval_stop_mode::finish);
  }) == 0);
  CHECK(s.allocated_by([&] { s.tick(900, 1200); }) == 0);
  for(auto& c : s.clips)
    REQUIRE_FALSE(c->running());
  s.sc->stop();
}

TEST_CASE("a quantized trigger with many clips does not allocate", "[scenario][launch]")
{
  require_counted_library();
  const bool exclusive_group = GENERATE(false, true);
  INFO((exclusive_group ? "in one group" : "in no group"));
  scene s{0};
  s.sc->set_execution_mode(scenario_execution_mode::exclusive_groups);
  auto start = std::make_shared<time_sync>();
  start->set_start(true);
  start->set_expression(expressions::make_expression_false());
  start->set_sync_rate(4.);
  s.sc->add_time_sync(start);
  for(int i = 0; i < 40; i++)
  {
    auto end = std::make_shared<time_sync>();
    s.sc->add_time_sync(end);
    const ossia::time_value d{100000};
    s.clips.push_back(time_interval::create(
        {}, *s.add_event(*start), *s.add_event(*end), d, d, d));
    s.clips.back()->exclusive_group = exclusive_group ? 1 : -1;
    s.sc->add_time_interval(s.clips.back());
  }
  s.sc->start();
  s.tick(0, 300);
  s.tick(300, 600);

  start->start_trigger_request();
  CHECK(s.allocated_by([&] { s.tick(600, 900); }) == 0);
  REQUIRE_FALSE(s.clips[0]->running());
  CHECK(s.allocated_by([&] { s.tick(900, 1200); }) == 0);
  int running = 0;
  for(auto& c : s.clips)
    running += c->running();
  CHECK(running == (exclusive_group ? 1 : 40));

  // Again: it stops what plays
  start->start_trigger_request();
  CHECK(s.allocated_by([&] { s.tick(1200, 2100); }) == 0);
  for(auto& c : s.clips)
    CHECK_FALSE(c->running());
  s.sc->stop();
}

TEST_CASE("stopping a clip does not allocate", "[scenario][launch]")
{
  require_counted_library();
  const auto mode = GENERATE(
      interval_stop_mode::stop, interval_stop_mode::finish,
      interval_stop_mode::loop_end);
  const bool dated = GENERATE(false, true);
  const auto fade = GENERATE(0_tv, 400_tv);
  CAPTURE(int(mode), dated, fade.impl);
  scene s{1};
  auto& clip = *s.clips[0];
  // A loop which ends long before the clip does
  auto content = std::make_shared<looping_content>();
  content->set_loops(true);
  content->set_loop_duration(1000_tv);
  clip.add_time_process(content);
  s.sc->start();
  s.tick(0, 300);
  s.sc->request_start_interval_at(clip, 300_tv);
  s.tick(300, 600);
  REQUIRE(clip.running());

  CHECK(s.allocated_by([&] {
    if(dated)
      s.sc->request_stop_interval_at(clip, 700_tv, mode);
    else
      s.sc->request_stop_interval(clip, 0., mode);
    s.sc->set_request_fade(clip, fade);
  }) == 0);
  for(int64_t date : {600, 900, 1200, 1500})
    CHECK(s.allocated_by([&] { s.tick(date, date + 300); }) == 0);
  CHECK_FALSE(clip.running());
  s.sc->stop();
}

TEST_CASE("playing backwards does not allocate", "[scenario][launch]")
{
  require_counted_library();
  scene s{0};
  auto* from = s.sc->get_start_time_sync().get();
  for(int i = 0; i < 8; i++)
  {
    auto end = std::make_shared<time_sync>();
    s.sc->add_time_sync(end);
    const ossia::time_value d{1000};
    s.clips.push_back(time_interval::create(
        {}, *s.add_event(*from), *s.add_event(*end), d, d, d));
    s.sc->add_time_interval(s.clips.back());
    from = end.get();
  }
  s.sc->start();
  for(int64_t date = 0; date < 7500; date += 300)
    s.tick(date, date + 300);
  REQUIRE(s.clips[7]->running());
  for(int64_t date = 7500; date > 600; date -= 300)
  {
    CAPTURE(date);
    CHECK(s.allocated_by([&] { s.tick(date, date - 300, -1.); }) == 0);
  }
  CHECK(s.clips[0]->running());
  s.sc->stop();
}

TEST_CASE("a launch in an exclusive scenario does not allocate", "[scenario][launch]")
{
  require_counted_library();
  scene s{20};
  s.sc->set_execution_mode(scenario_execution_mode::exclusive);
  s.sc->start();
  s.tick(0, 300);
  for(int i = 0; i < 2; i++)
  {
    s.sc->request_start_interval(*s.clips[i], 0.);
    CHECK(s.allocated_by([&] { s.tick(300 + 300 * i, 600 + 300 * i); }) == 0);
    REQUIRE(s.clips[i]->running());
  }
  CHECK_FALSE(s.clips[0]->running());
  s.sc->stop();
}

TEST_CASE("a launch after one of many clips does not allocate", "[scenario][launch]")
{
  require_counted_library();
  scene s{2};
  s.sc->set_execution_mode(scenario_execution_mode::exclusive);
  // As the first clip, all from its start: they play together
  auto& first = s.clips[0]->get_start_event().get_time_sync();
  constexpr int count = 129;
  while(s.clips.size() <= count)
  {
    auto end = std::make_shared<time_sync>();
    s.sc->add_time_sync(end);
    const ossia::time_value d{100000};
    s.clips.push_back(
        time_interval::create({}, *s.add_event(first), *s.add_event(*end), d, d, d));
    s.sc->add_time_interval(s.clips.back());
  }
  s.sc->start();
  s.tick(0, 300);
  auto& follower = *s.clips[1];
  for(auto& c : s.clips)
    if(c.get() != &follower)
      s.sc->request_start_interval_at(
          *c, ossia::time_value{400}, ossia::time_value{c == s.clips[0] ? 99900 : 0});
  s.sc->request_start_interval_after(follower, *s.clips[0]);
  CHECK(s.allocated_by([&] { s.tick(300, 600); }) == 0);
  CHECK(follower.running());
  s.sc->stop();
}

TEST_CASE("many quantized triggers do not allocate", "[scenario][launch]")
{
  require_counted_library();
  scene s{0};
  // Past already when they are triggered, or reached in the tick
  const auto min = GENERATE(0_tv, 950_tv);
  CAPTURE(min.impl);
  std::vector<std::shared_ptr<time_sync>> ends;
  for(int i = 0; i < 40; i++)
  {
    auto end = ends.emplace_back(std::make_shared<time_sync>());
    end->set_expression(expressions::make_expression_false());
    end->set_sync_rate(4.);
    end->set_trigger_latched(true);
    s.sc->add_time_sync(end);
    s.clips.push_back(time_interval::create(
        {}, *s.add_event(*s.sc->get_start_time_sync()), *s.add_event(*end),
        ossia::time_value{100000}, min, Infinite));
    s.sc->add_time_interval(s.clips.back());
  }
  s.sc->start();
  s.tick(0, 300);
  s.tick(300, 600);
  for(auto& end : ends)
    end->start_trigger_request();
  for(int64_t date : {600, 900, 1200, 1500, 1800})
  {
    CAPTURE(date);
    CHECK(s.allocated_by([&] { s.tick(date, date + 300); }) == 0);
  }
  for(auto& c : s.clips)
    CHECK_FALSE(c->running());
  s.sc->stop();
}

TEST_CASE("a forward loop to the start of a scene does not allocate", "[scenario][launch]")
{
  require_counted_library();
  scene s{20};
  s.sc->set_loops(true);
  s.sc->set_loop_duration(1000_tv);
  s.sc->start();
  s.tick(0, 300);
  for(int64_t date = 300; date < 3000; date += 300)
  {
    CAPTURE(date);
    CHECK(s.allocated_by([&] { s.tick(date, date + 300); }) == 0);
  }
  s.sc->stop();
}

TEST_CASE("a tick played in parts does not allocate", "[scenario][launch]")
{
  require_counted_library();
  scene s{100};
  s.sc->start();
  s.tick(0, 300);
  for(std::size_t i = 0; i < s.clips.size(); i++)
    s.sc->request_start_interval_at(
        *s.clips[i], ossia::time_value{300}, ossia::time_value{i % 2 ? 99900 : 0});
  // Requests after the end of half of the clips
  for(std::size_t i = 0; i < s.clips.size(); i += 2)
  {
    s.sc->request_stop_interval_at(*s.clips[i], ossia::time_value{int64_t(420 + i)});
    s.sc->set_request_fade(*s.clips[i], ossia::time_value{30});
  }
  CHECK(s.allocated_by([&] { s.tick(300, 600); }) == 0);
  for(auto& c : s.clips)
    CHECK_FALSE(c->running());
  s.sc->stop();
}
