#pragma once
#include <ossia/dataflow/audio_port.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/midi_port.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/math/safe_math.hpp>

#include <utility>
namespace ossia::nodes
{
class forward_node : public ossia::nonowning_graph_node
{
public:
  forward_node()
  {
    m_inlets.push_back(&audio_in);
    // m_inlets.push_back(&midi_in);
    m_outlets.push_back(&audio_out);
    // m_outlets.push_back(&midi_out);
  }

  [[nodiscard]] std::string label() const noexcept override { return "forward_node"; }
  void run(const token_request& t, exec_state_facade) noexcept override
  {
    // OPTIMIZEME : we copy the ins & outs of the token more
    // than necessary
    {
      ossia::audio_port& i = *audio_in;
      ossia::audio_port& o = *audio_out;
      if(!audio_out.has_gain)
      {
        o = i;
      }
      else
      {
        switch(i.channels())
        {
          case 0:
            return;

          case 1:
            process_audio_out_mono(i, audio_out);
            break;

          default:
            process_audio_out_general(i, audio_out);
            break;
        }
      }
    }
    // {
    //   auto i = midi_in.target<ossia::midi_port>();
    //   auto o = midi_out.target<ossia::midi_port>();
    //   o->messages = i->messages;
    // }
  }

  ossia::audio_inlet audio_in;
  // ossia::midi_inlet midi_in;
  ossia::audio_outlet audio_out;
  // ossia::midi_outlet midi_out;
};

class interval final : public forward_node
{
public:
  using forward_node::forward_node;

  ~interval()
  {
    if(m_inlets.size() == 4)
    {
      delete m_inlets[1];
      delete m_inlets[2];
      delete m_inlets[3];
      m_inlets.resize(1);
    }
  }
  [[nodiscard]] std::string label() const noexcept override { return "Interval"; }

  //! A gain ramp on what the interval plays: g0 until its date `from`, then
  //! towards g1 over the `to - from` it plays next, held after. Once begun
  //! it follows what is played, not the dates: a loop or a seek of the
  //! interval does not move it.
  struct fade_t
  {
    int64_t from{};
    int64_t length{1};
    double g0{1.};
    double g1{1.};
    //! How much of the ramp was played.
    int64_t pos{};
    bool active{};
    bool begun{};
  };
  void set_fade(time_value from, time_value to, double g0, double g1) noexcept
  {
    m_fade = {from.impl, std::max<int64_t>(to.impl - from.impl, 1), g0, g1, 0, true, false};
  }
  void clear_fade() noexcept { m_fade = {}; }
  [[nodiscard]] bool fading() const noexcept { return m_fade.active; }

  //! The ramp as it stands, and back: start() ends the ramp of a run, a run
  //! that carries on from another one takes it over.
  [[nodiscard]] const fade_t& fade() const noexcept { return m_fade; }
  void restore_fade(const fade_t& f) noexcept { m_fade = f; }

  //! A run ends at `date` with the ramp not begun: it begins as far into the
  //! run that carries on.
  void fade_run_ended(time_value date) noexcept
  {
    if(m_fade.active && !m_fade.begun && m_fade.from >= date.impl)
      m_fade.from -= date.impl;
  }

  //! The gain once the interval has played `more` from where it is.
  [[nodiscard]] double fade_gain(int64_t more = 0) const noexcept
  {
    if(!m_fade.active)
      return 1.;
    if(!m_fade.begun)
      return m_fade.g0;
    return gain_at_pos(double(m_fade.pos + more));
  }

  //! The gains at both ends of a buffer of the interval, which is then
  //! counted as played.
  std::pair<double, double> fade_span(const token_request& t) noexcept
  {
    if(!m_fade.active)
      return {1., 1.};
    const auto [p0, p1] = advance_fade(t);
    return {gain_at_pos(p0), gain_at_pos(p1)};
  }

