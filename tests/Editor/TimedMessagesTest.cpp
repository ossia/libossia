#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/dataflow/nodes/timed_messages.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/editor/state/message.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>

#include "include_catch.hpp"

using namespace ossia;

namespace
{
constexpr auto State = message_kind::state;
constexpr auto Event = message_kind::event;
using sends = std::vector<std::pair<char, int>>;

struct reader final : graph_node
{
  value_inlet* in = new value_inlet;
  std::vector<ossia::value> received;

  explicit reader(net::parameter_base& p)
  {
    (*in)->is_event = true;
    in->address = &p;
    m_inlets.push_back(in);
  }
  void run(const token_request&, exec_state_facade) noexcept override
  {
    for(const auto& v : (*in)->get_data())
      received.push_back(v.value);
  }
  std::string label() const noexcept override { return "reader"; }
};

std::shared_ptr<time_event> add_event(time_sync& sync)
{
  auto e = std::make_shared<time_event>(
      time_event::exec_callback{}, sync, expressions::make_expression_true());
  sync.insert(sync.get_time_events().end(), e);
  return e;
}

//! An interval ticked by `buffer`, its graph, and what each address was sent
struct fixture
{
  static constexpr int64_t buffer = 100;

  net::generic_device device{"test"};
  net::parameter_base* a = parameter("a");
  net::parameter_base* b = parameter("b");
  net::parameter_base* e = parameter("e");
  sends sent;

  execution_state st;
  std::shared_ptr<graph_interface> graph = make_graph({});

  std::shared_ptr<time_sync> start = std::make_shared<time_sync>();
  std::shared_ptr<time_sync> end = std::make_shared<time_sync>();
  std::shared_ptr<time_interval> root = time_interval::create(
      {}, *add_event(*start), *add_event(*end), ossia::time_value{1000000},
      ossia::time_value{1000000}, ossia::time_value{1000000});

  fixture()
  {
    st.register_device(&device);
    st.apply_device_changes();
  }
  ~fixture()
  {
    for(auto n : graph->get_nodes())
      for(auto in : n->root_inputs())
        st.unregister_port(*in);
    graph->clear();
    st.unregister_device(&device);
    st.apply_device_changes();
  }

  net::parameter_base* parameter(const char* name)
  {
    auto p = device.create_child(name)->create_parameter(val_type::INT);
    p->add_callback([this, c = name[0]](const ossia::value& v) {
      sent.emplace_back(c, ossia::convert<int>(v));
    });
    return p;
  }

  struct entry
  {
    int64_t date;
    int target;
    int value;
  };

  //! a and b hold their values, e is an event
  std::shared_ptr<timed_messages_process> make(std::vector<entry> entries)
  {
    std::vector<timed_message_list::event> events;
    for(auto [date, target, value] : entries)
      events.push_back({ossia::time_value{date}, uint32_t(target), value});
    auto list = std::make_unique<timed_message_list>(
        std::vector<timed_message_list::target>{
            {destination{*a}, State}, {destination{*b}, State}, {destination{*e}, Event}},
        std::move(events));
    auto n = std::make_shared<nodes::timed_messages>();
    n->swap_messages(list);
    graph->add_node(n);
    return std::make_shared<timed_messages_process>(n);
  }

  void tick(time_interval& itv, int64_t duration = buffer)
  {
    st.begin_tick();
    itv.tick(ossia::time_value{duration}, token_request{});
    graph->state(st);
    st.commit();
  }
  void tick(int64_t duration = buffer) { tick(*root, duration); }

  sends take() { return std::exchange(sent, {}); }
};
}

TEST_CASE("Messages play once, in the tick of their date", "[timed_messages]")
{
  fixture f;
  f.root->add_time_process(
      f.make({{250, 1, 5}, {0, 0, 1}, {100, 0, 2}, {250, 2, 6}, {99, 2, 9}}));
  f.root->start();

  f.tick();
  CHECK(f.take() == sends{{'a', 1}, {'e', 9}});
  f.tick();
  CHECK(f.take() == sends{{'a', 2}});
  f.tick();
  CHECK(f.take() == sends{{'b', 5}, {'e', 6}});
  f.tick();
  CHECK(f.take() == sends{});
}

