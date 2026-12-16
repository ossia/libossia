// A bus of the audio device sums what the graph writes to it. It can start
// each tick from inputs of the sound card, and be added to some of its outputs
// once the tick is done.

#include <ossia/detail/config.hpp>

#include <ossia/audio/audio_parameter.hpp>
#include <ossia/audio/audio_protocol.hpp>
#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/generic/generic_device.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <functional>
#include <limits>
#include <memory>

namespace
{
constexpr int frames = 8;
constexpr int channels = 4;

struct Card
{
  ossia::audio_protocol* proto{};
  ossia::net::generic_device dev;

  std::array<std::array<float, frames>, channels> in_buffers{};
  std::array<std::array<float, frames>, channels> out_buffers{};
  std::array<float*, channels> inputs{};
  std::array<float*, channels> outputs{};

  Card()
      : dev{[this] {
        auto p = std::make_unique<ossia::audio_protocol>();
        proto = p.get();
        return p;
      }(), "audio"}
  {
    for(int c = 0; c < channels; c++)
    {
      inputs[c] = in_buffers[c].data();
      outputs[c] = out_buffers[c].data();
    }
    proto->setup_tree(channels, channels);
  }

  ossia::virtual_audio_parameter& bus(const std::string& name, int chans)
  {
    auto& node = ossia::net::create_node(dev.get_root_node(), name);
    node.set_parameter(std::make_unique<ossia::virtual_audio_parameter>(chans, node));
    return static_cast<ossia::virtual_audio_parameter&>(*node.get_parameter());
  }

  ossia::audio_tick_state state()
  {
    return {
        .inputs = inputs.data(),
        .outputs = outputs.data(),
        .n_in = channels,
        .n_out = channels,
        .frames = frames};
  }

  static ossia::audio_port constant(std::size_t chans, double v, std::size_t n = frames)
  {
    ossia::audio_port p;
    p.set_channels(chans);
    for(std::size_t c = 0; c < chans; c++)
      p.channel(c).assign(n, v);
    return p;
  }

  // One audio callback, as score runs it.
  void tick(const std::function<void()>& graph = {})
  {
    auto st = state();
    proto->setup_buffers(st);
    if(graph)
      graph();
    proto->finish_tick(st);
    proto->apply_main_gain(st);
  }

  // What a process reading the bus gets.
  static ossia::audio_vector read(const ossia::virtual_audio_parameter& p)
  {
    ossia::audio_vector v;
    p.clone_value(v);
    return v;
  }
};

bool all(const std::array<float, frames>& chan, float v)
{
  for(float s : chan)
    if(s != Catch::Approx(v))
      return false;
  return true;
}
}

TEST_CASE("A bus is sent to the card outputs it is mapped to", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 2);
  bus.output_mapping = {2, 3};

  c.tick([&] { bus.push_value(Card::constant(2, 0.5)); });
  CHECK(all(c.out_buffers[0], 0.f));
  CHECK(all(c.out_buffers[1], 0.f));
  CHECK(all(c.out_buffers[2], 0.5f));
  CHECK(all(c.out_buffers[3], 0.5f));

  SECTION("after its gain, and under the channel and master faders")
  {
    bus.set_value(0.5f);
    c.proto->audio_outs[2]->set_value(0.5f);
    c.proto->reset_main_gain_ramp();
    c.tick([&] { bus.push_value(Card::constant(2, 0.5)); });
    CHECK(all(c.out_buffers[2], 0.125f));
    CHECK(all(c.out_buffers[3], 0.25f));
  }

  SECTION("a channel past the card is left out")
  {
    bus.output_mapping = {std::numeric_limits<int>::max(), 0};
    c.tick([&] { bus.push_value(Card::constant(2, 0.5)); });
    CHECK(all(c.out_buffers[0], 0.5f));
    CHECK(all(c.out_buffers[2], 0.f));
  }
}

