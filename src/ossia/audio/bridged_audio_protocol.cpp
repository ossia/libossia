#include "bridged_audio_protocol.hpp"

#include <algorithm>

namespace ossia
{

bridged_audio_protocol::bridged_audio_protocol() = default;
bridged_audio_protocol::~bridged_audio_protocol() = default;

void bridged_audio_protocol::prepare(
    int inputs, int outputs, double device_rate, int device_max_block,
    double engine_rate, int engine_max_block, const audio_bridge_config& conf)
{
  m_inputs = std::clamp(inputs, 0, audio_ring::max_channels);
  m_outputs = std::clamp(outputs, 0, audio_ring::max_channels);
  m_engine_max_block = std::max(engine_max_block, 1);
  m_device_max_block = std::max(device_max_block, 1);

  m_in = std::make_shared<audio_bridge>();
  m_in->prepare(
      m_inputs, device_rate, engine_rate, m_device_max_block, m_engine_max_block, conf);
  m_out = std::make_shared<audio_bridge>();
  m_out->prepare(
      m_outputs, engine_rate, device_rate, m_engine_max_block, m_device_max_block, conf);

  m_in_storage.assign(std::size_t(m_inputs) * m_engine_max_block, 0.f);
  m_out_storage.assign(std::size_t(m_outputs) * m_engine_max_block, 0.f);
  m_in_ptrs.resize(m_inputs);
  m_out_ptrs.resize(m_outputs);
  for(int c = 0; c < m_inputs; c++)
    m_in_ptrs[c] = m_in_storage.data() + std::size_t(c) * m_engine_max_block;
  for(int c = 0; c < m_outputs; c++)
    m_out_ptrs[c] = m_out_storage.data() + std::size_t(c) * m_engine_max_block;
  m_dev_ptrs.resize(std::max(m_inputs, m_outputs));
  m_last_frames = 0;
}

void bridged_audio_protocol::device_tick(const audio_tick_state& st)
{
  if(!m_in || !m_out)
    return;
  const int frames = int(st.frames);

  if(m_inputs > 0)
  {
    const int n = std::min(int(st.n_in), m_inputs);
    for(int c = 0; c < m_inputs; c++)
      m_dev_ptrs[c] = c < n ? const_cast<float*>(st.inputs[c]) : nullptr;
    m_in->write(
        std::span<const float* const>(m_dev_ptrs.data(), m_inputs), frames);
  }

  const int n_out = int(st.n_out);
  if(n_out > 0)
  {
    for(int c = 0; c < n_out; c++)
      m_dev_ptrs[c] = c < m_outputs ? st.outputs[c] : nullptr;
    for(int c = m_outputs; c < n_out; c++)
      std::fill_n(st.outputs[c], frames, 0.f);
    m_out->read(
        std::span<float* const>(m_dev_ptrs.data(), std::min(n_out, m_outputs)), frames);
  }
}

void bridged_audio_protocol::set_engine_rate(double rate) noexcept
{
  if(m_in)
    m_in->set_reader_rate(rate);
  if(m_out)
    m_out->set_writer_rate(rate);
}

void bridged_audio_protocol::update_engine_rate() noexcept
{
  if(!m_rate_source)
    return;
  const int r = m_rate_source->load(std::memory_order_relaxed);
  if(r > 0 && r != m_engine_rate)
  {
    m_engine_rate = r;
    set_engine_rate(r);
  }
}

void bridged_audio_protocol::pre_tick(std::size_t frames)
{
  update_engine_rate();
  if(!m_in)
    return;
  const int n = std::clamp(int(frames), 0, m_engine_max_block);
  m_in->read(std::span<float* const>(m_in_ptrs.data(), m_in_ptrs.size()), n);

  audio_tick_state st{
      m_in_ptrs.data(), m_out_ptrs.data(), m_inputs, m_outputs, uint64_t(n), 0.};
  setup_buffers(st);
  m_last_frames = n;
  if(auto t = m_in->tap())
    t->input(
        std::span<const float* const>(
            const_cast<const float* const*>(m_in_ptrs.data()), m_in_ptrs.size()),
        n, m_in->buffered_seconds() + n / m_in->reader_rate());
}

void bridged_audio_protocol::post_tick(std::size_t)
{
  if(!m_in)
    update_engine_rate();
  if(!m_out || m_last_frames <= 0)
    return;
  if(auto t = m_out->tap())
    t->output(std::span<float* const>(m_out_ptrs.data(), m_out_ptrs.size()), m_last_frames);
  m_out->write(
      std::span<const float* const>(
          const_cast<const float* const*>(m_out_ptrs.data()), m_out_ptrs.size()),
      m_last_frames);
}

}