  void run(const token_request& t, exec_state_facade f) noexcept override
  {
    // On the input: each token of a tick copies the whole of it.
    if(m_fade.active)
      apply_fade(t, f);
    forward_node::run(t, f);
    if(m_inlets.size() >= 4)
    {
      {
        ossia::value_port& vp = *m_inlets[1]->target<ossia::value_port>();
        if(auto& data = vp.get_data(); !data.empty())
        {
          tempo = ossia::convert<float>(data.back().value);
        }
      }
      {
        ossia::value_port& vp = *m_inlets[2]->target<ossia::value_port>();
        if(auto& data = vp.get_data(); !data.empty())
        {
          const float s = ossia::convert<float>(data.back().value);
          if(ossia::safe_isfinite(s) && s > no_speed && s < -no_speed)
            speed_override = s;
        }
      }
      {
        ossia::value_port& vp = *m_inlets[3]->target<ossia::value_port>();
        if(auto& data = vp.get_data(); !data.empty())
        {
          float seek_ms = ossia::convert<float>(data.back().value);
          seek = ossia::flicks_per_millisecond<double> * seek_ms;
        }
      }
    }
  }

  static const constexpr float no_tempo = -1000.f;
  static const constexpr float no_speed = -1000.f;
  float tempo{no_tempo};

private:
  fade_t m_fade;

  [[nodiscard]] double gain_at_pos(double pos) const noexcept
  {
    if(pos <= 0.)
      return m_fade.g0;
    if(pos >= double(m_fade.length))
      return m_fade.g1;
    return m_fade.g0 + (m_fade.g1 - m_fade.g0) * pos / double(m_fade.length);
  }

  //! Where in the ramp a buffer of the interval starts and ends; the buffer
  //! is then counted as played.
  std::pair<double, double> advance_fade(const token_request& t) noexcept
  {
    const int64_t d0 = t.prev_date.impl;
    const int64_t d1 = t.date.impl;
    if(!m_fade.begun)
    {
      if(d0 <= m_fade.from && m_fade.from < d1)
      {
        m_fade.begun = true;
        m_fade.pos = d0 - m_fade.from;
      }
      else
      {
        // Another run of the interval, or a buffer before the ramp.
        const double p = (d0 >= m_fade.from + m_fade.length) ? double(m_fade.length) : 0.;
        return {p, p};
      }
    }
    const int64_t p0 = m_fade.pos;
    m_fade.pos += d1 >= d0 ? d1 - d0 : d0 - d1;
    return {double(p0), double(m_fade.pos)};
  }

  void apply_fade(const token_request& t, exec_state_facade f) noexcept
  {
    const double ratio = f.modelToSamples();
    const int64_t start = t.physical_start(ratio);
    const int64_t n = t.physical_write_duration(ratio);
    const auto [p0, p1] = advance_fade(t);
    if(n <= 0)
      return;
    for(auto& chan : audio_in->get())
    {
      const int64_t end = std::min<int64_t>(start + n, int64_t(chan.size()));
      for(int64_t i = start; i < end; i++)
        chan[i] *= gain_at_pos(p0 + (p1 - p0) * double(i - start) / double(n));
    }
  }

public:

  //! Dimensionless rate multiplier written into the Speed inlet (m_inlets[2]).
  //! Latched like tempo: the last value written stays in effect.
  //! Consumed by time_interval::speed_override() as a multiplier on top of
  //! m_speed, so a phase-locked follower can trim the rate without touching
  //! BPM semantics.
  float speed_override{no_speed};
  int64_t seek{std::numeric_limits<int64_t>::min()};
};
class loop final : public forward_node
{
public:
  using forward_node::forward_node;
  [[nodiscard]] std::string label() const noexcept override { return "Loop"; }
};
class scenario final : public forward_node
{
public:
  using forward_node::forward_node;
  [[nodiscard]] std::string label() const noexcept override { return "Scenario"; }
};
}
