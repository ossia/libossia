// The telemetry arena hands meter levels from the audio thread to the
// interface without losing a peak, whatever the reading rate.

#include <ossia/detail/config.hpp>

#include <ossia/audio/audio_parameter.hpp>
#include <ossia/audio/audio_protocol.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/telemetry.hpp>
#include <ossia/network/generic/generic_device.hpp>

#include <ossia/math/safe_math.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <limits>
#include <memory>
#include <thread>

using namespace ossia::telemetry;

namespace
{
constexpr std::size_t frames = 8;

ossia::audio_vector constant(std::initializer_list<double> levels)
{
  ossia::audio_vector v;
  for(double l : levels)
  {
    ossia::audio_channel c;
    c.assign(frames, l);
    v.push_back(std::move(c));
  }
  return v;
}

struct Fixture
{
  arena a{4};
  std::shared_ptr<meter_tap> tap = std::make_shared<meter_tap>();
  std::weak_ptr<meter_tap> weak = tap;

  Fixture()
  {
    a.set_publish_interval(frames);
    a.attach(1, 7, tap_kind::node, tap);
    // The arena holds the tap now; the caller got the previous one back.
    REQUIRE(!tap);
    REQUIRE(!weak.expired());
  }

  // One tick in which the tap's writer carries `v`.
  void tick(const ossia::audio_vector& v)
  {
    weak.lock()->pending.accumulate(v);
    a.tick(frames, 48000);
  }

  const meter_slot& slot() { return a.latest().meters[1]; }
};
}

TEST_CASE("A published frame carries the tap's levels", "[telemetry]")
{
  Fixture f;
  f.tick(constant({0.5, -0.25}));

  REQUIRE(f.a.consume());
  const auto& s = f.slot();
  CHECK(s.generation == 7);
  CHECK(s.levels.channels == 2);
  CHECK(s.levels.ticks == 1);
  CHECK(s.levels.frames == frames);
  CHECK(s.levels.peak[0] == Catch::Approx(0.5));
  CHECK(s.levels.peak[1] == Catch::Approx(0.25));
  CHECK(s.levels.rms(0) == Catch::Approx(0.5));
  CHECK(!s.levels.is_clipped(0));

  CHECK(!f.a.consume());
}

TEST_CASE("Nothing is published before the interval has elapsed", "[telemetry]")
{
  Fixture f;
  f.a.set_publish_interval(3 * frames);
  f.tick(constant({0.1}));
  f.tick(constant({0.9}));
  CHECK(!f.a.consume());

  f.tick(constant({0.2}));
  REQUIRE(f.a.consume());
  CHECK(f.slot().levels.peak[0] == Catch::Approx(0.9));
  CHECK(f.slot().levels.ticks == 3);
}

TEST_CASE("A frame nobody read is folded into the next one", "[telemetry]")
{
  Fixture f;
  f.tick(constant({0.9}));
  f.tick(constant({0.1}));
  f.tick(constant({0.2}));

  REQUIRE(f.a.consume());
  CHECK(f.slot().levels.peak[0] == Catch::Approx(0.9));
  CHECK(f.slot().levels.ticks == 3);
}

TEST_CASE("A frame that was read is not counted again", "[telemetry]")
{
  Fixture f;
  f.tick(constant({0.9}));
  REQUIRE(f.a.consume());

  f.tick(constant({0.1}));
  REQUIRE(f.a.consume());
  CHECK(f.slot().levels.peak[0] == Catch::Approx(0.1));
  CHECK(f.slot().levels.ticks == 1);
}

TEST_CASE("A signal that is not a number shows as clipped", "[telemetry]")
{
  Fixture f;
  double nan{}, inf{};
  ossia::safe_set_nan(nan);
  ossia::safe_set_inf(inf);
  f.tick(constant({0.5, nan, inf}));
  REQUIRE(f.a.consume());
  const auto& levels = f.slot().levels;
  CHECK(!levels.is_clipped(0));
  CHECK(levels.is_clipped(1));
  CHECK(levels.is_clipped(2));
  CHECK(levels.peak[1] == 0.f);
  CHECK(levels.rms(2) == Catch::Approx(0.));
}

