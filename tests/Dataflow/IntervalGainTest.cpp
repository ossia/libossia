// The gain and pan of an interval's audio outlet scale what its parent receives,
// once.

#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph.hpp>
#include <ossia/dataflow/graph_edge_helpers.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <memory>

namespace
{
constexpr int frames = 16;

class constant_source final : public ossia::nonowning_graph_node
{
public:
  bool silent{};

  explicit constant_source(std::vector<double> levels)
      : m_levels{std::move(levels)}
  {
    m_outlets.push_back(&audio_out);
  }

  std::string label() const noexcept override { return "constant_source"; }

  void run(const ossia::token_request&, ossia::exec_state_facade) noexcept override
  {
    auto& o = *audio_out;
    if(silent)
      return;
    o.set_channels(m_levels.size());
    for(std::size_t c = 0; c < m_levels.size(); c++)
      o.channel(c).assign(frames, m_levels[c]);
  }

  ossia::audio_outlet audio_out;

private:
  std::vector<double> m_levels;
};

// source -> interval -> parent, as score builds a process in an interval whose
// outlet propagates to the enclosing scenario.
struct Chain
{
  std::shared_ptr<ossia::graph_interface> g
      = ossia::make_graph(ossia::graph_setup_options{});
  ossia::execution_state e;
  std::shared_ptr<constant_source> source;
  std::shared_ptr<ossia::nodes::interval> interval
      = std::make_shared<ossia::nodes::interval>();
  std::shared_ptr<ossia::nodes::forward_node> parent
      = std::make_shared<ossia::nodes::forward_node>();

  explicit Chain(std::vector<double> levels)
      : source{std::make_shared<constant_source>(std::move(levels))}
  {
    g->add_node(source);
    g->add_node(interval);
    g->add_node(parent);
    g->connect(ossia::make_glutton_edge(*g, 0, 0, source, interval));
    g->connect(ossia::make_glutton_edge(*g, 0, 0, interval, parent));
  }

  //! A tick in which nothing plays.
  void idle_tick()
  {
    e.bufferSize = frames;
    e.begin_tick();
    g->state(e);
    e.commit();
  }

  const ossia::audio_vector& tick()
  {
    const ossia::simple_token_request tk{
        ossia::time_value{0}, ossia::time_value{frames}};
    for(auto& n :
        {ossia::node_ptr{source}, ossia::node_ptr{interval}, ossia::node_ptr{parent}})
      n->request(tk);

    e.bufferSize = frames;
    e.begin_tick();
    g->state(e);
    e.commit();
    return parent->audio_out.data.get();
  }
};

void check_levels(const ossia::audio_vector& out, const std::vector<double>& expected)
{
  REQUIRE(out.size() == expected.size());
  for(std::size_t c = 0; c < expected.size(); c++)
  {
    REQUIRE(out[c].size() == std::size_t(frames));
    for(double s : out[c])
      CHECK(s == Catch::Approx(expected[c]));
  }
}
}

TEST_CASE("An interval's gain reaches its parent once", "[dataflow][interval][gain]")
{
  SECTION("mono")
  {
    Chain c{{1.}};
    c.interval->audio_out.gain = 0.5;
    check_levels(c.tick(), {0.5});
  }

  SECTION("stereo")
  {
    Chain c{{1., 1.}};
    c.interval->audio_out.gain = 0.5;
    check_levels(c.tick(), {0.5, 0.5});
  }

  SECTION("over several ticks")
  {
    Chain c{{1., 1.}};
    c.interval->audio_out.gain = 0.5;
    c.tick();
    check_levels(c.tick(), {0.5, 0.5});
  }
}

TEST_CASE("An interval's pan reaches its parent once", "[dataflow][interval][pan]")
{
  Chain c{{1., 1.}};
  c.interval->audio_out.set_pan({0.5, 1.});
  check_levels(c.tick(), {0.5, 1.});
}

TEST_CASE("An automated gain applies in the tick it arrives", "[dataflow][interval][gain]")
{
  Chain c{{1., 1.}};
  c.interval->audio_out.gain_inlet.data.write_value(0.25f, 0);
  check_levels(c.tick(), {0.25, 0.25});
}

