#pragma once
// A note rack in a graph, with pads made of functions.

#include "EffectLanesRig.hpp"

#include <ossia/dataflow/nodes/note_rack.hpp>

#include <map>

namespace
{
//! 5 ms at 48 kHz
constexpr int fade = 240;

struct rack_rig
{
  using voice = lambda_node<midi_inlet, audio_outlet>;
  using arp = lambda_node<midi_inlet, midi_outlet>;
  using value = lambda_node<midi_inlet, value_outlet>;

  struct pad
  {
    std::shared_ptr<rack_pad> state;
    rack_pad::settings settings{};
    uint32_t graph{};
    uint8_t note{};
    uint8_t last{};
    bool enabled{true};
    std::vector<int> cuts;

    std::shared_ptr<voice> sound;
    std::shared_ptr<arp> notes;
    std::shared_ptr<value> values;
    std::array<std::shared_ptr<effect_node>, 3> mixes;
    std::array<edge_ptr, 3> edges;
    //! What the graph received
    std::vector<event> received;
    rack_event_outlets events;
    std::vector<std::shared_ptr<lambda_node<value_inlet, value_outlet>>> listeners;
    //! What it was told, by kind
    std::array<std::vector<std::pair<int64_t, ossia::value>>, rack_event_count> said;

    std::vector<std::pair<int64_t, float>> numbers(rack_event e) const
    {
      std::vector<std::pair<int64_t, float>> res;
      for(auto& [t, v] : said[int(e)])
        res.emplace_back(t, ossia::convert<float>(v));
      return res;
    }
    std::vector<int64_t> dates(rack_event e) const
    {
      std::vector<int64_t> res;
      for(auto& [t, v] : said[int(e)])
        res.push_back(t);
      return res;
    }
    bool sounding{};
    double level{0.5};
  };

  const int frames;
  execution_state e;
  std::shared_ptr<graph_interface> g;
  std::shared_ptr<lambda_node<midi_inlet, midi_outlet>> source
      = std::make_shared<lambda_node<midi_inlet, midi_outlet>>();
  std::shared_ptr<lambda_node<audio_inlet, audio_outlet>> audio
      = std::make_shared<lambda_node<audio_inlet, audio_outlet>>();
  std::shared_ptr<lambda_node<midi_inlet, midi_outlet>> midi
      = std::make_shared<lambda_node<midi_inlet, midi_outlet>>();
  std::shared_ptr<lambda_node<value_inlet, value_outlet>> values
      = std::make_shared<lambda_node<value_inlet, value_outlet>>();
  std::shared_ptr<note_rack_node> rack = std::make_shared<note_rack_node>();
  //! In the order of the rack
  std::vector<std::shared_ptr<pad>> pads;
  uint32_t next_graph{1};
  int64_t date{};

  //! The parts of the next buffers that the rack is asked for, all of it if none
  std::vector<std::pair<int, int>> parts;

  std::vector<libremidi::ump> to_play;
  //! What makes notes in a pad also gives the All Notes Off and All Sound Off
  bool passes_silences{};
  std::vector<double> heard;
  std::vector<event> notes_heard;
  std::vector<std::pair<int64_t, float>> values_heard;

  explicit rack_rig(int f = buffer)
      : frames{f}
      , g{make_graph({})}
  {
    e.bufferSize = frames;
    e.sampleRate = 48000;
    e.modelToSamplesRatio = 1.;
    e.samplesToModelRatio = 1.;
    source->f = [this](auto&, midi_outlet& out, const token_request& tk) {
      for(auto m : to_play)
      {
        m.timestamp -= tk.prev_date.impl;
        if(m.timestamp >= 0 && m.timestamp < frames)
          out->messages.push_back(m);
      }
    };
    audio->f = [this](audio_inlet& in, auto&, const token_request&) {
      const auto at = heard.size();
      heard.resize(at + frames);
      if(in->channels() > 0)
        std::copy_n(in->channel(0).begin(), frames, heard.begin() + at);
    };
    midi->f = [this](midi_inlet& in, auto&, const token_request& tk) {
      for(auto& m : in->messages)
        notes_heard.emplace_back(m.timestamp + tk.prev_date.impl, text(m));
    };
    values->f = [this](value_inlet& in, auto&, const token_request& tk) {
      for(auto& v : in->get_data())
        values_heard.emplace_back(
            v.timestamp + tk.prev_date.impl, ossia::convert<float>(v.value));
    };
    for(node_ptr n : std::initializer_list<node_ptr>{source, rack, audio, midi, values})
      add(n);
    g->connect(g->allocate_edge(
        immediate_glutton_connection{}, &source->out, &rack->in, source, rack));
    rack->start();
  }
  ~rack_rig() { g->clear(); }

  void add(node_ptr n)
  {
    n->prepare(e);
    g->add_node(std::move(n));
  }