TEST_CASE("A clip stays flagged until read", "[telemetry]")
{
  Fixture f;
  f.tick(constant({0.1, 1.5}));
  f.tick(constant({0.1, 0.1}));
  REQUIRE(f.a.consume());
  CHECK(!f.slot().levels.is_clipped(0));
  CHECK(f.slot().levels.is_clipped(1));
}

TEST_CASE("A signal that widens and narrows keeps its widest count", "[telemetry]")
{
  Fixture f;
  f.tick(constant({0.1}));
  f.tick(constant({0.1, 0.2, 0.3}));
  f.tick(constant({0.4}));
  REQUIRE(f.a.consume());
  CHECK(f.slot().levels.channels == 3);
  CHECK(f.slot().levels.peak[0] == Catch::Approx(0.4));
  CHECK(f.slot().levels.peak[2] == Catch::Approx(0.3));
}

TEST_CASE("A channel that appears mid-way reads its own level", "[telemetry]")
{
  Fixture f;
  f.tick(constant({0.5}));
  f.tick(constant({0.5, 0.5}));
  REQUIRE(f.a.consume());
  CHECK(f.slot().levels.rms(0) == Catch::Approx(0.5));
  CHECK(f.slot().levels.rms(1) == Catch::Approx(0.5));
}

TEST_CASE("A tap that did not run reads as not running", "[telemetry]")
{
  Fixture f;
  f.a.tick(frames, 48000);
  REQUIRE(f.a.consume());
  CHECK(f.slot().levels.ticks == 0);

  f.tick({});
  REQUIRE(f.a.consume());
  CHECK(f.slot().levels.ticks == 1);
  CHECK(f.slot().levels.channels == 0);
}

TEST_CASE("Detaching hands the tap back", "[telemetry]")
{
  Fixture f;
  std::shared_ptr<meter_tap> none;
  f.a.attach(1, 8, tap_kind::none, none);
  REQUIRE(none);
  none.reset();
  CHECK(f.weak.expired());

  f.a.tick(frames, 48000);
  REQUIRE(f.a.consume());
  CHECK(f.slot().generation == 8);
  CHECK(f.slot().levels.ticks == 0);
}

TEST_CASE("Hardware taps read the driver's buffers", "[telemetry]")
{
  arena a{2};
  a.set_publish_interval(frames);
  auto in = std::make_shared<meter_tap>();
  auto out = std::make_shared<meter_tap>();
  a.attach(0, 1, tap_kind::hardware_inputs, in);
  a.attach(1, 1, tap_kind::hardware_outputs, out);

  std::array<float, frames> l{}, r{};
  l.fill(0.5f);
  r.fill(-0.75f);
  std::array<float*, 2> chans{l.data(), r.data()};
  ossia::audio_tick_state st{
      .inputs = chans.data(), .outputs = chans.data(), .n_in = 1, .n_out = 2,
      .frames = frames};
  a.accumulate_hardware(st);
  a.tick(frames, 48000);

  REQUIRE(a.consume());
  CHECK(a.latest().meters[0].levels.channels == 1);
  CHECK(a.latest().meters[1].levels.channels == 2);
  CHECK(a.latest().meters[1].levels.peak[1] == Catch::Approx(0.75));
  CHECK(a.latest().sample_rate == 48000);
  CHECK(a.latest().frames == frames);
}

TEST_CASE("An outlet meters what it carries after its gain", "[telemetry][dataflow]")
{
  ossia::audio_outlet out;
  auto tap = std::make_shared<meter_tap>();
  out.meter = tap;
  out.gain = 0.5;

  out->set_channels(1);
  out->channel(0).assign(frames, 1.);
  out.post_process();
  CHECK(tap->pending.peak[0] == Catch::Approx(0.5));

  out->set_channels(0);
  out.post_process();
  CHECK(tap->pending.ticks == 2);
}

