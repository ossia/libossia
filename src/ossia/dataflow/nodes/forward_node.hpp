#pragma once
#include <ossia/dataflow/audio_port.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/midi_port.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/math/safe_math.hpp>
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

  //! A gain ramp over the interval's own dates, from `from` (at gain g0) to
  //! `to` (at gain g1), held after: fades in and out of what it plays.
  void set_fade(time_value from, time_value to, double g0, double g1) noexcept
  {
    m_fade = {from.impl, std::max(to.impl, from.impl + 1), g0, g1, true};
  }
  void clear_fade() noexcept { m_fade = {}; }
  [[nodiscard]] bool fading() const noexcept { return m_fade.active; }

  void run(const token_request& t, exec_state_facade f) noexcept override
  {
    forward_node::run(t, f);
    if(m_fade.active)
      apply_fade(t, f);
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
  struct fade_t
  {
    int64_t from{};
    int64_t to{};
    double g0{1.};
    double g1{1.};
    bool active{};
  } m_fade;

  void apply_fade(const token_request& t, exec_state_facade f) noexcept
  {
    const double ratio = f.modelToSamples();
    const int64_t start = t.physical_start(ratio);
    const int64_t n = t.physical_write_duration(ratio);
    if(n <= 0)
      return;
    const double d0 = double(t.prev_date.impl);
    const double d1 = double(t.date.impl);
    const auto gain_at = [this](double d) {
      if(d <= m_fade.from)
        return m_fade.g0;
      if(d >= m_fade.to)
        return m_fade.g1;
      return m_fade.g0
             + (m_fade.g1 - m_fade.g0) * (d - m_fade.from) / double(m_fade.to - m_fade.from);
    };
    for(auto& chan : audio_out->get())
    {
      const int64_t end = std::min<int64_t>(start + n, int64_t(chan.size()));
      for(int64_t i = start; i < end; i++)
        chan[i] *= gain_at(d0 + (d1 - d0) * double(i - start) / double(n));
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