TEST_CASE(
    "A message reaches an inlet in the same tick as the one of a state",
    "[timed_messages]")
{
  fixture f;
  auto from_messages = std::make_shared<reader>(*f.a);
  auto from_state = std::make_shared<reader>(*f.b);
  for(auto& r : {from_messages, from_state})
  {
    f.graph->add_node(r);
    f.st.register_port(*r->in);
  }

  auto state = std::make_shared<nodes::state_writer>();
  state->data.add(message{destination{*f.b}, 7});
  f.graph->add_node(state);

  f.root->add_time_process(f.make({{150, 0, 7}}));
  f.root->start();

  for(int t = 0; t < 4; t++)
  {
    INFO("tick " << t);
    f.st.begin_tick();
    f.root->tick(ossia::time_value{f.buffer}, token_request{});
    if(t == 1)
      state->request(token_request{});
    from_messages->request(token_request{});
    from_state->request(token_request{});
    f.graph->state(f.st);
    f.st.commit();
    CHECK(from_messages->received.size() == (t >= 1 ? 1 : 0));
    CHECK(from_messages->received == from_state->received);
  }
}

TEST_CASE(
    "With an offset, the latest value of each state is sent once, and no event",
    "[timed_messages]")
{
  const std::vector<fixture::entry> content{
      {10, 0, 1},  {20, 1, 2},  {30, 2, 3},  {310, 0, 4},
      {320, 2, 5}, {500, 0, 6}, {550, 2, 7}, {900, 1, 8}};
  for(bool transport : {false, true})
  {
    INFO("transport " << transport);
    fixture f;
    f.root->add_time_process(f.make(content));
    f.root->start();
    f.tick();
    f.take();
    const auto seek = [&](int64_t date) {
      transport ? f.root->transport(ossia::time_value{date})
                : f.root->offset(ossia::time_value{date});
    };

    seek(400);
    CHECK(f.take() == sends{});
    f.tick();
    CHECK(f.take() == (transport ? sends{} : sends{{'b', 2}, {'a', 4}}));
    f.tick();
    CHECK(f.take() == sends{{'a', 6}, {'e', 7}});

    // Onto a change: the value before it is not sent
    seek(500);
    f.tick();
    CHECK(
        f.take()
        == (transport ? sends{{'a', 6}, {'e', 7}} : sends{{'b', 2}, {'a', 6}, {'e', 7}}));

    // Before anything
    seek(0);
    f.tick();
    CHECK(f.take() == sends{{'a', 1}, {'b', 2}, {'e', 3}});

    // Two seeks before a tick count as one
    seek(700);
    seek(600);
    f.tick();
    CHECK(f.take() == (transport ? sends{} : sends{{'b', 2}, {'a', 6}}));
  }
}

TEST_CASE(
    "The value set before the window is sent when it starts, not when it loops",
    "[timed_messages]")
{
  fixture f;
  auto p = f.make({{10, 0, 1}, {20, 2, 2}, {520, 1, 3}, {550, 2, 4}, {590, 0, 5}});
  p->set_start_offset(ossia::time_value{500});
  SECTION("Trimmed")
  {
    f.root->add_time_process(p);
    f.root->start();
    f.tick();
    CHECK(f.take() == sends{{'a', 1}, {'b', 3}, {'e', 4}, {'a', 5}});
    f.tick();
    CHECK(f.take() == sends{});
  }
  SECTION("Looped, wrapping inside a tick")
  {
    p->set_loops(true);
    p->set_loop_duration(ossia::time_value{150});
    f.root->add_time_process(p);
    f.root->start();
    f.tick();
    CHECK(f.take() == sends{{'a', 1}, {'b', 3}, {'e', 4}, {'a', 5}});
    f.tick();
    CHECK(f.take() == sends{{'b', 3}});
    f.tick();
    CHECK(f.take() == sends{{'e', 4}, {'a', 5}});
    f.tick();
    CHECK(f.take() == sends{{'b', 3}, {'e', 4}, {'a', 5}});
  }
  SECTION("Seeking in a later pass")
  {
    p->set_loops(true);
    p->set_loop_duration(ossia::time_value{150});
    f.root->add_time_process(p);
    f.root->start();
    f.root->offset(ossia::time_value{360});
    f.tick(20);
    CHECK(f.take() == sends{{'a', 5}, {'b', 3}});
  }
}

