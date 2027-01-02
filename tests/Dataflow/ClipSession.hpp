#pragma once
// A scenario of clips launched by hand, played with its graph buffer by buffer,
// and what each clip puts out.
#include <ossia/detail/config.hpp>

#include <ossia/dataflow/exec_state_facade.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_static.hpp>
#include <ossia/dataflow/graph_edge.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/nodes/midi.hpp>
#include <ossia/dataflow/nodes/sound_mmap.hpp>
#include <ossia/dataflow/nodes/sound_ref.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include "include_catch.hpp"

#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace clip_session
{
using namespace ossia;

inline constexpr int rate = 48000;
inline constexpr int64_t sample = flicks_per_second<int64_t> / rate;
inline constexpr int frames = 512;

constexpr ossia::time_value samples(int64_t n)
{
  return ossia::time_value{n * sample};
}

//! Aperiodic, never zero: two places of the file cannot be mistaken.
inline audio_array make_sound(int64_t length)
{
  audio_array arr;
  arr.resize(1);
  arr[0].resize(length);
  uint32_t x = 12345;
  for(int64_t i = 0; i < length; i++)
  {
    x = x * 1664525u + 1013904223u;
    const double noise = double(x >> 8) / double(1 << 24);
    arr[0][i] = float(0.3 * std::sin(i * 0.05) + 0.2 * noise + 0.31);
  }
  return arr;
}

inline std::shared_ptr<nodes::sound_ref>
make_sound_node(const audio_array& data, audio_stretch_mode mode, double tempo)
{
  auto n = std::make_shared<nodes::sound_ref>();
  n->set_sound(data);
  n->m_sampler.m_dataSampleRate = rate;
  n->m_resampler.reset(0, mode, 1, rate);
  n->set_native_tempo(tempo);
  return n;
}

//! The same sound as a file of 32-bit floats
inline std::vector<char> make_wav(const audio_array& data)
{
  std::vector<char> res;
  const auto put = [&](auto v) {
    const auto* p = reinterpret_cast<const char*>(&v);
    res.insert(res.end(), p, p + sizeof(v));
  };
  const auto tag = [&](const char* t) { res.insert(res.end(), t, t + 4); };
  const uint32_t bytes = uint32_t(data[0].size() * sizeof(float));
  tag("RIFF");
  put(uint32_t(36 + bytes));
  tag("WAVE");
  tag("fmt ");
  put(uint32_t(16));
  put(uint16_t(3));
  put(uint16_t(1));
  put(uint32_t(rate));
  put(uint32_t(rate * sizeof(float)));
  put(uint16_t(sizeof(float)));
  put(uint16_t(32));
  tag("data");
  put(bytes);
  const auto* p = reinterpret_cast<const char*>(data[0].data());
  res.insert(res.end(), p, p + bytes);
  return res;
}

//! What the audio thread asked to have prepared, until run() does it.
struct spare_queue
{
  static inline std::vector<std::shared_ptr<stretcher_spare>> queue;
  static inline bool full{};
  static bool post(const std::shared_ptr<stretcher_spare>& s) noexcept
  {
    if(full || queue.size() == queue.capacity())
      return false;
    queue.push_back(s);
    return true;
  }
  static void run()
  {
    for(auto& s : queue)
      s->run();
    queue.clear();
  }
  static void reset()
  {
    queue.clear();
    queue.reserve(1024);
    full = false;
  }
};

//! `wav` has to outlive the node.
inline std::shared_ptr<nodes::sound_mmap>
make_mapped_node(const std::vector<char>& wav, audio_stretch_mode mode, double tempo)
{
  auto n = std::make_shared<nodes::sound_mmap>();
  n->set_sound(drwav_handle{wav.data(), wav.size()});
  n->m_resampler.reset(0, mode, 1, rate);
  n->set_native_tempo(tempo);
  return n;
}

struct value_sink final : nonowning_graph_node
{
  value_inlet in;
  std::vector<std::pair<int64_t, ossia::value>> out;
  int64_t now{};
  value_sink() { m_inlets.push_back(&in); }
  std::string label() const noexcept override { return "value_sink"; }
  void run(const token_request&, exec_state_facade e) noexcept override
  {
    for(const auto& v : in->get_data())
      out.emplace_back(now + v.timestamp, v.value);
    now += e.bufferSize();
  }
};

struct audio_sink final : nonowning_graph_node
{
  audio_inlet in;
  std::vector<double> out;
  audio_sink() { m_inlets.push_back(&in); }
  std::string label() const noexcept override { return "audio_sink"; }
  void run(const token_request&, exec_state_facade e) noexcept override
  {
    for(int i = 0; i < e.bufferSize(); i++)
      out.push_back(
          in->channels() > 0 && i < int(in->channel(0).size()) ? in->channel(0)[i] : 0.);
  }
};

struct midi_sink final : nonowning_graph_node
{
  midi_inlet in;
  struct event
  {
    int64_t date;
    bool on;
    int note;
    bool operator==(const event&) const = default;
  };
  std::vector<event> out;
  int64_t now{};
  midi_sink() { m_inlets.push_back(&in); }
  std::string label() const noexcept override { return "midi_sink"; }
  void run(const token_request&, exec_state_facade e) noexcept override
  {
    for(const auto& m : in->messages)
      out.push_back(
          {now + m.timestamp,
           cmidi2_ump_get_status_code(m.data) == CMIDI2_STATUS_NOTE_ON,
           int(cmidi2_ump_get_midi2_note_note(m.data))});
    now += e.bufferSize();
  }
};

//! A feedback delay: what it holds rings on whatever plays into it.
struct delay_node final : nonowning_graph_node
{
  static constexpr int length = 700;
  audio_inlet in;
  audio_outlet out;
  std::array<double, length> line{};
  int pos{};
  delay_node()
  {
    m_inlets.push_back(&in);
    m_outlets.push_back(&out);
  }
  std::string label() const noexcept override { return "delay"; }
  double process(double x)
  {
    const double y = line[pos];
    line[pos] = x + 0.5 * y;
    pos = (pos + 1) % length;
    return y;
  }
  void run(const token_request& tk, exec_state_facade e) noexcept override
  {
    const auto [start, n] = e.timings(tk);
    out->set_channels(1);
    out->channel(0).resize(e.bufferSize());
    for(int64_t i = start; i < start + n; i++)
      out->channel(0)[i] = process(
          in->channels() > 0 && i < int64_t(in->channel(0).size()) ? in->channel(0)[i]
                                                                   : 0.);
  }
};

//! A scenario played with its graph, in buffers of any size. Too large for the
//! stack.
struct session
{
  execution_state e;
  tc_graph g;
  std::shared_ptr<time_sync> root_start = std::make_shared<time_sync>();
  std::shared_ptr<time_sync> root_end = std::make_shared<time_sync>();
  std::shared_ptr<time_interval> root;
  std::shared_ptr<scenario> sc = std::make_shared<scenario>();
  std::vector<node_ptr> sinks;
  int64_t now{};

  session()
  {
    e.bufferSize = frames;
    e.sampleRate = rate;
    e.modelToSamplesRatio = rate / flicks_per_second<double>;
    e.samplesToModelRatio = flicks_per_second<double> / rate;
    const auto length = samples(100 * rate);
    root = time_interval::create(
        {}, *add_event(*root_start), *add_event(*root_end), length, length, length);
    root->set_time_signature_map(
        time_signature_map{{ossia::time_value{}, time_signature{4, 4}}});
    root->set_quarter_duration(samples(rate / 2).impl);
    root->add_time_process(sc);
    add_node(root->node);
    add_node(sc->node);
  }

  void add_node(const node_ptr& n)
  {
    n->prepare(e);
    g.add_node(n);
  }

  static std::shared_ptr<time_event> add_event(time_sync& sync)
  {
    auto ev = std::make_shared<time_event>(
        time_event::exec_callback{}, sync, expressions::make_expression_true());
    sync.insert(sync.get_time_events().end(), ev);
    return ev;
  }

  //! An interval that only plays when launched.
  time_interval& add_interval(int64_t duration = 50 * rate)
  {
    auto start = std::make_shared<time_sync>();
    start->set_start(true);
    start->set_expression(expressions::make_expression_false());
    sc->add_time_sync(start);
    auto end = std::make_shared<time_sync>();
    sc->add_time_sync(end);
    const auto length = samples(duration);
    auto itv = time_interval::create(
        {}, *add_event(*start), *add_event(*end), length, length, length);
    sc->add_time_interval(itv);
    add_node(itv->node);
    return *itv;
  }

  void connect(node_ptr a, outlet& out, node_ptr b, inlet& in)
  {
    g.connect(g.allocate_edge(immediate_glutton_connection{}, &out, &in, a, b));
  }

  struct clip
  {
    time_interval* itv;
    std::shared_ptr<audio_sink> sink;
  };
  template <typename Sound>
  clip add_clip(std::shared_ptr<Sound> snd, std::shared_ptr<delay_node> fx = {})
  {
    auto& itv = add_interval();
    add_node(snd);
    itv.add_time_process(std::make_shared<sound_process>(snd));
    auto sink = std::make_shared<audio_sink>();
    add_node(sink);
    sinks.push_back(sink);
    auto& snd_out = static_cast<audio_outlet&>(*snd->root_outputs()[0]);
    auto& itv_in = static_cast<nodes::interval&>(*itv.node).audio_in;
    if(fx)
    {
      add_node(fx);
      itv.add_time_process(std::make_shared<node_process>(fx));
      connect(snd, snd_out, fx, fx->in);
      connect(fx, fx->out, itv.node, itv_in);
    }
    else
    {
      connect(snd, snd_out, itv.node, itv_in);
    }
    connect(
        itv.node, static_cast<nodes::interval&>(*itv.node).audio_out, sink, sink->in);
    return {&itv, sink};
  }

  //! A clip that holds a scenario, whose first interval starts with it and
  //! holds the sound.
  clip add_nested_clip(std::shared_ptr<nodes::sound_ref> snd)
  {
    auto& outer = add_interval();
    auto inner = std::make_shared<scenario>();
    add_node(inner->node);
    auto end = std::make_shared<time_sync>();
    inner->add_time_sync(end);
    const auto length = samples(50 * rate);
    auto itv = time_interval::create(
        {}, *add_event(*inner->get_start_time_sync()), *add_event(*end), length, length,
        length);
    inner->add_time_interval(itv);
    outer.add_time_process(inner);
    add_node(itv->node);
    add_node(snd);
    itv->add_time_process(std::make_shared<sound_process>(snd));
    auto sink = std::make_shared<audio_sink>();
    add_node(sink);
    sinks.push_back(sink);
    connect(snd, snd->audio_out, sink, sink->in);
    return {&outer, sink};
  }

  //! A clip that plays a process with one value outlet
  template <typename Process>
  std::shared_ptr<value_sink> add_values(time_interval& itv, node_ptr n)
  {
    add_node(n);
    itv.add_time_process(std::make_shared<Process>(n));
    auto sink = std::make_shared<value_sink>();
    add_node(sink);
    sinks.push_back(sink);
    connect(n, *n->root_outputs()[0], sink, sink->in);
    return sink;
  }

  void start() { root->start(); }

  //! For a MIDI clip
  std::shared_ptr<midi_sink>
  add_midi(time_interval& itv, std::shared_ptr<nodes::midi> midi)
  {
    add_node(midi);
    itv.add_time_process(std::make_shared<nodes::midi_node_process>(midi));
    auto sink = std::make_shared<midi_sink>();
    add_node(sink);
    sinks.push_back(sink);
    connect(midi, *midi->root_outputs()[0], sink, sink->in);
    return sink;
  }

  void tick(int n = frames)
  {
    e.bufferSize = n;
    e.begin_tick();
    root->tick_offset(samples(n), ossia::time_value{}, token_request{}, 0, n);
    token_request tk{};
    tk.date = samples(n);
    tk.start_sample = 0;
    tk.length_sample = n;
    for(auto& s : sinks)
      s->request(tk);
    g.state(e);
    e.commit();
    now += n;
  }
  void tick_to(int64_t date)
  {
    while(now < date)
      tick();
  }

  void launch(time_interval& itv, int64_t date)
  {
    REQUIRE(sc->request_start_interval_at(itv, samples(date)));
  }
  void stop(time_interval& itv, int64_t date)
  {
    REQUIRE(sc->request_stop_interval_at(itv, samples(date)));
  }
};

//! The first sample that differs, or -1.
inline int64_t first_difference(const std::vector<double>& a, const std::vector<double>& b)
{
  if(a.size() != b.size())
    return 0;
  for(std::size_t i = 0; i < a.size(); i++)
    if(a[i] != b[i])
      return int64_t(i);
  return -1;
}

//! The first `length` samples, played by a clip that is then cut: the sound
//! nodes fade out over what they play of the buffer the cut is in.
inline std::vector<double> cut(const audio_array& sound, int length)
{
  audio_channel res(sound[0].begin(), sound[0].begin() + length);
  snd::do_fade(false, true, res, 0, length);
  return {res.begin(), res.end()};
}

struct sound_mode
{
  const char* name;
  audio_stretch_mode mode;
  double tempo;
};
inline constexpr sound_mode sound_modes[]{
    {"raw", audio_stretch_mode::None, 120.},
    {"repitch", audio_stretch_mode::Repitch, 97.},
    {"rubberband", audio_stretch_mode::RubberBandStandard, 97.},
    {"rubberband hq", audio_stretch_mode::RubberBandStandardHQ, 97.}};
}
