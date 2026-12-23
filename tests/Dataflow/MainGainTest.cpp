// The gain of /out/main scales every hardware output once, after the tick has
// summed everything into them.

#include <ossia/detail/config.hpp>

#include <ossia/audio/audio_parameter.hpp>
#include <ossia/audio/audio_protocol.hpp>
#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/generic/generic_device.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <functional>
#include <limits>
#include <memory>

namespace
{
constexpr int frames = 8;

struct Card
{
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev;

  std::array<std::array<float, frames>, 2> out_buffers{};
  std::array<float*, 2> outputs{out_buffers[0].data(), out_buffers[1].data()};

  Card()
      : dev{[this] {
        auto p = std::make_unique<ossia::audio_protocol>();
        proto = p.get();
        return p;
      }(), "audio"}
  {
    proto->setup_tree(0, 2);
  }

  ossia::audio_tick_state state()
  {
    return {.inputs = nullptr, .outputs = outputs.data(), .n_in = 0, .n_out = 2,
            .frames = frames};
  }

  static ossia::audio_port constant(std::size_t channels, double v)
  {
    ossia::audio_port p;
    p.set_channels(channels);
    for(std::size_t c = 0; c < channels; c++)
      p.channel(c).assign(frames, v);
    return p;
  }

  // One audio callback: silence, the graph's writes, then the main gain.
  void tick(const std::function<void()>& writes)
  {
    auto st = state();
    proto->setup_buffers(st);
    writes();
    proto->apply_main_gain(st);
  }
};
}

TEST_CASE("/out/main scales the root's output once", "[audio][main][gain]")
{
  Card c;
  c.proto->main_audio_out->set_value(0.5f);

  // First callback ramps from unity; the second one is steady.
  auto write = [&] { c.proto->main_audio_out->push_value(Card::constant(2, 1.)); };
  c.tick(write);
  CHECK(c.out_buffers[0][frames - 1] == Catch::Approx(0.5));

  c.tick(write);
  for(auto& chan : c.out_buffers)
    for(float s : chan)
      CHECK(s == Catch::Approx(0.5));
}

TEST_CASE("A gain that is not a number is ignored", "[audio][main][gain]")
{
  Card c;
  c.proto->main_audio_out->set_value(0.5f);
  c.proto->audio_outs[1]->set_value(0.5f);
  const ossia::value nan = std::numeric_limits<float>::quiet_NaN();
  CHECK(c.proto->main_audio_out->set_value(nan) == ossia::value{0.5f});
  c.proto->audio_outs[1]->push_value(nan);

  const auto write = [&] { c.proto->main_audio_out->push_value(Card::constant(2, 1.)); };
  c.tick(write);
  c.tick(write);
  for(float s : c.out_buffers[0])
    CHECK(s == Catch::Approx(0.5));
  for(float s : c.out_buffers[1])
    CHECK(s == Catch::Approx(0.25));
}

TEST_CASE("/out/N scales everything its channel gets, after the sum", "[audio][main][gain]")
{
  Card c;
  c.proto->main_audio_out->set_value(0.5f);
  c.proto->audio_outs[1]->set_value(0.5f);

  auto& node = ossia::net::create_node(c.dev.get_root_node(), "/send");
  auto send = std::make_unique<ossia::mapped_audio_parameter>(
      true, ossia::audio_mapping{1}, node);
  auto& mapped = *send;
  node.set_parameter(std::move(send));
  mapped.set_value(0.5f);

  auto write = [&] {
    c.proto->main_audio_out->push_value(Card::constant(2, 1.));
    c.proto->audio_outs[1]->push_value(Card::constant(1, 1.));
    mapped.push_value(Card::constant(1, 1.));
  };
  c.tick(write);
  c.tick(write);

  for(float s : c.out_buffers[0])
    CHECK(s == Catch::Approx(0.5));
  for(float s : c.out_buffers[1])
    CHECK(s == Catch::Approx((1. + 1. + 0.5) * 0.5 * 0.5));
}

TEST_CASE("A channel gain change ramps over one buffer", "[audio][main][gain]")
{
  Card c;
  auto write = [&] { c.proto->main_audio_out->push_value(Card::constant(2, 1.)); };
  c.tick(write);

  c.proto->audio_outs[0]->set_value(0.f);
  c.tick(write);
  for(int i = 1; i < frames; i++)
    CHECK(c.out_buffers[0][i] < c.out_buffers[0][i - 1]);
  CHECK(c.out_buffers[0][frames - 1] == Catch::Approx(0.));
  for(float s : c.out_buffers[1])
    CHECK(s == Catch::Approx(1.));

  c.proto->audio_outs[0]->set_value(1.f);
  c.proto->reset_main_gain_ramp();
  c.tick(write);
  for(float s : c.out_buffers[0])
    CHECK(s == Catch::Approx(1.));
}

