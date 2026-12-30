#pragma once
// The nodes of an effect sequencer in a graph, with lanes made of functions.

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/nodes/effect_lanes.hpp>
#include <ossia/detail/config.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/local/local.hpp>

#include <libremidi/message.hpp>

#include "include_catch.hpp"

#include <algorithm>
#include <functional>
#include <map>

using namespace ossia;

namespace
{
constexpr int buffer = 512;
//! At 6000 samples per quarter.
constexpr int64_t sixteenth = 1500;

template <typename In, typename Out>
struct lambda_node final : nonowning_graph_node
{
  In in;
  Out out;
  std::function<void(In&, Out&, const token_request&)> f;
  lambda_node()
  {
    m_inlets.push_back(&in);
    m_outlets.push_back(&out);
  }
  std::string label() const noexcept override { return "lambda"; }
  void run(const token_request& tk, exec_state_facade) noexcept override { f(in, out, tk); }
};

libremidi::ump note(bool on, int pitch, int64_t at)
{
  libremidi::ump m;
  m.data[0] = on ? cmidi2_ump_midi1_note_on(0, 0, pitch, 100)
                 : cmidi2_ump_midi1_note_off(0, 0, pitch, 0);
  m.timestamp = at;
  return m;
}
libremidi::ump cc(int num, int value, int64_t at)
{
  libremidi::ump m;
  m.data[0] = cmidi2_ump_midi1_cc(0, 0, num, value);
  m.timestamp = at;
  return m;
}

//! "on 60", with its sample since the start.
using event = std::pair<int64_t, std::string>;
std::string text(const libremidi::ump& m)
{
  const auto p = std::to_string((m.data[0] >> 8) & 0x7F);
  switch((m.data[0] >> 20) & 0xF)
  {
    case 0x9:
      return "on " + p;
    case 0x8:
      return "off " + p;
    default:
      return "cc " + p;
  }
}

//! Steps written as 1: on, 2: tie, -: off.
effect_pattern::lane steps(std::string_view s)
{
  effect_pattern::lane l;
  for(char c : s)
  {
    effect_step st;
    st.state = c == '1' ? effect_step::on : c == '2' ? effect_step::tie : effect_step::off;
    l.steps.push_back(st);
  }
  return l;
}

template <typename Port, typename In, typename Out>
struct rig
{
  using fx_t = lambda_node<In, Out>;
  static constexpr int kind = Port::which;

  std::shared_ptr<graph_interface> g = make_graph({});
  execution_state e;
  std::shared_ptr<effect_routing> routing = std::make_shared<effect_routing>();
  std::shared_ptr<effect_grid_node> grid
      = std::make_shared<effect_grid_node>(routing);
  std::shared_ptr<effect_node> output = make_effect_output(routing);
  std::shared_ptr<fx_t> source = std::make_shared<fx_t>();
  std::shared_ptr<fx_t> sink = std::make_shared<fx_t>();
  std::vector<std::shared_ptr<effect_lane>> lanes;
  std::vector<std::shared_ptr<effect_node>> nodes;
  std::vector<std::shared_ptr<fx_t>> fx;
  effect_chain chain;
  std::vector<edge_ptr> edges;
  int64_t date{};
  const int frames;
  //! The parts of the next buffers that the sequencer is asked for, all of it if
  //! none
  std::vector<std::pair<int, int>> parts;

  rig(std::vector<effect_pattern> patterns, int count, bool parallel = false,
      int size = buffer)
      : frames{size}
  {
    e.sampleRate = 48000;
    e.bufferSize = frames;
    e.modelToSamplesRatio = 1.;
    e.samplesToModelRatio = 1.;
    routing->parallel = parallel;

    chain.grid = grid;
    chain.output = output;
    chain.parallel = parallel;
    chain.outputs = 1 << kind;
    source->f = [](auto&, auto&, auto&) { };
    sink->f = [](auto&, auto&, auto&) { };
    for(int i = 0; i < count; i++)
    {
      auto l = std::make_shared<effect_lane>(i);
      lanes.push_back(l);
      auto feed = make_effect_feed(kind, l);
      auto mix = make_effect_mix(kind, l, routing);
      auto f = std::make_shared<fx_t>();
      f->f = [](auto&, auto&, auto&) { };
      nodes.push_back(feed);
      nodes.push_back(mix);
      fx.push_back(f);
      auto& lane = chain.lanes.emplace_back(l);
      lane.signals[kind] = {feed, mix, f, &f->in, f, &f->out};
    }
    auto list = lanes;
    grid->replace(list, patterns);

    for(node_ptr n : std::initializer_list<node_ptr>{source, grid, output, sink})
      add(n);
    for(auto& n : nodes)
      add(n);
    for(auto& n : fx)
      add(n);
    reconnect();
    cable(source, &source->out, grid, grid->in[kind].get());
    cable(output, output->root_outputs()[kind], sink, &sink->in);
    start();
  }
  ~rig() { g->clear(); }

  void add(node_ptr n)
  {
    n->prepare(e);
    g->add_node(n);
  }
  void cable(node_ptr a, outlet* out, node_ptr b, inlet* in)
  {
    g->connect(g->allocate_edge(immediate_glutton_connection{}, out, in, a, b));
  }
  void listen(int lane, lane_event e, node_ptr to, inlet* in)
  {
    auto& l = chain.lanes[lane];
    if(!l.event_node)
    {
      auto n = make_effect_events(lanes[lane]);
      nodes.push_back(n);
      add(n);
      l.event_node = n;
    }
    l.events[int(e)] = {std::move(to), in};
  }
  void reconnect()
  {
    auto previous = std::move(edges);
    edges.clear();
    connect(*g, chain, edges, previous);
    REQUIRE(edges.size() <= effect_chain::max_edges(chain.lanes.size()));
  }
  void start()
  {
    grid->start();
    for(auto& n : nodes)
      n->start();
    output->start();
  }

