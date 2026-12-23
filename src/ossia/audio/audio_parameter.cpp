#include "audio_parameter.hpp"

#include "audio_protocol.hpp"

#include <ossia/dataflow/data.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/telemetry.hpp>
#include <ossia/detail/math.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/math/safe_math.hpp>
#include <ossia/network/common/complex_type.hpp>

#include <algorithm>
#include <array>
#include <utility>

namespace ossia
{

audio_parameter::audio_parameter(net::node_base& n)
    : ossia::net::parameter_base{n}
{
  m_type = parameter_type::AUDIO;
}

audio_parameter::~audio_parameter() = default;

void audio_parameter::clone_value(audio_vector& res_vec) const
{
  {
    int orig_dst_size = res_vec.size();
    if(orig_dst_size < audio.size())
    {
      ossia::audio_buffer_pool::set_channels(res_vec, audio.size());

      for(std::size_t chan = orig_dst_size; chan < res_vec.size(); chan++)
      {
        res_vec[chan].clear();
      }
    }
  }

  auto min_chan = std::min(res_vec.size(), audio.size());
  for(std::size_t chan = 0; chan < min_chan; chan++)
  {
    auto& src = audio[chan];
    auto& res = res_vec[chan];
    const auto g = read_ramp(chan);

    // Not past the part of the buffer that the graph runs.
    const std::size_t N
        = m_in_buffer ? std::min(src.size(), m_read_frames) : src.size();

    if(res.size() < N)
      res.resize(N);

    for(std::size_t i = 0; i < N; i++)
      res[i] += double(src[i]) * g(i);
  }
}

int audio_parameter::hardware_channel(std::size_t chan) const noexcept
{
  return int(chan);
}

double audio_parameter::read_gain(std::size_t chan) const noexcept
{
  double g = stage == gain_stage::pull ? gain() : 1.;
  if(upstream)
    g *= upstream->gain();
  if(hardware_inputs)
    if(const int c = hardware_channel(chan); ossia::valid_index(c, *hardware_inputs))
      if(const auto* trim = (*hardware_inputs)[c]; trim && trim != this)
        g *= trim->gain();
  return g;
}

auto audio_parameter::read_ramp(std::size_t chan) const noexcept -> sample_gain
{
  if(!m_in_buffer)
    return {read_gain(chan), 0.};
  const bool trimmed = hardware_inputs && ossia::valid_index(chan, *hardware_inputs);
  return over((trimmed ? (*hardware_inputs)[chan] : this)->m_read, m_read_frames);
}

void audio_parameter::push_value(const audio_port& port)
{
  const double g = stage == gain_stage::push ? gain() : 1.;
  auto min_chan = std::min(port.channels(), (std::size_t)audio.size());
  for(std::size_t chan = 0; chan < min_chan; chan++)
  {
    auto& src = port.channel(chan);
    auto& dst = audio[chan];
    const auto N = std::min(src.size(), (std::size_t)dst.size());
    for(std::size_t i = 0; i < N; i++)
    {
      dst[i] += float(src[i] * g);
    }
  }
}

void audio_parameter::read_tick(
    audio_vector& res, const audio_port* written, bool) const
{
  if(written)
    ossia::mix(written->get(), res);
  else
    clone_value(res);
}

void audio_parameter::push_feedback(const audio_port&) { }

void audio_parameter::pull_value() { }

ossia::net::parameter_base& audio_parameter::push_value(const ossia::value& v)
{
  set_value(v);
  return *this;
}

ossia::net::parameter_base& audio_parameter::push_value(ossia::value&& v)
{
  set_value(v);
  return *this;
}

net::parameter_base& audio_parameter::push_value()
{
  return *this;
}

value audio_parameter::value() const
{
  return gain();
}

ossia::value audio_parameter::set_value(const ossia::value& v)
{
  const auto flt = ossia::convert<float>(v);
  if(ossia::safe_isnan(flt))
    return gain();
  const auto vol = ossia::clamp(flt, 0.f, 1.f);
  if(m_gain.exchange(vol, std::memory_order_relaxed) != vol)
    send(vol);
  return vol;
}

ossia::value audio_parameter::set_value(ossia::value&& v)
{
  return set_value(v);
}

val_type audio_parameter::get_value_type() const noexcept
{
  return ossia::val_type::FLOAT;
}

net::parameter_base& audio_parameter::set_value_type(val_type)
{
  return *this;
}

access_mode audio_parameter::get_access() const noexcept
{
  return {};
}

net::parameter_base& audio_parameter::set_access(access_mode)
{
  return *this;
}

const domain& audio_parameter::get_domain() const noexcept
{
  static ossia::domain d;
  return d;
}

net::parameter_base& audio_parameter::set_domain(const domain&)
{
  return *this;
}

bounding_mode audio_parameter::get_bounding() const noexcept
{
  return {};
}

net::parameter_base& audio_parameter::set_bounding(bounding_mode)
{
  return *this;
}

virtual_audio_parameter::virtual_audio_parameter(int num_channels, net::node_base& n)
    : audio_parameter{n}
{
  auto& proto = static_cast<ossia::audio_protocol&>(n.get_device().get_protocol());
  stage = gain_stage::external;
  set_channels(num_channels);
  proto.register_parameter(*this);
}

auto virtual_audio_parameter::make_channels(int num_channels) const -> channels
{
  auto& proto
      = static_cast<ossia::audio_protocol&>(get_node().get_device().get_protocol());
  return allocate_channels(std::max(num_channels, 0), proto.max_frames());
}

auto virtual_audio_parameter::allocate_channels(std::size_t n, std::size_t max_frames)
    -> channels
{
  channels c;
  c.max_frames = max_frames;
  c.data.resize(n);
  c.inputs.resize(n);
  c.feedback.resize(n);
  // Always on the heap: swapping inline storage with it would allocate, on the
  // audio thread.
  c.spans.reserve(std::max(n, inline_channels + 1));
  for(std::size_t i = 0; i < n; i++)
  {
    c.data[i].resize(max_frames);
    c.feedback[i].resize(2 * max_frames);
    c.spans.push_back(c.data[i]);
  }
  return c;
}

void virtual_audio_parameter::set_channels(int num_channels)
{
  auto c = make_channels(num_channels);
  swap_channels(c);
}

void virtual_audio_parameter::clear_data() noexcept
{
  if(m_data_frames == 0)
    return;
  for(auto& chan : m_audio_data)
    std::fill_n(chan.begin(), m_data_frames, 0.f);
  m_data_frames = 0;
}

void virtual_audio_parameter::clear_feedback() noexcept
{
  if(m_feedback_frames == 0)
    return;
  for(auto& f : m_feedback)
    std::fill(f.begin(), f.end(), 0.f);
  m_feedback_frames = 0;
}

void virtual_audio_parameter::begin_tick(std::size_t frames)
{
  if(frames > m_max_frames)
  {
    [[unlikely]];
    // The engine did not announce ticks this long.
    auto c = allocate_channels(m_audio_data.size(), frames);
    swap_channels(c);
  }
  m_tick_frames = frames;
  m_offset = 0;
  m_written = false;

  const std::size_t N = m_audio_data.size();
  for(std::size_t c = 0; c < N; c++)
    audio[c] = {m_audio_data[c].data(), frames};

  if(m_feedback_frames == 0)
    return;
  m_feedback_frames -= std::min(frames, m_feedback_frames);
  const std::size_t ring = 2 * m_max_frames;
  const std::size_t first = std::min(frames, ring - m_feedback_pos);
  for(auto& f : m_feedback)
  {
    std::fill_n(f.begin() + m_feedback_pos, first, 0.f);
    std::fill_n(f.begin(), frames - first, 0.f);
  }
}

void virtual_audio_parameter::end_tick() noexcept
{
  m_feedback_pos = (m_feedback_pos + m_tick_frames) % (2 * m_max_frames);
  m_tick_frames = 0;
  m_offset = 0;
}

auto virtual_audio_parameter::input_gain(
    std::size_t chan, gain_ramp audio_parameter::*ramp,
    std::size_t frames) const noexcept -> sample_gain
{
  const auto* p = m_inputs[chan].trim;
  return p ? over(p->*ramp, frames) : sample_gain{};
}

void virtual_audio_parameter::send_part(
    const audio_tick_state& state, std::size_t count) noexcept
{
  if(count == 0)
    return;
  const auto tap = meter.load(std::memory_order_acquire);
  const std::size_t chans = m_audio_data.size();
  if(input_mapping.empty() && !m_written)
  {
    clear_data();
    if(tap)
      tap->pending.accumulate_silence(chans, chans > 0 ? count : 0);
    return;
  }

  // The part holds what was sent from now on; past it, there may be more from a
  // longer buffer.
  m_data_frames = std::max(m_data_frames, m_tick_frames);
  const float from = m_sent.from;
  const float to = m_sent.after(count);
  const float step = (to - from) / float(count);
  for(std::size_t c = 0; c < chans; c++)
  {
    float* const data = m_audio_data[c].data() + m_offset;
    if(const float* in = m_inputs[c].samples)
    {
      in += m_offset;
      const auto trim = input_gain(c, &audio_parameter::m_sent, count);
      if(m_written)
        for(std::size_t f = 0; f < count; f++)
          data[f] += float(in[f] * trim(f));
      else
        for(std::size_t f = 0; f < count; f++)
          data[f] = float(in[f] * trim(f));
    }
    else if(!m_written)
    {
      std::fill_n(data, count, 0.f);
    }

    if(from != to)
      for(std::size_t f = 0; f < count; f++)
        data[f] *= from + step * float(f + 1);
    else if(to != 1.f)
      for(std::size_t f = 0; f < count; f++)
        data[f] *= to;
  }

  const std::size_t routed = std::min(output_mapping.size(), chans);
  for(std::size_t i = 0; i < routed; i++)
  {
    const int c = output_mapping[i];
    if(c < 0 || c >= state.n_out)
      continue;
    float* const out = state.outputs[c] + m_offset;
    const float* const src = m_audio_data[i].data() + m_offset;
    for(std::size_t f = 0; f < count; f++)
      out[f] += src[f];
  }

  if(tap)
  {
    std::array<const float*, ossia::telemetry::max_meter_channels> parts;
    const auto n = std::min(chans, parts.size());
    for(std::size_t c = 0; c < n; c++)
      parts[c] = m_audio_data[c].data() + m_offset;
    tap->pending.accumulate(parts.data(), int(n), n > 0 ? count : 0);
  }
}

void virtual_audio_parameter::push_value(const audio_port& port)
{
  if(!m_written)
  {
    clear_data();
    m_data_frames = m_tick_frames;
    m_written = true;
  }

  const std::size_t chans = std::min(port.channels(), std::size_t(audio.size()));
  for(std::size_t c = 0; c < chans; c++)
  {
    const auto& src = port.channel(c);
    auto& dst = audio[c];
    const std::size_t N = std::min(src.size(), dst.size());
    for(std::size_t i = 0; i < N; i++)
      dst[i] += float(src[i]);
  }
}

namespace
{
//! Calls f(i, pos, n) for the parts of N samples of a ring from `from` on: the
//! samples from i are at pos.
template <typename F>
void for_ring(std::size_t from, std::size_t N, std::size_t ring, F&& f)
{
  from %= ring;
  const std::size_t first = std::min(N, ring - from);
  f(std::size_t(0), from, first);
  if(first < N)
    f(first, std::size_t(0), N - first);
}
}

void virtual_audio_parameter::push_feedback(const audio_port& port)
{
  const std::size_t ring = 2 * m_max_frames;
  // Each part of the ring is cleared when its turn to be written comes again.
  m_feedback_frames = ring + m_tick_frames;
  const std::size_t from = m_feedback_pos + m_offset;
  const std::size_t chans = std::min(port.channels(), m_feedback.size());
  for(std::size_t c = 0; c < chans; c++)
  {
    const auto& src = port.channel(c);
    auto& dst = m_feedback[c];
    const std::size_t N = std::min(src.size(), m_tick_frames - m_offset);
    for_ring(from, N, ring, [&](std::size_t i, std::size_t pos, std::size_t n) {
      for(std::size_t k = 0; k < n; k++)
        dst[pos + k] += float(src[i + k]);
    });
  }
}

void virtual_audio_parameter::read_tick(
    audio_vector& res, const audio_port* written, bool feedback) const
{
  const std::size_t chans = m_audio_data.size();
  const std::size_t N = std::min(m_tick_frames - m_offset, m_read_frames);
  if(res.size() < chans)
  {
    const std::size_t had = res.size();
    ossia::audio_buffer_pool::set_channels(res, chans);
    for(std::size_t c = had; c < res.size(); c++)
      res[c].clear();
  }

  const auto g = over(m_read, N);
  const std::size_t ring = 2 * m_max_frames;
  const std::size_t now = m_feedback_pos + m_offset;
  const std::size_t from = now + m_max_frames;
  for(std::size_t c = 0; c < chans; c++)
  {
    auto& dst = res[c];
    if(dst.size() < N)
      dst.resize(N);

    if(const float* src = m_inputs[c].samples)
    {
      src += m_offset;
      const auto trim = input_gain(c, &audio_parameter::m_read, N);
      for(std::size_t i = 0; i < N; i++)
        dst[i] += src[i] * trim(i) * g(i);
    }

    if(written)
    {
      if(c < written->channels())
      {
        const auto& src = written->channel(c);
        const std::size_t n = std::min(N, src.size());
        for(std::size_t i = 0; i < n; i++)
          dst[i] += src[i] * g(i);
      }
    }
    else if(m_written)
    {
      for(std::size_t i = 0; i < N; i++)
        dst[i] += audio[c][i] * g(i);
    }

    if(feedback)
    {
      // Each writer of a loop is heard one buffer later: what those that ran
      // before this reader sent in this tick is not heard twice.
      const auto& fb = m_feedback[c];
      for_ring(from, N, ring, [&](std::size_t i, std::size_t pos, std::size_t n) {
        for(std::size_t k = 0; k < n; k++)
          dst[i + k] += fb[pos + k] * g(i + k);
      });
      for_ring(now, N, ring, [&](std::size_t i, std::size_t pos, std::size_t n) {
        for(std::size_t k = 0; k < n; k++)
          dst[i + k] -= fb[pos + k] * g(i + k);
      });
    }
  }
}

virtual_audio_parameter::~virtual_audio_parameter()
{
  auto& proto
      = static_cast<ossia::audio_protocol&>(get_node().get_device().get_protocol());
  proto.unregister_parameter(*this);
}

mapped_audio_parameter::mapped_audio_parameter(
    bool output, audio_mapping m, net::node_base& n)
    : audio_parameter{n}
    , mapping(std::move(m))
    , is_output{output}
{
  stage = output ? gain_stage::push : gain_stage::pull;
  audio.resize(mapping.size());
  auto& proto = static_cast<ossia::audio_protocol&>(n.get_device().get_protocol());
  proto.register_parameter(*this);
}

int mapped_audio_parameter::hardware_channel(std::size_t chan) const noexcept
{
  return !is_output && chan < mapping.size() ? mapping[chan] : -1;
}

mapped_audio_parameter::~mapped_audio_parameter()
{
  auto& proto
      = static_cast<ossia::audio_protocol&>(get_node().get_device().get_protocol());
  proto.unregister_parameter(*this);
}
}