TEST_CASE("A bus nothing writes to is silent", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};

  c.tick([&] { bus.push_value(Card::constant(1, 0.5)); });
  CHECK(all(c.out_buffers[0], 0.5f));
  // Read during the next tick before anything writes to it: the previous
  // tick's sum, as for a feedback.
  c.proto->setup_buffers(c.state());
  CHECK(Card::read(bus)[0][0] == Catch::Approx(0.5));

  c.tick();
  CHECK(all(c.out_buffers[0], 0.f));
  c.proto->setup_buffers(c.state());
  CHECK(Card::read(bus)[0][0] == Catch::Approx(0.));
}

TEST_CASE("What a tick does not write to a bus is silent", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/quad", 4);
  bus.output_mapping = {0, 1, 2, 3};
  c.tick([&] { bus.push_value(Card::constant(4, 0.5)); });
  REQUIRE(all(c.out_buffers[3], 0.5f));

  SECTION("the channels a stereo writer leaves out")
  {
    c.tick([&] { bus.push_value(Card::constant(2, 0.25)); });
    CHECK(all(c.out_buffers[0], 0.25f));
    CHECK(all(c.out_buffers[1], 0.25f));
    CHECK(all(c.out_buffers[2], 0.f));
    CHECK(all(c.out_buffers[3], 0.f));
  }

  SECTION("the end of a shorter buffer")
  {
    c.tick([&] { bus.push_value(Card::constant(4, 0.25, frames / 2)); });
    CHECK(c.out_buffers[0][0] == Catch::Approx(0.25));
    CHECK(c.out_buffers[0][frames - 1] == Catch::Approx(0.));
  }
}

TEST_CASE("A bus starts from the card inputs it is mapped to", "[audio][bus]")
{
  Card c;
  c.in_buffers[0].fill(0.25f);
  c.in_buffers[1].fill(0.75f);
  auto& bus = c.bus("/mic", 2);
  bus.input_mapping = {1, 0};

  SECTION("scaled by the bus, /in/main and /in/N, as a mapped input is")
  {
    bus.set_value(0.5f);
    c.proto->main_audio_in->set_value(0.5f);
    c.proto->audio_ins[0]->set_value(0.5f);
    ossia::audio_vector seen;
    c.tick([&] { seen = Card::read(bus); });
    CHECK(seen[0][0] == Catch::Approx(0.75 * 0.25));
    CHECK(seen[1][0] == Catch::Approx(0.25 * 0.125));
    // Not sent anywhere.
    for(auto& out : c.out_buffers)
      CHECK(all(out, 0.f));
  }

  SECTION("and can be monitored: sent to card outputs as well")
  {
    bus.output_mapping = {0, 1};
    bus.set_value(0.5f);
    c.tick();
    CHECK(all(c.out_buffers[0], 0.375f));
    CHECK(all(c.out_buffers[1], 0.125f));

    // What the graph writes to it is added to the inputs.
    c.tick([&] { bus.push_value(Card::constant(2, 0.5)); });
    CHECK(all(c.out_buffers[0], 0.625f));
    CHECK(all(c.out_buffers[1], 0.375f));
  }
}

TEST_CASE("A tick split in two writes each part of a bus at its place", "[audio][bus]")
{
  Card c;
  auto& bus = c.bus("/fx", 1);
  bus.output_mapping = {0};

  auto st = c.state();
  c.proto->setup_buffers(st);
  bus.push_value(Card::constant(1, 1., frames / 2));
  c.proto->advance_tick(frames / 2);
  bus.push_value(Card::constant(1, 2., frames / 2));
  c.proto->finish_tick(st);
  c.proto->apply_main_gain(st);

  for(int f = 0; f < frames / 2; f++)
    CHECK(c.out_buffers[0][f] == Catch::Approx(1.));
  for(int f = frames / 2; f < frames; f++)
    CHECK(c.out_buffers[0][f] == Catch::Approx(2.));
}