TEST_CASE("A main gain change ramps over one buffer", "[audio][main][gain]")
{
  Card c;
  auto write = [&] { c.proto->main_audio_out->push_value(Card::constant(1, 1.)); };
  c.tick(write);
  CHECK(c.out_buffers[0][0] == Catch::Approx(1.));

  c.proto->main_audio_out->set_value(0.f);
  c.tick(write);
  for(int i = 1; i < frames; i++)
    CHECK(c.out_buffers[0][i] < c.out_buffers[0][i - 1]);
  CHECK(c.out_buffers[0][frames - 1] == Catch::Approx(0.));

  c.tick(write);
  for(float s : c.out_buffers[0])
    CHECK(s == Catch::Approx(0.));
}

TEST_CASE(
    "A gain changed between two parts of a buffer keeps its place",
    "[audio][main][gain]")
{
  Card c;
  auto& main = *c.proto->main_audio_out;
  auto& left = *c.proto->audio_outs[0];
  const auto play = [&](const std::function<void(int)>& part) {
    c.tick([&] {
      for(int i = 0; i < frames; i++)
      {
        ossia::audio_port one;
        one.set_channels(2);
        for(int ch = 0; ch < 2; ch++)
          one.channel(ch).assign(1, 1.);
        part(i);
        main.push_value(one);
        c.proto->advance_tick(1);
      }
    });
  };
  play([](int) { });

  // Muted for two samples: the gain is the same at both ends of the buffer.
  play([&](int i) {
    if(i == 3)
      main.set_value(0.f);
    else if(i == 5)
      main.set_value(1.f);
    else if(i == 6)
      left.set_value(0.5f);
  });
  for(int i = 0; i < frames; i++)
  {
    INFO(i);
    const double g = i == 3 || i == 4 ? 0. : 1.;
    CHECK(c.out_buffers[0][i] == Catch::Approx(i >= 6 ? 0.5 : g));
    CHECK(c.out_buffers[1][i] == Catch::Approx(g));
  }
}

TEST_CASE("A fader ramps over the buffer, in how many parts it is played", "[audio][main][gain]")
{
  Card c;
  const auto part = GENERATE(1, 2, frames);
  const auto play = [&] {
    c.tick([&] {
      for(int i = 0; i < frames; i += part)
      {
        ossia::audio_port p;
        p.set_channels(2);
        for(int ch = 0; ch < 2; ch++)
          p.channel(ch).assign(part, 1.);
        c.proto->main_audio_out->push_value(p);
        c.proto->advance_tick(part);
      }
    });
  };
  play();
  c.proto->main_audio_out->set_value(0.f);
  c.proto->audio_outs[1]->set_value(0.5f);
  play();
  CHECK(c.out_buffers[0][0] < 1.f);
  for(int i = 1; i < frames; i++)
    for(auto& chan : c.out_buffers)
    {
      CHECK(chan[i] < chan[i - 1]);
      CHECK(chan[i - 1] - chan[i] < 0.25f);
    }
  for(int i = 0; i < frames; i++)
    CHECK(c.out_buffers[0][i] == Catch::Approx(1. - (i + 1.) / frames));
  play();
  for(auto& chan : c.out_buffers)
    for(float s : chan)
      CHECK(s == Catch::Approx(0.));
}

TEST_CASE("A mute that goes from a fader to another one stays silent", "[audio][main][gain]")
{
  Card c;
  const auto part = GENERATE(1, 2, frames);
  auto& main = *c.proto->main_audio_out;
  auto& left = *c.proto->audio_outs[0];
  const auto play = [&] {
    c.tick([&] {
      for(int i = 0; i < frames; i += part)
      {
        ossia::audio_port p;
        p.set_channels(2);
        for(int ch = 0; ch < 2; ch++)
          p.channel(ch).assign(part, 1.);
        main.push_value(p);
        c.proto->advance_tick(part);
      }
    });
  };
  left.set_value(0.f);
  play();
  main.set_value(0.f);
  left.set_value(1.f);
  play();
  for(int i = 0; i < frames; i++)
  {
    CHECK(c.out_buffers[0][i] == 0.f);
    CHECK(c.out_buffers[1][i] == Catch::Approx(1. - (i + 1.) / frames).margin(1e-6));
  }
}