  token_request token() const { return token(0, frames); }
  token_request token(int begin, int end) const
  {
    constexpr double q = 4 * sixteenth;
    const int64_t from = date + begin;
    const int64_t to = date + end;
    token_request tk{
        ossia::time_value{from},
        ossia::time_value{to},
        ossia::time_value{1 << 30},
        ossia::time_value{begin},
        1.,
        time_signature{4, 4},
        480.};
    tk.start_sample = begin;
    tk.length_sample = end - begin;
    tk.musical_start_position = from / q;
    tk.musical_end_position = to / q;
    tk.musical_start_last_bar = std::floor(from / (4 * q)) * 4.;
    tk.musical_end_last_bar = std::floor(to / (4 * q)) * 4.;
    return tk;
  }

  void tick()
  {
    const auto tk = token();
    source->request(tk);
    sink->request(tk);
    const auto ask = [&](graph_node& n) {
      if(parts.empty())
        n.request(tk);
      for(const auto [from, to] : parts)
        n.request(token(from, to));
    };
    grid->begin_gates();
    ask(*grid);
    for(auto& n : nodes)
      ask(*n);
    ask(*output);
    for(std::size_t i = 0; i < fx.size(); i++)
    {
      request_gate scope{lanes[i]->gate};
      fx[i]->request(tk);
    }
    g->state(e);
    e.commit();
    date += frames;
  }
  void run_to(int64_t to)
  {
    while(date < to)
      tick();
  }
};

struct audio_rig : rig<audio_port, audio_inlet, audio_outlet>
{
  std::vector<double> heard[2];
  static double signal(int64_t t, int c) { return 0.5 + 0.1 * c + 0.0001 * (t % 977); }

  audio_rig(std::vector<effect_pattern> p, int count, bool parallel = false,
      int size = buffer)
      : rig{std::move(p), count, parallel, size}
  {
    source->f = [this](auto&, audio_outlet& out, const token_request& tk) {
      out->set_channels(2);
      for(int c = 0; c < 2; c++)
      {
        out->channel(c).resize(frames);
        for(int i = 0; i < frames; i++)
          out->channel(c)[i] = signal(tk.prev_date.impl + i, c);
      }
    };
    sink->f = [this](audio_inlet& in, auto&, const token_request&) {
      REQUIRE(in->channels() == 2);
      for(int c = 0; c < 2; c++)
        heard[c].insert(heard[c].end(), in->channel(c).begin(), in->channel(c).end());
    };
    for(auto& f : fx)
      gain(*f, 0.);
  }
  static void gain(fx_t& f, double g)
  {
    f.f = [g](audio_inlet& in, audio_outlet& out, const token_request&) {
      out->set_channels(in->channels());
      for(std::size_t c = 0; c < in->channels(); c++)
      {
        const int frames = in->channel(c).size();
        out->channel(c).resize(frames);
        for(int i = 0; i < frames; i++)
          out->channel(c)[i] = in->channel(c)[i] * g;
      }
    };
  }
};

struct midi_rig : rig<midi_port, midi_inlet, midi_outlet>
{
  std::vector<libremidi::ump> to_play;
  std::vector<event> heard;
  midi_rig(std::vector<effect_pattern> p, int count, bool parallel = false,
      int size = buffer)
      : rig{std::move(p), count, parallel, size}
  {
    source->f = [this](auto&, midi_outlet& out, const token_request& tk) {
      for(auto m : to_play)
      {
        m.timestamp -= tk.prev_date.impl;
        if(m.timestamp >= 0 && m.timestamp < frames)
          out->messages.push_back(m);
      }
    };
    sink->f = [this](midi_inlet& in, auto&, const token_request& tk) {
      for(auto& m : in->messages)
        heard.emplace_back(m.timestamp + tk.prev_date.impl, text(m));
    };
    for(auto& f : fx)
      transpose(*f, 12);
  }
  static void transpose(fx_t& f, int by)
  {
    f.f = [by](midi_inlet& in, midi_outlet& out, const token_request&) {
      for(auto m : in->messages)
      {
        m.data[0] += uint32_t(by) << 8;
        out->messages.push_back(m);
      }
    };
  }
};

struct value_rig : rig<value_port, value_inlet, value_outlet>
{
  std::vector<std::pair<int64_t, float>> to_play;
  std::vector<std::pair<int64_t, float>> heard;
  value_rig(std::vector<effect_pattern> p, int count, bool parallel = false,
      int size = buffer)
      : rig{std::move(p), count, parallel, size}
  {
    source->f = [this](auto&, value_outlet& out, const token_request& tk) {
      for(auto [t, v] : to_play)
        if(t >= tk.prev_date.impl && t < tk.date.impl)
          out->write_value(v, t - tk.prev_date.impl);
    };
    sink->f = [this](value_inlet& in, auto&, const token_request& tk) {
      for(auto& v : in->get_data())
        heard.emplace_back(
            v.timestamp + tk.prev_date.impl, ossia::convert<float>(v.value));
    };
    for(int i = 0; i < count; i++)
      add(*fx[i], 100.f * (i + 1));
  }
  using rig::add;
  static void add(fx_t& f, float by)
  {
    f.f = [by](value_inlet& in, value_outlet& out, const token_request&) {
      for(auto& v : in->get_data())
        out->write_value(ossia::convert<float>(v.value) + by, v.timestamp);
    };
  }
};

effect_pattern pattern(std::vector<effect_pattern::lane> lanes, int length = 4)
{
  effect_pattern p;
  p.length = length;
  p.lanes = std::move(lanes);
  return p;
}

constexpr int ramp = 96;
}