TEST_CASE("What an earlier pass of a loop left is sent after a seek", "[timed_messages]")
{
  fixture f;
  auto p = f.make({{50, 1, 1}, {250, 1, 2}, {300, 0, 7}, {320, 2, 9}, {450, 0, 8}});
  p->set_loops(true);
  p->set_loop_duration(ossia::time_value{400});
  f.root->add_time_process(p);
  f.root->start();

  SECTION("As linear playback holds it")
  {
    for(int i = 0; i < 5; i++)
      f.tick();
    CHECK(f.a->value() == ossia::value{7});
    CHECK(f.b->value() == ossia::value{1});
    f.take();
    f.root->offset(ossia::time_value{500});
    f.tick();
    CHECK(f.take() == sends{{'a', 7}, {'b', 1}});
    f.tick();
    CHECK(f.take() == sends{{'b', 2}});
  }
  SECTION("Not in the first pass")
  {
    f.root->offset(ossia::time_value{100});
    f.tick();
    CHECK(f.take() == sends{{'b', 1}});
  }
  SECTION("At the start of a pass, and not at each one after it")
  {
    f.root->offset(ossia::time_value{800});
    f.tick(50);
    CHECK(f.take() == sends{{'b', 2}, {'a', 7}});
    for(int i = 0; i < 3; i++)
      f.tick();
    f.take();
    f.tick(110);
    CHECK(f.take() == sends{{'b', 1}});
  }
  SECTION("Across the end of the pass")
  {
    f.root->offset(ossia::time_value{690});
    f.tick(110);
    CHECK(f.take() == sends{{'a', 7}, {'b', 2}, {'a', 7}, {'e', 9}});
    f.root->offset(ossia::time_value{610});
    f.tick(300);
    CHECK(f.take() == sends{{'a', 7}, {'b', 1}, {'b', 2}, {'a', 7}, {'e', 9}, {'b', 1}});
  }
  SECTION("When it is heard again")
  {
    const bool bypass = GENERATE(false, true);
    const auto silence = [&](bool b) { bypass ? p->bypass(b) : p->mute(b); };
    silence(true);
    f.root->offset(ossia::time_value{500});
    f.tick();
    CHECK(f.take() == sends{});
    silence(false);
    f.tick(20);
    CHECK(f.take() == sends{{'a', 7}, {'b', 1}});
  }
}

TEST_CASE("Playing backwards gives back the values before", "[timed_messages]")
{
  fixture f;
  f.root->add_time_process(
      f.make({{10, 0, 1}, {110, 0, 2}, {120, 2, 3}, {130, 0, 4}, {140, 1, 5}}));
  f.root->start();
  f.tick();
  f.tick();
  f.take();
  f.root->set_speed(-1.);
  f.tick();
  CHECK(f.take() == sends{{'e', 3}, {'a', 1}});
}

TEST_CASE("Unmuting or ending a bypass sends what the states hold", "[timed_messages]")
{
  for(bool bypass : {false, true})
  {
    INFO("bypass " << bypass);
    fixture f;
    auto p = f.make({{10, 0, 1}, {110, 0, 2}, {120, 2, 3}});
    const auto silence = [&](bool b) { bypass ? p->bypass(b) : p->mute(b); };
    f.root->add_time_process(p);
    f.root->start();
    f.tick();
    f.take();
    silence(true);
    f.tick();
    CHECK(f.take() == sends{});
    silence(false);
    f.tick();
    CHECK(f.take() == sends{{'a', 2}});
  }
}

TEST_CASE(
    "An offset past an interval sends what its messages left",
    "[timed_messages]")
{
  for(bool transport : {false, true})
  {
    INFO("transport " << transport);
    fixture f;
    auto sc = std::make_shared<scenario>();
    f.root->add_time_process(sc);
    std::vector<std::shared_ptr<time_event>> events{
        add_event(*sc->get_start_time_sync())};
    std::vector<std::shared_ptr<time_interval>> intervals;
    for(int i = 0; i < 2; i++)
    {
      auto sync = std::make_shared<time_sync>();
      sc->add_time_sync(sync);
      events.push_back(add_event(*sync));
      intervals.push_back(
          time_interval::create(
              {}, *events[i], *events[i + 1], ossia::time_value{300},
              ossia::time_value{300}, ossia::time_value{300}));
      sc->add_time_interval(intervals.back());
    }
    // The message at 350 is after the end of its interval
    intervals[0]->add_time_process(
        f.make({{10, 0, 1}, {20, 1, 2}, {30, 2, 3}, {200, 0, 4}, {350, 1, 5}}));
    intervals[1]->add_time_process(f.make({{50, 0, 6}, {150, 0, 7}}));

    f.root->start();
    f.tick(1);
    f.take();
    transport ? f.root->transport(ossia::time_value{400})
              : f.root->offset(ossia::time_value{400});
    // The later one of a is in the interval that plays
    CHECK(f.take() == (transport ? sends{} : sends{{'b', 2}}));
    f.tick(10);
    CHECK(f.take() == (transport ? sends{} : sends{{'a', 6}}));
  }
}

