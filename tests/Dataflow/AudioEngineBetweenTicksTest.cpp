// A change run between two ticks runs on the audio thread, without the audio
// missing a tick, and runs directly when the engine does not call back.

#include <ossia/detail/config.hpp>

#include <ossia/audio/audio_parameter.hpp>
#include <ossia/audio/audio_protocol.hpp>
#include <ossia/audio/dummy_protocol.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/generic/generic_device.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <type_traits>

namespace
{
bool wait_for(std::atomic_int& ticks, int n)
{
  const int start = ticks;
  for(int i = 0; i < 500 && ticks < start + n; i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  return ticks - start >= n;
}

//! Its callbacks are those of the test.
struct manual_engine final : ossia::audio_engine
{
  bool dead{};
  bool running() const override { return true; }
  bool failed() const noexcept override { return dead; }

  //! Whether the tick ran.
  bool callback()
  {
    tick_start();
    if(tick_skipped())
    {
      tick_clear();
      return false;
    }
    const ossia::audio_tick_state st{};
    audio_tick(st);
    tick_end();
    return true;
  }
};
}

TEST_CASE("A change runs between two ticks of a running engine", "[audio][engine]")
{
  ossia::dummy_engine engine{48000, 64, 0, 2};
  std::atomic_int ticks{};
  std::atomic_bool in_tick{};
  std::atomic_bool overlapped{};
  engine.set_tick([&](const ossia::audio_tick_state&) {
    in_tick = true;
    ticks++;
    std::this_thread::sleep_for(std::chrono::microseconds(500));
    in_tick = false;
  });
  REQUIRE(wait_for(ticks, 3));

  for(int i = 0; i < 20; i++)
  {
    int runs = 0;
    std::thread::id ran_on;
    engine.run_between_ticks([&] {
      overlapped = overlapped || in_tick;
      ran_on = std::this_thread::get_id();
      runs++;
    });
    CHECK(runs == 1);
    CHECK(ran_on != std::this_thread::get_id());
  }
  CHECK(!overlapped);

  // The ticks kept coming meanwhile.
  CHECK(wait_for(ticks, 3));
  engine.stop();
}

TEST_CASE("A change runs directly when the engine does not run", "[audio][engine]")
{
  ossia::dummy_engine engine{48000, 64, 0, 2};
  engine.stop();
  bool ran = false;
  engine.run_between_ticks([&] { ran = true; });
  CHECK(ran);
}

TEST_CASE("A change waits for the end of a tick that lasts", "[audio][engine]")
{
  ossia::dummy_engine engine{48000, 64, 0, 2};
  std::atomic_bool in_tick{};
  std::atomic_bool slow{true};
  engine.set_tick([&](const ossia::audio_tick_state&) {
    if(!slow)
      return;
    in_tick = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    slow = false;
    in_tick = false;
  });
  while(!in_tick && slow)
    std::this_thread::yield();

  int runs = 0;
  bool overlapped = false;
  engine.run_between_ticks([&] {
    runs++;
    overlapped = in_tick;
  });
  CHECK(runs == 1);
  CHECK(!overlapped);
  engine.stop();
}

TEST_CASE("A callback that comes during a change does not run its tick", "[audio][engine]")
{
  manual_engine engine;
  CHECK(engine.callback());

  int runs = 0;
  bool ticked = true;
  engine.run_between_ticks([&] {
    runs++;
    ticked = engine.callback();
  });
  CHECK(runs == 1);
  CHECK(!ticked);
  CHECK(engine.callback());
}

TEST_CASE("A bus that the graph reads is removed between two ticks", "[audio][engine]")
{
  constexpr int frames = 16;
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev{
      [&] {
    auto p = std::make_unique<ossia::audio_protocol>();
    proto = p.get();
    return p;
  }(),
      "audio"};
  proto->set_max_frames(frames);
  proto->setup_tree(0, 1);
  proto->defer_port_changes(true);
  auto& node = ossia::net::create_node(dev.get_root_node(), "/bus");
  node.set_parameter(std::make_unique<ossia::virtual_audio_parameter>(1, node));
  auto& bus = static_cast<ossia::virtual_audio_parameter&>(*node.get_parameter());
  auto ports = proto->current_ports();
  proto->swap_ports(ports);

  ossia::execution_state st;
  st.register_device(&dev);
  st.apply_device_changes();
  st.bufferSize = frames;
  auto graph = ossia::make_graph({});
  auto reader = std::make_shared<ossia::nodes::forward_node>();
  reader->audio_in.address = &bus;
  graph->add_node(reader);

  ossia::audio_port sent;
  sent.set_channels(1);
  sent.channel(0).assign(frames, 0.5);

  std::array<float, frames> card{};
  float* outputs[]{card.data()};
  manual_engine engine;
  int ticks = 0;
  bool there = true;
  double read{};
  engine.audio_tick = [&](const ossia::audio_tick_state&) {
    ticks++;
    proto->setup_buffers({.outputs = outputs, .n_out = 1, .frames = frames});
    if(there)
      bus.push_value(sent);
    st.begin_tick();
    reader->request(
        ossia::simple_token_request{ossia::time_value{0}, ossia::time_value{frames}});
    graph->state(st);
    const auto& out = reader->audio_out.data;
    read = out.channels() > 0 && !out.channel(0).empty() ? out.channel(0)[0] : 0.;
    st.commit();
  };

  CHECK(engine.callback());
  CHECK(read == 0.5);

  proto->unregister_parameter(bus);
  ports = proto->current_ports();
  std::atomic_int runs{};
  std::thread interface{[&] {
    engine.run_between_ticks([&] {
      proto->swap_ports(ports);
      reader->audio_in.address = {};
      graph->mark_dirty();
      there = false;
      runs++;
    });
  }};
  while(runs == 0)
    CHECK(engine.callback());
  interface.join();
  CHECK(runs == 1);
  CHECK(dev.get_root_node().remove_child("bus"));

  CHECK(engine.callback());
  CHECK(read == 0.);
}

TEST_CASE("A longer buffer has nothing of those before", "[audio][bus]")
{
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev{
      [&] {
    auto p = std::make_unique<ossia::audio_protocol>();
    proto = p.get();
    return p;
  }(),
      "audio"};
  proto->set_max_frames(128);
  proto->setup_tree(0, 0);
  auto& node = ossia::net::create_node(dev.get_root_node(), "/bus");
  node.set_parameter(std::make_unique<ossia::virtual_audio_parameter>(1, node));
  auto& bus = static_cast<ossia::virtual_audio_parameter&>(*node.get_parameter());

  const auto send = [&](std::size_t n, double v) {
    ossia::audio_port p;
    p.set_channels(1);
    p.channel(0).assign(n, v);
    proto->setup_buffers({.frames = n});
    bus.push_value(p);
  };
  send(128, 0.75);
  send(64, 0.);
  proto->setup_buffers({.frames = 128});
  ossia::audio_vector read;
  bus.clone_value(read);
  REQUIRE(read.size() == 1);
  for(double s : read[0])
    CHECK(s == 0.);
}

static_assert(!std::is_copy_constructible_v<ossia::virtual_audio_parameter::channels>);

TEST_CASE("A bus whose gain the graph wrote is removed", "[audio][bus]")
{
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev{
      [&] {
    auto p = std::make_unique<ossia::audio_protocol>();
    proto = p.get();
    return p;
  }(),
      "audio"};
  proto->setup_tree(0, 0);
  auto& node = ossia::net::create_node(dev.get_root_node(), "/bus");
  node.set_parameter(std::make_unique<ossia::virtual_audio_parameter>(1, node));

  ossia::execution_state st;
  st.set_policy({.commit = GENERATE(
                     ossia::tick_setup_options::Default,
                     ossia::tick_setup_options::Ordered,
                     ossia::tick_setup_options::Priorized,
                     ossia::tick_setup_options::Merged)});
  st.register_device(&dev);
  st.apply_device_changes();
  ossia::value_port gain;
  gain.write_value(0.5f, 0);
  st.begin_tick();
  st.insert(*node.get_parameter(), gain);
  st.commit();
  CHECK(node.get_parameter()->value() == ossia::value{0.5f});

  CHECK(dev.get_root_node().remove_child("bus"));
  st.begin_tick();
  st.commit();
}

TEST_CASE("A change does not wait for an engine that failed", "[audio][engine]")
{
  manual_engine engine;
  engine.effective_sample_rate = 48000;
  engine.effective_buffer_size = 48000;
  engine.dead = true;
  const auto start = std::chrono::steady_clock::now();
  bool ran = false;
  engine.run_between_ticks([&] { ran = true; });
  CHECK(ran);
  CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
}