TEST_CASE("A timed node's share of the real time comes back", "[telemetry][bench]")
{
  arena a{0, 2};
  a.set_publish_interval(frames);
  auto tap = std::make_shared<bench_tap>();
  std::weak_ptr<bench_tap> weak = tap;
  a.attach_bench(1, 3, tap);
  REQUIRE(!tap);

  // Half of a buffer of `frames` frames at 48 kHz, in two runs.
  const int64_t buffer_ns = int64_t(1e9 * frames / 48000);
  weak.lock()->pending.add(buffer_ns / 4);
  weak.lock()->pending.add(buffer_ns / 4);
  a.tick(frames, 48000);

  REQUIRE(a.consume());
  const auto& f = a.latest();
  const auto& s = f.benches[1];
  CHECK(s.generation == 3);
  CHECK(s.levels.runs == 2);
  CHECK(s.levels.max_ns == uint64_t(buffer_ns / 4));
  CHECK(f.window_frames == frames);
  CHECK(f.load(s) == Catch::Approx(0.5).epsilon(0.01));
}

TEST_CASE("The load follows the rate of each buffer", "[telemetry][bench]")
{
  arena a{0, 1};
  a.set_publish_interval(1);
  auto tap = std::make_shared<bench_tap>();
  auto* t = tap.get();
  a.attach_bench(0, 1, tap);

  // 1 ms out of 10, twice
  t->pending.add(1'000'000);
  a.tick(480, 48000);
  t->pending.add(1'000'000);
  a.tick(960, 96000);
  REQUIRE(a.consume());
  CHECK(a.latest().load(a.latest().benches[0]) == Catch::Approx(0.1));
}

TEST_CASE("The level holds however long it is not read", "[telemetry]")
{
  using ossia::telemetry::meter_levels;
  auto sum = std::make_unique<meter_levels>();
  auto part = std::make_unique<meter_levels>();
  sum->accumulate(constant({0.5}));
  for(int i = 0; i < 40; i++)
  {
    part->assign(*sum);
    sum->merge(*part);
  }
  CHECK(sum->rms(0) == Catch::Approx(0.5));
  CHECK(sum->ticks == uint64_t(1) << 40);

  ossia::telemetry::bench_levels time;
  time.add(1);
  for(int i = 0; i < 40; i++)
    time.merge(ossia::telemetry::bench_levels{time});
  CHECK(time.runs == uint64_t(1) << 40);
}

TEST_CASE("Time not read yet is folded into the next frame", "[telemetry][bench]")
{
  arena a{0, 1};
  a.set_publish_interval(frames);
  auto tap = std::make_shared<bench_tap>();
  auto* t = tap.get();
  a.attach_bench(0, 1, tap);

  t->pending.add(100);
  a.tick(frames, 48000);
  t->pending.add(300);
  a.tick(frames, 48000);

  REQUIRE(a.consume());
  CHECK(a.latest().benches[0].levels.ns == 400);
  CHECK(a.latest().benches[0].levels.max_ns == 300);
  CHECK(a.latest().window_frames == 2 * frames);
}

TEST_CASE(
    "A playhead that leaves late does not take the next one with it",
    "[telemetry][playhead]")
{
  arena a{0, 0, 2};
  a.set_publish_interval(frames);
  const auto first = std::make_shared<playhead_tap>();
  const auto second = std::make_shared<playhead_tap>();
  const auto adjacent = std::make_shared<playhead_tap>();
  auto initial = first;
  auto other = adjacent;
  a.attach_playhead(0, 1, initial);
  a.attach_playhead(1, 1, other);
  CHECK(!initial);
  CHECK(!other);
  first->running = adjacent->running = true;
  first->date = 50;
  adjacent->date = 75;
  a.tick(frames, 48000); // Leave the first generation unread.

  auto replacement = second;
  a.attach_playhead(0, 2, replacement);
  CHECK(replacement == first);
  std::shared_ptr<playhead_tap> late;
  a.detach_playhead(0, 1, late);
  CHECK(!late);
  std::shared_ptr<playhead_tap> outside;
  a.detach_playhead(a.playhead_capacity(), 2, outside);
  CHECK(!outside);

  second->running = true;
  for(const auto date : {100, 250})
  {
    second->date = date;
    a.tick(frames, 48000);
    REQUIRE(a.consume());
    const auto& playheads = a.latest().playheads;
    CHECK(playheads[0].generation == 2);
    CHECK(playheads[0].running);
    CHECK(playheads[0].date == date);
    CHECK(playheads[1].generation == 1);
    CHECK(playheads[1].running);
    CHECK(playheads[1].date == 75);
  }

  std::shared_ptr<playhead_tap> retired;
  a.detach_playhead(0, 2, retired);
  CHECK(retired == second);
  std::shared_ptr<playhead_tap> duplicate;
  a.detach_playhead(0, 2, duplicate);
  CHECK(!duplicate);
  adjacent->date = 300;
  a.tick(frames, 48000);
  REQUIRE(a.consume());
  const auto& playheads = a.latest().playheads;
  CHECK(playheads[0].generation == 0);
  CHECK(!playheads[0].running);
  CHECK(playheads[0].date == 0);
  CHECK(playheads[1].generation == 1);
  CHECK(playheads[1].running);
  CHECK(playheads[1].date == 300);
}