TEST_CASE("An automated gain that is not finite is ignored", "[dataflow][interval][gain]")
{
  Chain c{{1., 1.}};
  for(float bad :
      {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()})
  {
    c.interval->audio_out.gain_inlet.data.write_value(0.25f, 0);
    c.tick();
    c.interval->audio_out.gain_inlet.data.write_value(bad, 0);
    check_levels(c.tick(), {0.25, 0.25});
  }
}

TEST_CASE("A unity interval passes its input through", "[dataflow][interval][gain]")
{
  Chain c{{0.25, -0.75}};
  check_levels(c.tick(), {0.25, -0.75});
}

TEST_CASE("A gain change ramps over one buffer", "[dataflow][interval][gain]")
{
  Chain c{{1.}};
  check_levels(c.tick(), {1.});

  c.interval->audio_out.gain = 0.;
  const auto& out = c.tick();
  REQUIRE(out.size() == 1);
  for(int i = 1; i < frames; i++)
    CHECK(out[0][i] < out[0][i - 1]);
  CHECK(out[0][frames - 1] == Catch::Approx(0.));

  check_levels(c.tick(), {0.});
}

TEST_CASE("A pan change ramps over one buffer", "[dataflow][interval][pan]")
{
  Chain c{{1., 1.}};
  c.tick();

  c.interval->audio_out.set_pan({0., 1.});
  const auto& out = c.tick();
  REQUIRE(out.size() == 2);
  CHECK(out[0][0] > 0.);
  CHECK(out[0][frames - 1] == Catch::Approx(0.));
  for(double s : out[1])
    CHECK(s == Catch::Approx(1.));
}

TEST_CASE(
    "A gain changed while nothing plays applies from the first buffer",
    "[dataflow][interval][gain]")
{
  Chain c{{1., 1.}};
  c.tick();

  SECTION("the interval is stopped")
  {
    c.idle_tick();
    c.interval->audio_out.gain = 0.;
    c.interval->audio_out.set_pan({0.5, 1.});
    c.idle_tick();
    check_levels(c.tick(), {0., 0.});
  }

  SECTION("the interval runs without audio")
  {
    c.source->silent = true;
    CHECK(c.tick().empty());
    c.interval->audio_out.gain = 0.5;
    c.interval->audio_out.set_pan({0.5, 1.});
    c.source->silent = false;
    check_levels(c.tick(), {0.25, 0.5});
  }
}

TEST_CASE("A constant pan is exactly constant", "[dataflow][interval][pan]")
{
  Chain c{{1., 1.}};
  c.interval->audio_out.set_pan({0.7, 1.});
  c.tick();
  for(double s : c.tick()[0])
    CHECK(s == 0.7);
}

TEST_CASE("A pan change ramps on every channel", "[dataflow][interval][pan]")
{
  constexpr std::size_t channels = 24;
  Chain c{std::vector<double>(channels, 1.)};
  c.tick();

  ossia::double_vector weights(channels, 1.);
  weights[20] = 0.;
  c.interval->audio_out.set_pan(weights);
  // Changed again before it applied: the ramp starts from what was heard.
  weights[20] = 0.5;
  c.interval->audio_out.set_pan(weights);
  const auto& out = c.tick();
  REQUIRE(out.size() == channels);
  for(int i = 0; i < frames; i++)
    CHECK(out[20][i] == Catch::Approx(1. - 0.5 * (i + 1) / frames));

  std::vector<double> expected(channels, 1.);
  expected[20] = 0.5;
  check_levels(c.tick(), expected);
}

TEST_CASE("Channels past the pan weights keep unity", "[dataflow][interval][pan]")
{
  Chain c{{1., 1., 1., 1.}};
  c.interval->audio_out.set_pan({0.5, 0.5});
  c.tick();
  check_levels(c.tick(), {0.5, 0.5, 1., 1.});
  CHECK(c.interval->audio_out.pan().size() == 2);
}

TEST_CASE("Changing the pan moves the storage of the weights", "[audio][pan]")
{
  ossia::audio_outlet out;
  for(const std::size_t size : {1, 2, 3, 8, 2, 64, 0})
  {
    ossia::double_vector weights(size, 0.5);
    const double* const storage = weights.data();
    out.swap_pan(weights);
    CHECK(out.pan().size() == size);
    CHECK(out.pan().data() == storage);
  }
}
