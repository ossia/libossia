#include "bridged_audio_parameter.hpp"

#include <ossia/dataflow/audio_port.hpp>

#include <algorithm>

namespace ossia
{

bridged_audio_input_parameter::bridged_audio_input_parameter(
    ossia::net::node_base& n, std::shared_ptr<audio_bridge> bridge, int max_block)
    : audio_parameter{n}
    , m_bridge{std::move(bridge)}
    , m_max_block{std::max(max_block, 1)}
{
  const int nch = m_bridge->channels();
  m_data.resize(nch);
  audio.resize(nch);
  for(int c = 0; c < nch; c++)
  {
    m_data[c].reserve(m_max_block);
    m_data[c].resize(m_max_block, 0.f);
    audio[c] = std::span<float>(m_data[c].data(), 0);
  }
}

bridged_audio_input_parameter::~bridged_audio_input_parameter() = default;

void bridged_audio_input_parameter::pre_tick(int frames)
{
  frames = std::clamp(frames, 0, m_max_block);
  float* ptrs[audio_ring::max_channels];
  const int nch = std::min((int)m_data.size(), audio_ring::max_channels);
  for(int c = 0; c < nch; c++)
  {
    ptrs[c] = m_data[c].data();
    audio[c] = std::span<float>(m_data[c].data(), frames);
  }
  m_bridge->read(std::span<float* const>(ptrs, nch), frames);
  if(auto t = m_bridge->tap())
    t->input(
        std::span<const float* const>(ptrs, nch), frames,
        m_bridge->buffered_seconds() + frames / m_bridge->reader_rate());
}

bridged_audio_output_parameter::bridged_audio_output_parameter(
    ossia::net::node_base& n, std::shared_ptr<audio_bridge> bridge, int max_block)
    : audio_parameter{n}
    , m_bridge{std::move(bridge)}
    , m_max_block{std::max(max_block, 1)}
{
  const int nch = std::min(m_bridge->channels(), audio_ring::max_channels);
  m_mix.resize(nch);
  for(auto& c : m_mix)
    c.resize(m_max_block, 0.f);
}

bridged_audio_output_parameter::~bridged_audio_output_parameter() = default;

void bridged_audio_output_parameter::push_value(const audio_port& port)
{
  const int nch = std::min((int)port.channels(), (int)m_mix.size());
  for(int c = 0; c < nch; c++)
  {
    auto& ch = port.channel(c);
    const int frames = std::min((int)ch.size(), m_max_block);
    auto dst = m_mix[c].data();
    for(int i = 0; i < frames; i++)
      dst[i] += float(ch[i] * m_gain);
    m_written = std::max(m_written, frames);
  }
}

void bridged_audio_output_parameter::post_tick(int frames)
{
  frames = std::clamp(frames, 0, m_max_block);
  if(frames == 0)
    return;
  const int nch = (int)m_mix.size();
  float* ptrs[audio_ring::max_channels];
  for(int c = 0; c < nch; c++)
    ptrs[c] = m_mix[c].data();
  bool sound = m_written > 0;
  if(auto t = m_bridge->tap())
  {
    t->output(std::span<float* const>(ptrs, nch), frames);
    sound = true;
  }
  if(sound)
    m_bridge->write(
        std::span<const float* const>(const_cast<const float* const*>(ptrs), nch), frames);
  else
    m_bridge->write(std::span<const float* const>{}, frames);
  const int used = std::max(frames, m_written);
  for(int c = 0; c < nch; c++)
    std::fill_n(m_mix[c].data(), used, 0.f);
  m_written = 0;
}

}