TEST_CASE("A playhead publishes its latest position", "[telemetry][playhead]")
{
  arena a{0, 0, 2};
  a.set_publish_interval(frames);
  auto tap = std::make_shared<playhead_tap>();
  auto* t = tap.get();
  a.attach_playhead(1, 4, tap);

  t->running = true;
  t->date = 100;
  t->date = 250;
  a.tick(frames, 48000);

  REQUIRE(a.consume());
  const auto& p = a.latest().playheads[1];
  CHECK(p.generation == 4);
  CHECK(p.running);
  CHECK(p.date == 250);
  CHECK(!a.latest().playheads[0].running);
}

TEST_CASE("A virtual port meters what the graph writes to it", "[telemetry][audio]")
{
  // Metered once the tick is done, whatever wrote to it during the tick.
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev{
      [&] {
    auto p = std::make_unique<ossia::audio_protocol>();
    proto = p.get();
    return p;
  }(),
      "audio"};
  auto& node = ossia::net::create_node(dev.get_root_node(), "/bus");
  node.set_parameter(std::make_unique<ossia::virtual_audio_parameter>(2, node));
  auto& param = static_cast<ossia::virtual_audio_parameter&>(*node.get_parameter());
  const ossia::audio_tick_state st{
      .inputs = nullptr, .outputs = nullptr, .n_in = 0, .n_out = 0, .frames = frames};

  ossia::audio_port port;
  port.set_channels(2);
  port.channel(0).assign(frames, 0.5);
  port.channel(1).assign(frames, -0.75);
  auto tick = [&] {
    proto->setup_buffers(st);
    param.push_value(port);
    proto->finish_tick(st);
  };

  // Nothing is metered without a tap.
  tick();

  meter_tap tap;
  param.meter = &tap;
  tick();
  CHECK(tap.pending.ticks == 1);
  CHECK(tap.pending.channels == 2);
  CHECK(tap.pending.peak[0] == Catch::Approx(0.5));
  CHECK(tap.pending.peak[1] == Catch::Approx(0.75));

  param.meter = nullptr;
  tick();
  CHECK(tap.pending.ticks == 1);
}

TEST_CASE("A virtual port does not meter earlier buffers again", "[telemetry][audio]")
{
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev{
      [&] {
    auto p = std::make_unique<ossia::audio_protocol>();
    proto = p.get();
    return p;
  }(),
      "audio"};
  auto& node = ossia::net::create_node(dev.get_root_node(), "/bus");
  node.set_parameter(std::make_unique<ossia::virtual_audio_parameter>(2, node));
  auto& param = static_cast<ossia::virtual_audio_parameter&>(*node.get_parameter());
  const ossia::audio_tick_state st{
      .inputs = nullptr, .outputs = nullptr, .n_in = 0, .n_out = 0, .frames = frames};
  meter_tap tap;
  param.meter = &tap;

  ossia::audio_port port;
  auto tick = [&](std::initializer_list<double> levels) {
    port.set_channels(levels.size());
    for(std::size_t c = 0; double level : levels)
      port.channel(c++).assign(frames, level);
    tap.pending.clear();
    proto->setup_buffers(st);
    param.push_value(port);
    proto->finish_tick(st);
  };

  tick({1.5, 1.5});
  CHECK(tap.pending.peak[1] == Catch::Approx(1.5));
  tick({});
  CHECK(tap.pending.ticks == 1);
  CHECK(tap.pending.peak[0] == 0.f);
  CHECK(tap.pending.peak[1] == 0.f);
  tick({1., 1.});
  tick({0.25});
  CHECK(tap.pending.peak[0] == Catch::Approx(0.25));
  CHECK(tap.pending.peak[1] == 0.f);

  // What the graph mixed for a mono source: the second channel is empty
  port.set_channels(2);
  port.channel(0).assign(frames, 1.5);
  port.channel(1).clear();
  tap.pending.clear();
  proto->setup_buffers(st);
  param.push_value(port);
  proto->finish_tick(st);
  CHECK(tap.pending.peak[0] == Catch::Approx(1.5));
  CHECK(tap.pending.is_clipped(0));
  CHECK(tap.pending.peak[1] == 0.f);
  CHECK(tap.pending.frames == frames);
}

