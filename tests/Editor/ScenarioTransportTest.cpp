#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/nodes/midi.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/token_request.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include "include_catch.hpp"

using namespace ossia;

namespace
{
//! A root interval holding a scenario:
//!   A: rigid, 0 - 313
//!   B: 313 - 576, min 0, max infinite, ends on a trigger that never holds
//!   C: 576 - 848, the same
//!   D: rigid, 848 - 1091
struct transport_fixture
{
  std::shared_ptr<time_sync> root_start = std::make_shared<time_sync>();
  std::shared_ptr<time_sync> root_end = std::make_shared<time_sync>();
  std::shared_ptr<time_interval> root;
  std::shared_ptr<scenario> sc = std::make_shared<scenario>();
  std::shared_ptr<time_event> e0, e1, e2, e3, e4;
  std::shared_ptr<time_interval> A, B, C, D;

  transport_fixture()
  {
    auto rse = add_event(*root_start);
    auto ree = add_event(*root_end);
    root = time_interval::create(
        {}, *rse, *ree, ossia::time_value{100000}, ossia::time_value{100000},
        ossia::time_value{100000});
    root->add_time_process(sc);

    e0 = add_event(*sc->get_start_time_sync());
    e1 = add_event(*new_sync(false));
    e2 = add_event(*new_sync(true));
    e3 = add_event(*new_sync(true));
    e4 = add_event(*new_sync(false));

    A = interval(*e0, *e1, 313, 313, ossia::time_value{313});
    B = interval(*e1, *e2, 263, 0, Infinite);
    C = interval(*e2, *e3, 272, 0, Infinite);
    D = interval(*e3, *e4, 243, 243, ossia::time_value{243});
  }

  static std::shared_ptr<time_event> add_event(time_sync& sync)
  {
    auto e = std::make_shared<time_event>(
        time_event::exec_callback{}, sync, expressions::make_expression_true());
    sync.insert(sync.get_time_events().end(), e);
    return e;
  }

  std::shared_ptr<time_sync> new_sync(bool trigger)
  {
    auto sync = std::make_shared<time_sync>();
    if(trigger)
      sync->set_expression(expressions::make_expression_false());
    sc->add_time_sync(sync);
    return sync;
  }

  std::shared_ptr<time_interval> interval(
      time_event& s, time_event& e, int64_t nominal, int64_t min, ossia::time_value max)
  {
    auto itv = time_interval::create(
        {}, s, e, ossia::time_value{nominal}, ossia::time_value{min}, max);
    sc->add_time_interval(itv);
    return itv;
  }

  void tick_to(int64_t date)
  {
    while(root->get_date().impl < date)
      root->tick(ossia::time_value{1}, token_request{});
  }
};

void play_from_here_twice(bool transport)
{
  transport_fixture f;

  // Play from here inside C...
  f.root->start();
  f.root->offset(ossia::time_value{700});
  f.tick_to(750);

  // ... then, without stopping, from inside A.
  if(transport)
    f.root->transport(ossia::time_value{200});
  else
    f.root->offset(ossia::time_value{200});

  CHECK(f.e2->get_status() == time_event::status::NONE);
  CHECK(f.e3->get_status() == time_event::status::NONE);
  CHECK(f.B->get_min_duration() == Zero);
  CHECK(f.B->get_max_duration() == Infinite);
  CHECK(f.C->get_max_duration() == Infinite);

  f.tick_to(320);
  REQUIRE(f.B->running());
  const auto b_date = f.B->get_date();
  f.tick_to(400);
  CHECK(f.B->get_date() > b_date);

  f.tick_to(700);
  CHECK(f.B->running());
  CHECK_FALSE(f.C->running());
}
}

TEST_CASE("transport to an earlier date while playing", "[scenario][transport]")
{
  play_from_here_twice(true);
}

TEST_CASE("offset to an earlier date while playing", "[scenario][transport]")
{
  play_from_here_twice(false);
}

TEST_CASE("transport forward again after going back", "[scenario][transport]")
{
  transport_fixture f;
  f.root->start();
  f.root->offset(ossia::time_value{200});
  f.tick_to(250);
  f.root->transport(ossia::time_value{700});

  CHECK(f.e1->get_status() == time_event::status::HAPPENED);
  CHECK(f.e2->get_status() == time_event::status::HAPPENED);
  f.tick_to(750);
  CHECK(f.C->get_date() > ossia::time_value{124});
}