TEST_CASE("A new run starts at the main gain, without a ramp", "[audio][main][gain]")
{
  Card c;
  auto write = [&] { c.proto->main_audio_out->push_value(Card::constant(1, 1.)); };
  c.tick(write);
  CHECK(c.out_buffers[0][0] == Catch::Approx(1.));

  // Changed while nothing played, then a new run.
  c.proto->main_audio_out->set_value(0.f);
  c.proto->reset_main_gain_ramp();
  c.tick(write);
  for(float s : c.out_buffers[0])
    CHECK(s == Catch::Approx(0.));
}

TEST_CASE("Channels added by a new layout start at their gain", "[audio][main][gain]")
{
  Card c;
  c.tick([] {});

  static constexpr int channels = 12;
  c.proto->setup_tree(0, channels);
  std::array<std::array<float, frames>, channels> buffers{};
  std::array<float*, channels> outputs{};
  for(int i = 0; i < channels; i++)
  {
    outputs[i] = buffers[i].data();
    c.proto->audio_outs[i]->set_value(1.f / (i + 1));
  }

  // Steady from the first sample on, at the first tick and at the next
  for(int n = 0; n < 2; n++)
  {
    for(auto& b : buffers)
      b.fill(1.f);
    c.proto->apply_main_gain(
        {.outputs = outputs.data(), .n_in = 0, .n_out = channels, .frames = frames});
    for(int i = 0; i < channels; i++)
      for(float s : buffers[i])
        CHECK(s == Catch::Approx(1. / (i + 1)));
  }
}

TEST_CASE("/in/main scales every input read", "[audio][main][gain]")
{
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev{
      [&] {
    auto p = std::make_unique<ossia::audio_protocol>();
    proto = p.get();
    return p;
  }(),
      "audio"};
  proto->setup_tree(2, 0);

  std::array<float, frames> l{}, r{};
  l.fill(1.f);
  r.fill(1.f);
  std::array<float*, 2> inputs{l.data(), r.data()};
  proto->main_audio_in->set_value(0.5f);
  proto->audio_ins[1]->set_value(0.5f);
  proto->setup_buffers(
      {.inputs = inputs.data(), .outputs = nullptr, .n_in = 2, .n_out = 0,
       .frames = frames});

  auto read = [](const ossia::audio_parameter& p) {
    ossia::audio_vector v;
    p.clone_value(v);
    return v;
  };

  const auto main = read(*proto->main_audio_in);
  REQUIRE(main.size() == 2);
  CHECK(main[0][0] == Catch::Approx(0.5));
  CHECK(main[1][0] == Catch::Approx(0.25));

  const auto first = read(*proto->audio_ins[0]);
  REQUIRE(first.size() == 1);
  CHECK(first[0][0] == Catch::Approx(0.5));

  const auto second = read(*proto->audio_ins[1]);
  CHECK(second[0][0] == Catch::Approx(0.25));
}

TEST_CASE("/in/N trims its channel for every reader", "[audio][main][gain]")
{
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev{
      [&] {
    auto p = std::make_unique<ossia::audio_protocol>();
    proto = p.get();
    return p;
  }(),
      "audio"};
  proto->setup_tree(2, 0);

  auto& node = ossia::net::create_node(dev.get_root_node(), "/mic");
  auto mic = std::make_unique<ossia::mapped_audio_parameter>(
      false, ossia::audio_mapping{1, 0, std::numeric_limits<int>::max()}, node);
  auto& mapped = *mic;
  node.set_parameter(std::move(mic));

  std::array<float, frames> l{}, r{};
  l.fill(1.f);
  r.fill(1.f);
  std::array<float*, 2> inputs{l.data(), r.data()};
  proto->audio_ins[1]->set_value(0.5f);
  proto->setup_buffers(
      {.inputs = inputs.data(), .outputs = nullptr, .n_in = 2, .n_out = 0,
       .frames = frames});

  proto->audio_ins[1]->set_value(0.5f);
  mapped.set_value(0.5f);

  ossia::audio_vector v;
  mapped.clone_value(v);
  REQUIRE(v.size() == 3);
  CHECK(v[0][0] == Catch::Approx(0.25));
  CHECK(v[1][0] == Catch::Approx(0.5));
  CHECK(mapped.read_gain(2) == Catch::Approx(0.5));

  proto->main_audio_in->set_value(0.5f);
  CHECK(mapped.read_gain(0) == Catch::Approx(0.125));
  CHECK(proto->audio_ins[1]->read_gain(0) == Catch::Approx(0.25));

  mapped.is_output = true;
  CHECK(mapped.hardware_channel(0) == -1);
}