TEST_CASE("A parameter not written to during a tick is not touched", "[telemetry][audio]")
{
  // The execution keeps an entry per parameter it ever wrote to; a parameter
  // may be destroyed since, so only the ones written this tick are pushed.
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev{
      [&] {
    auto p = std::make_unique<ossia::audio_protocol>();
    proto = p.get();
    return p;
  }(),
      "audio"};
  auto& node = ossia::net::create_node(dev.get_root_node(), "/bus");
  node.set_parameter(std::make_unique<ossia::virtual_audio_parameter>(1, node));
  auto& param = static_cast<ossia::virtual_audio_parameter&>(*node.get_parameter());
  const ossia::audio_tick_state buffers{
      .inputs = nullptr, .outputs = nullptr, .n_in = 0, .n_out = 0, .frames = frames};
  proto->setup_buffers(buffers);

  ossia::execution_state st;
  ossia::audio_port port;
  port.set_channels(1);
  port.channel(0).assign(frames, 0.5);
  st.insert(param, port);
  st.commit();
  CHECK(param.audio[0][0] == Catch::Approx(0.5));

  param.audio[0][0] = 0.25f;
  st.commit();
  CHECK(param.audio[0][0] == Catch::Approx(0.25));

  proto->finish_tick(buffers);
  proto->setup_buffers(buffers);
  st.insert(param, port);
  st.commit();
  CHECK(param.audio[0][0] == Catch::Approx(0.5));
}

TEST_CASE("Nothing is lost while the interface reads as the audio runs", "[telemetry]")
{
  constexpr uint64_t N = 200'000;
  arena a{4, 1};
  a.set_publish_interval(frames);
  auto meter = std::make_shared<meter_tap>();
  auto* m = meter.get();
  a.attach(1, 7, tap_kind::node, meter);
  auto bench = std::make_shared<bench_tap>();
  auto* b = bench.get();
  a.attach_bench(0, 3, bench);

  std::atomic_bool done{};
  std::thread audio{[&] {
    const auto signal = constant({0.5});
    for(uint64_t i = 0; i < N; i++)
    {
      m->pending.accumulate(signal);
      b->pending.add(1);
      a.tick(frames, 48000);
    }
    done = true;
  }};

  uint64_t ticks{}, window{}, ns{};
  auto read = [&] {
    if(!a.consume())
      return;
    ticks += a.latest().meters[1].levels.ticks;
    ns += a.latest().benches[0].levels.ns;
    window += a.latest().window_frames;
  };
  while(!done)
    read();
  audio.join();
  read();

  CHECK(ticks == N);
  CHECK(ns == N);
  CHECK(window == N * frames);
}

TEST_CASE("Every channel of the widest cards is metered", "[telemetry]")
{
  constexpr int channels = 1024;
  constexpr int n = 13;
  std::vector<std::vector<float>> data(channels, std::vector<float>(n, 0.25f));
  data[1000][11] = -2.f;
  ossia::safe_set_nan(data[1023][3]);
  std::vector<const float*> chans;
  for(const auto& c : data)
    chans.push_back(c.data());

  auto levels = std::make_unique<ossia::telemetry::meter_levels>();
  levels->accumulate(chans.data(), channels, n);
  CHECK(levels->channels == channels);
  CHECK(levels->peak[999] == 0.25f);
  CHECK(levels->rms(999) == Catch::Approx(0.25));
  CHECK(!levels->is_clipped(999));
  CHECK(levels->peak[1000] == 2.f);
  CHECK(levels->is_clipped(1000));
  CHECK(levels->peak[1023] == 0.25f);
  CHECK(levels->is_clipped(1023));
}