TEST_CASE("an interval stopped after an offset starts again from its beginning", "[scenario][transport]")
{
  transport_fixture f;

  // Play from here inside B
  f.root->start();
  f.root->offset(ossia::time_value{400});
  f.tick_to(450);
  REQUIRE(f.B->get_date() > ossia::time_value{100});

  f.sc->request_stop_interval(*f.B);
  f.tick_to(460);
  f.sc->request_start_interval(*f.B);
  f.tick_to(470);
  CHECK(f.B->running());
  CHECK(f.B->get_date() < ossia::time_value{50});
}

namespace
{
struct midi_clip
{
  std::shared_ptr<ossia::nodes::midi> node = std::make_shared<ossia::nodes::midi>(16);
  std::shared_ptr<ossia::nodes::midi_node_process> process
      = std::make_shared<ossia::nodes::midi_node_process>(node);
  ossia::execution_state st;
  int note_ons{}, note_offs{};

  midi_clip(time_interval& itv, ossia::nodes::note_data note)
  {
    ossia::nodes::midi::note_set notes;
    notes.insert(note);
    node->set_notes(std::move(notes));
    itv.add_time_process(process);
  }

  void run()
  {
    auto& port = *node->root_outputs()[0]->target<ossia::midi_port>();
    port.messages.clear();
    for(const auto& tk : node->requested_tokens)
      static_cast<ossia::graph_node&>(*node).run(tk, ossia::exec_state_facade{&st});
    node->requested_tokens.clear();
    for(const auto& m : port.messages)
    {
      const auto status = m.get_status_code() & 0xF0;
      note_ons += status == 0x90;
      note_offs += status == 0x80;
    }
  }
};
}

TEST_CASE("a clip reached after a seek holds its first note", "[scenario][transport]")
{
  transport_fixture f;
  midi_clip b{*f.B, {ossia::time_value{0}, ossia::time_value{100}, 72, 100}};
  const int64_t to = GENERATE(100, 350);
  CAPTURE(to);

  f.root->start();
  f.tick_to(10);
  f.root->transport(ossia::time_value{to});
  while(f.root->get_date().impl < 380)
  {
    f.root->tick(ossia::time_value{10}, token_request{});
    b.run();
  }
  CHECK(b.note_ons == 1);
  CHECK(b.note_offs == 0);
}

TEST_CASE("a seek to the start while playing plays from the start", "[scenario][transport]")
{
  const bool by_offset = GENERATE(true, false);
  CAPTURE(by_offset);
  const int64_t from = GENERATE(50, 400);
  CAPTURE(from);

  transport_fixture f;
  f.root->start();
  f.tick_to(from);
  REQUIRE(f.A->running() == (from == 50));

  if(by_offset)
    f.root->offset(Zero);
  else
    f.root->transport(Zero);

  f.tick_to(20);
  CHECK(f.A->running());
  CHECK(f.A->get_date() >= ossia::time_value{19});
  CHECK_FALSE(f.B->running());

  f.tick_to(330);
  CHECK_FALSE(f.A->running());
  CHECK(f.B->running());
}

namespace
{
struct counting_process final : ossia::time_process
{
  int starts{}, stops{}, ticks{};
  void start() override { starts++; }
  void stop() override { stops++; }
  void state(const ossia::token_request&) override { ticks++; }
  void offset_impl(ossia::time_value) override { }
  void transport_impl(ossia::time_value) override { }
};

std::shared_ptr<counting_process> count_in(time_interval& itv)
{
  auto p = std::make_shared<counting_process>();
  itv.add_time_process(p);
  return p;
}

//! A scenario of one clip after the other: 0 - 100, 100 - 200
struct nested_scenario
{
  std::shared_ptr<scenario> sc = std::make_shared<scenario>();
  std::shared_ptr<time_interval> first, second;
  std::shared_ptr<counting_process> in_first, in_second;

  explicit nested_scenario(time_interval& parent)
  {
    auto e0 = transport_fixture::add_event(*sc->get_start_time_sync());
    auto s1 = std::make_shared<time_sync>();
    auto s2 = std::make_shared<time_sync>();
    sc->add_time_sync(s1);
    sc->add_time_sync(s2);
    auto e1 = transport_fixture::add_event(*s1);
    auto e2 = transport_fixture::add_event(*s2);
    const ossia::time_value d{100};
    first = time_interval::create({}, *e0, *e1, d, d, d);
    second = time_interval::create({}, *e1, *e2, d, d, d);
    sc->add_time_interval(first);
    sc->add_time_interval(second);
    in_first = count_in(*first);
    in_second = count_in(*second);
    parent.add_time_process(sc);
  }
};

}