TEST_CASE(
    "In one buffer, what continues sends nothing twice and a jump sends it once",
    "[timed_messages]")
{
  fixture f;
  auto p = f.make({{10, 0, 1}, {50, 0, 2}, {50, 2, 3}, {120, 1, 4}, {250, 2, 5}});
  f.root->add_time_process(p);
  f.root->start();
  const auto in_one_buffer = [&](auto&& calls) {
    f.st.begin_tick();
    calls();
    f.graph->state(f.st);
    f.st.commit();
    return f.take();
  };

  // Stopped and started where it was, on the date of messages.
  CHECK(in_one_buffer([&] {
    f.root->tick(ossia::time_value{50}, token_request{});
    p->stop();
    p->start();
    f.root->tick(ossia::time_value{50}, token_request{});
  }) == sends{{'a', 1}, {'a', 2}, {'e', 3}});

  // The same between two buffers: it is a start, that sends what holds.
  p->stop();
  p->start();
  CHECK(in_one_buffer([&] {
    f.root->tick(ossia::time_value{10}, token_request{});
  }) == sends{{'a', 2}});

  // Two jumps in the buffer, each one followed by some time.
  CHECK(in_one_buffer([&] {
    f.root->tick(ossia::time_value{5}, token_request{});
    f.root->offset(ossia::time_value{200});
    f.root->tick(ossia::time_value{10}, token_request{});
    f.root->tick(ossia::time_value{10}, token_request{});
    f.root->offset(ossia::time_value{20});
    f.root->tick(ossia::time_value{10}, token_request{});
  }) == sends{{'a', 2}, {'b', 4}, {'a', 1}});
}

TEST_CASE(
    "In one buffer, a control gets what holds once for a jump and not when it continues",
    "[timed_messages]")
{
  struct control final : graph_node
  {
    value_inlet* in = new value_inlet;
    control() { m_inlets.push_back(in); }
    void run(const token_request&, exec_state_facade) noexcept override { }
    std::string label() const noexcept override { return "control"; }
  };
  net::generic_device device{"test"};
  auto& p0 = *device.create_child("p")->create_parameter(val_type::INT);
  const auto node = std::make_shared<control>();
  const auto state = std::make_shared<execution_state>();
  auto list = std::make_unique<timed_message_list>(
      std::vector<timed_message_list::target>{
          {.destination = destination{p0},
           .kind = State,
           .inlet = {node, node->in, nullptr}}},
      std::vector<timed_message_list::event>{
          {ossia::time_value{10}, 0, 1}, {ossia::time_value{50}, 0, 2}},
      state);
  auto messages = std::make_shared<nodes::timed_messages>();
  messages->swap_messages(list);
  timed_messages_process p{messages};

  const auto play = [&](int64_t from, int64_t to, int start) {
    token_request tk;
    tk.prev_date = ossia::time_value{from};
    tk.date = ossia::time_value{to};
    tk.start_sample = start;
    tk.length_sample = int(to - from);
    p.state_impl(tk);
  };
  const auto received = [&] {
    std::vector<int> res;
    for(const auto& v : (*node->in)->get_data())
      res.push_back(ossia::convert<int>(v.value));
    return res;
  };
  p.start();
  play(20, 30, 0);
  CHECK(received() == std::vector{1});
  p.start();
  play(30, 40, 10);
  CHECK(received() == std::vector{1});
  p.start();
  play(60, 70, 20);
  CHECK(received() == std::vector{1, 2});
}