  //! Sounds at a constant level from a note on until it is told to stop: it
  //! rings whatever the note offs.
  void make_graph_of(pad& p)
  {
    p.graph = next_graph++;
    p.sounding = false;
    p.sound = std::make_shared<voice>();
    p.sound->f = [this, &p](midi_inlet& in, audio_outlet& out, const token_request& tk) {
      out->set_channels(1);
      auto& c = out->channel(0);
      c.resize(frames);
      std::size_t next = 0;
      for(int i = 0; i < frames; i++)
      {
        for(; next < in->messages.size() && in->messages[next].timestamp <= i; next++)
        {
          const auto t = text(in->messages[next]);
          p.received.emplace_back(i + tk.prev_date.impl, t);
          if(t.starts_with("on"))
            p.sounding = true;
          else if(t == "cc 120")
            p.sounding = false;
        }
        c[i] = p.sounding ? p.level : 0.;
      }
    };
    p.notes = std::make_shared<arp>();
    p.notes->f = [this](midi_inlet& in, midi_outlet& out, const token_request&) {
      for(auto m : in->messages)
        if(((m.data[0] >> 20) & 0xF) == 0x9
           || (passes_silences && step_detail::silenced_channel(m) >= 0))
          out->messages.push_back(m);
    };
    p.values = std::make_shared<value>();
    p.values->f = [n = 0](midi_inlet& in, value_outlet& out, const token_request&) mutable {
      for(auto& m : in->messages)
        if(((m.data[0] >> 20) & 0xF) == 0x9)
          out->write_value(float(++n), m.timestamp);
    };
    add(p.sound);
    add(p.notes);
    add(p.values);
  }

  void connect(node_ptr a, outlet* out, node_ptr b, inlet* in)
  {
    g->connect(g->allocate_edge(immediate_glutton_connection{}, out, in, a, b));
  }

  void connect_graph_of(pad& p)
  {
    connect(rack, &p.state->out, p.sound, &p.sound->in);
    connect(rack, &p.state->out, p.notes, &p.notes->in);
    connect(rack, &p.state->out, p.values, &p.values->in);
    connect(p.sound, &p.sound->out, p.mixes[0], p.mixes[0]->root_inputs()[0]);
    connect(p.notes, &p.notes->out, p.mixes[1], p.mixes[1]->root_inputs()[0]);
    connect(p.values, &p.values->out, p.mixes[2], p.mixes[2]->root_inputs()[0]);
  }

  std::shared_ptr<pad> add_pad(uint8_t note, bool with_graph = true)
  {
    auto p = std::make_shared<pad>();
    p->state = std::make_shared<rack_pad>(int32_t(pads.size()));
    p->note = note;
    p->settings.sends = 60;
    pads.push_back(p);
    if(!with_graph)
    {
      update();
      return p;
    }
    make_graph_of(*p);
    for(int k = 0; k < 3; k++)
    {
      p->mixes[k] = make_rack_mix(
          std::array<int, 3>{audio_port::which, midi_port::which, value_port::which}[k],
          p->state);
      add(p->mixes[k]);
      g->connect(g->allocate_edge(
          dependency_connection{}, outlet_ptr{}, inlet_ptr{}, rack, p->mixes[k]));
    }
    connect(p->mixes[0], p->mixes[0]->root_outputs()[0], audio, &audio->in);
    connect(p->mixes[1], p->mixes[1]->root_outputs()[0], midi, &midi->in);
    connect(p->mixes[2], p->mixes[2]->root_outputs()[0], values, &values->in);
    update();
    connect_graph_of(*p);
    return p;
  }

  void listen(pad& p, std::initializer_list<rack_event> kinds)
  {
    for(auto k : kinds)
      p.events[int(k)] = make_rack_event_outlet();
    update();
    for(auto k : kinds)
    {
      auto n = std::make_shared<lambda_node<value_inlet, value_outlet>>();
      n->f = [&to = p.said[int(k)]](value_inlet& in, auto&, const token_request& tk) {
        for(auto& v : in->get_data())
          to.emplace_back(v.timestamp + tk.prev_date.impl, v.value);
      };
      add(n);
      connect(rack, p.events[int(k)].get(), n, &n->in);
      p.listeners.push_back(std::move(n));
    }
  }

  void replace_graph(pad& p)
  {
    for(node_ptr n : std::initializer_list<node_ptr>{p.sound, p.notes, p.values})
      g->remove_node(n);
    make_graph_of(p);
    update();
    connect_graph_of(p);
  }

  //! As a document does after an edit
  void update()
  {
    note_rack_node::layout l;
    for(auto& p : pads)
    {
      note_rack_node::layout::entry x{
          .pad = p->state,
          .settings = p->settings,
          .graph = p->graph,
          .note = p->note,
          .last_note = p->last,
          .enabled = p->enabled};
      for(int c : p->cuts)
        x.cuts.set(c);
      x.events = p->events;
      l.pads.push_back(std::move(x));
    }
    l.finish();
    rack->replace(l);
  }

  void tick()
  {
    const int64_t to = date + frames;
    token_request tk{
        ossia::time_value{date},
        ossia::time_value{to},
        ossia::time_value{1 << 30},
        ossia::time_value{0},
        1.,
        time_signature{4, 4},
        120.};
    const auto ask = [&](graph_node& n) {
      if(parts.empty())
        n.request(tk);
      for(const auto [from, end] : parts)
      {
        auto part = tk;
        part.prev_date = ossia::time_value{date + from};
        part.date = ossia::time_value{date + end};
        part.offset = ossia::time_value{from};
        part.start_sample = from;
        part.length_sample = end - from;
        n.request(part);
      }
    };
    rack->begin_gates();
    source->request(tk);
    ask(*rack);
    for(auto& p : pads)
    {
      if(!p->sound)
        continue;
      p->sound->request(tk);
      p->notes->request(tk);
      p->values->request(tk);
      for(auto& m : p->mixes)
        ask(*m);
      for(auto& n : p->listeners)
        n->request(tk);
    }
    audio->request(tk);
    midi->request(tk);
    values->request(tk);
    g->state(e);
    e.commit();
    date = to;
  }
  void run_to(int64_t to)
  {
    while(date < to)
      tick();
  }
};
}