TEST_CASE(
    "a seek to the start stops what plays, and nothing else", "[scenario][transport]")
{
  const bool by_offset = GENERATE(true, false);
  CAPTURE(by_offset);
  transport_fixture f;
  auto a = count_in(*f.A), b = count_in(*f.B), c = count_in(*f.C);
  auto seek = [&](int64_t date) {
    if(by_offset)
      f.root->offset(ossia::time_value{date});
    else
      f.root->transport(ossia::time_value{date});
  };

  f.root->start();
  f.tick_to(50);
  REQUIRE(a->starts == 1);

  seek(0);
  CHECK(a->stops == 1);
  CHECK(b->stops == 0);
  CHECK(c->stops == 0);
  f.tick_to(20);
  CHECK(a->starts == 2);

  SECTION("then into what had not played")
  {
    seek(400);
    f.tick_to(410);
    CHECK(f.B->running());
    CHECK(b->stops == 0);
    CHECK(b->ticks > 0);
  }

  SECTION("and what waits for a trigger when it plays")
  {
    f.tick_to(700);
    REQUIRE(f.B->running());
    seek(0);
    CHECK(a->stops == 2);
    CHECK(b->starts == 1);
    CHECK(b->stops == 1);
    CHECK(c->stops == 0);
    f.tick_to(320);
    CHECK(b->starts == 2);
  }

  SECTION("the end of the execution stops everything")
  {
    f.root->stop();
    CHECK(a->stops == 2);
    CHECK(b->stops == 1);
    CHECK(c->stops == 1);
  }
}

TEST_CASE(
    "a seek stops only what plays in the scenarios below", "[scenario][transport]")
{
  const bool by_offset = GENERATE(true, false);
  const int64_t to = GENERATE(0, 400);
  CAPTURE(by_offset, to);
  transport_fixture f;
  nested_scenario n{*f.A};

  f.root->start();
  f.tick_to(50);
  REQUIRE(n.in_first->starts == 1);

  if(by_offset)
    f.root->offset(ossia::time_value{to});
  else
    f.root->transport(ossia::time_value{to});
  CHECK(n.in_first->stops == 1);
  CHECK(n.in_second->stops == 0);

  if(to == 0)
  {
    f.tick_to(150);
    CHECK(n.in_first->starts == 2);
    CHECK(n.in_second->starts == 1);
  }

  const int second = n.in_second->stops;
  f.root->stop();
  CHECK(n.in_second->stops == second + 1);
}

TEST_CASE("a loop stops only what plays when it wraps", "[scenario][transport]")
{
  transport_fixture f;
  auto a = count_in(*f.A), b = count_in(*f.B);
  f.sc->set_loops(true);
  f.sc->set_loop_duration(ossia::time_value{200});
  f.root->start();
  f.tick_to(450);
  CHECK(a->starts == 3);
  CHECK(a->stops == 2);
  CHECK(b->stops == 0);
}

TEST_CASE("a seek to the start and the notes of MIDI clips", "[scenario][transport]")
{
  const bool by_offset = GENERATE(true, false);
  CAPTURE(by_offset);
  transport_fixture f;
  midi_clip a{*f.A, {ossia::time_value{10}, ossia::time_value{200}, 60, 100}};
  midi_clip b{*f.B, {ossia::time_value{0}, ossia::time_value{100}, 72, 100}};
  auto run_to = [&](int64_t date) {
    while(f.root->get_date().impl < date)
    {
      f.root->tick(ossia::time_value{10}, token_request{});
      a.run();
      b.run();
    }
  };
  auto seek = [&](int64_t date) {
    if(by_offset)
      f.root->offset(ossia::time_value{date});
    else
      f.root->transport(ossia::time_value{date});
  };

  f.root->start();
  run_to(50);
  REQUIRE(a.note_ons == 1);
  REQUIRE(a.note_offs == 0);

  const bool sought_before = GENERATE(false, true);
  CAPTURE(sought_before);
  if(sought_before)
    seek(100);

  seek(0);
  CHECK(b.node->requested_tokens.empty());
  CHECK_FALSE(b.node->mustStop);

  run_to(10);
  CHECK(a.note_offs == 1);
  run_to(100);
  CHECK(a.note_ons == 2);

  // The first note of a clip lasts as long as it is written
  run_to(380);
  CHECK(b.note_ons == 1);
  CHECK(b.note_offs == 0);
  run_to(440);
  CHECK(b.note_offs == 1);
}
