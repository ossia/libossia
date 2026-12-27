#pragma once
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/nodes/sound.hpp>
#include <ossia/dataflow/nodes/sound_sampler.hpp>
#include <ossia/dataflow/nodes/sound_utils.hpp>

namespace ossia::nodes
{
class sound_ref final : public ossia::sound_node
{
public:
  sound_ref() { m_outlets.push_back(&audio_out); }

  ~sound_ref() = default;

  [[nodiscard]] std::string label() const noexcept override { return "sound_ref"; }

  void transport(time_value date) override { m_sampler.transport(date); }

  void transport(time_value date, const ossia::tick_transport_info& info) override
  {
    m_sampler.transport(date, info);
  }

  void set_start(std::size_t v) { m_sampler.set_start(v); }

  void set_upmix(std::size_t v) { m_sampler.set_upmix(v); }

  // Used for testing only
  void set_sound(audio_array data) { m_sampler.set_sound(std::move(data)); }

  void set_sound(const audio_handle& hdl, int channels, int sampleRate)
  {
    m_sampler.set_sound(hdl, channels, sampleRate);
  }

  //! See sound_processing_info::prepare_start()
  void prepare_start(
      double timeline_tempo, ossia::exec_state_facade e, time_value from = {})
  {
    m_sampler.refresh();
    if(m_sampler.channels())
      sound_processing_info::prepare_start(
          m_sampler, timeline_tempo, e, int(m_sampler.m_dataSampleRate), from);
  }

  void run(const ossia::token_request& t, ossia::exec_state_facade e) noexcept override
  {
    read_file_inlet();
    return m_sampler.run(t, e);
  }

  ossia::audio_outlet audio_out;
  sound_sampler m_sampler{this, &audio_out.data};
};
}