TEST_CASE("A part of a vector is merged with the others", "[timed_messages]")
{
  net::generic_device device{"test"};
  auto v = device.create_child("v")->create_parameter(val_type::VEC3F);
  v->push_value(vec3f{1.f, 2.f, 3.f});

  timed_message_list list{
      {{destination{*v, destination_index{1}}, State}},
      {{ossia::time_value{0}, 0, 5.f},
       {ossia::time_value{10}, 0, 6.f},
       {ossia::time_value{10}, 3, 9.f}}};
  CHECK(list.size() == 2);
  list.play(0_tv, 5_tv);
  CHECK(v->value() == ossia::value{vec3f{1.f, 5.f, 3.f}});
  list.play(5_tv, 11_tv);
  CHECK(v->value() == ossia::value{vec3f{1.f, 6.f, 3.f}});
}

TEST_CASE("An impulse is never sent again by a seek", "[timed_messages]")
{
  for(bool transport : {false, true})
  {
    INFO("transport " << transport);
    fixture f;
    auto bang = f.device.create_child("i")->create_parameter(val_type::IMPULSE);
    bang->add_callback([&](const ossia::value&) { f.sent.emplace_back('i', 0); });
    auto list = std::make_unique<timed_message_list>(
        std::vector<timed_message_list::target>{
            {destination{*bang}, State}, {destination{*f.a}, State}},
        std::vector<timed_message_list::event>{
            {ossia::time_value{50}, 0, impulse{}},
            {ossia::time_value{50}, 1, 1},
            {ossia::time_value{450}, 0, impulse{}}});
    CHECK(!list->last_before(0, ossia::time_value{1000}));
    auto n = std::make_shared<nodes::timed_messages>();
    n->swap_messages(list);
    f.graph->add_node(n);
    f.root->add_time_process(std::make_shared<timed_messages_process>(n));
    f.root->start();
    const auto seek = [&](int64_t date) {
      transport ? f.root->transport(ossia::time_value{date})
                : f.root->offset(ossia::time_value{date});
    };

    const sends held = transport ? sends{} : sends{{'a', 1}};
    seek(200);
    f.tick();
    CHECK(f.take() == held);
    f.tick(200);
    CHECK(f.take() == sends{{'i', 0}});
    seek(800);
    f.tick();
    CHECK(f.take() == held);
    seek(0);
    f.tick();
    CHECK(f.take() == sends{{'i', 0}, {'a', 1}});
  }
}

TEST_CASE("Targets that are unmuted start with what they hold", "[timed_messages]")
{
  fixture f;
  const auto list = [&](message_kind kind, bool unmuted) {
    return std::make_unique<timed_message_list>(
        std::vector<timed_message_list::target>{
            {.destination = destination{*f.a}, .kind = kind, .unmuted = unmuted},
            {.destination = destination{*f.b}, .kind = State}},
        std::vector<timed_message_list::event>{
            {ossia::time_value{10}, 0, 1},
            {ossia::time_value{20}, 1, 2},
            {ossia::time_value{250}, 0, 3},
            {ossia::time_value{800}, 0, 4}});
  };
  auto process = f.make({});
  auto& node = static_cast<nodes::timed_messages&>(*process->node);
  f.root->add_time_process(process);
  f.root->start();
  f.tick(150);
  CHECK(f.take().empty());

  const auto swap = [&](message_kind kind, bool unmuted) {
    auto l = list(kind, unmuted);
    node.swap_messages(l);
  };

  SECTION("once, and not the others")
  {
    swap(State, true);
    f.tick(50);
    CHECK(f.take() == sends{{'a', 1}});
    f.tick(100);
    CHECK(f.take() == sends{{'a', 3}});
  }
  SECTION("not one that does not hold")
  {
    swap(Event, true);
    f.tick(50);
    CHECK(f.take().empty());
  }
  SECTION("not when it was heard before")
  {
    swap(State, false);
    f.tick(50);
    CHECK(f.take().empty());
  }
  SECTION("not twice with a seek")
  {
    swap(State, true);
    f.root->offset(ossia::time_value{300});
    f.tick(50);
    CHECK(f.take() == sends{{'b', 2}, {'a', 3}});
    f.tick(50);
    CHECK(f.take().empty());
  }
  SECTION("in a later pass of a loop, what the previous one left")
  {
    process->set_loops(true);
    process->set_loop_duration(ossia::time_value{300});
    f.tick(155);
    f.take();
    swap(State, true);
    f.tick(2);
    CHECK(f.take() == sends{{'a', 3}});
  }
}
