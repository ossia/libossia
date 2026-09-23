#include "audio_parameter.hpp"

#include "audio_protocol.hpp"

#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/telemetry.hpp>
#include <ossia/detail/math.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/math/safe_math.hpp>
#include <ossia/network/common/complex_type.hpp>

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
    const double g = read_gain(chan);

    const std::size_t N = src.size();

    if(res.size() < N)
      res.resize(N);

    for(std::size_t i = 0; i < N; i++)
      res[i] += double(src[i]) * g;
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
  {
    const int c = hardware_channel(chan);
    if(ossia::valid_index(c, *hardware_inputs))
      if(const auto* trim = (*hardware_inputs)[c]; trim && trim != this)
        g *= trim->gain();
  }
  return g;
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
  set_channels(num_channels);
  auto& proto = static_cast<ossia::audio_protocol&>(n.get_device().get_protocol());
  proto.register_parameter(*this);
}

auto virtual_audio_parameter::make_channels(int num_channels) const -> channels
{
  auto& proto
      = static_cast<ossia::audio_protocol&>(get_node().get_device().get_protocol());
  const std::size_t n = std::max(num_channels, 0);
  channels c;
  c.data.resize(n);
  // Always on the heap: swapping inline storage with it would allocate, on the
  // audio thread.
  c.spans.reserve(std::max(n, inline_channels + 1));
  for(auto& d : c.data)
  {
    d.resize(proto.max_frames());
    c.spans.push_back(d);
  }
  return c;
}

void virtual_audio_parameter::push_value(const audio_port& port)
{
  const double g = gain();
  auto min_chan = std::min(port.channels(), (std::size_t)audio.size());
  for(std::size_t chan = 0; chan < min_chan; chan++)
  {
    auto& src = port.channel(chan);
    auto& dst = audio[chan];
    const auto N = std::min(src.size(), (std::size_t)dst.size());
    for(std::size_t i = 0; i < N; i++)
    {
      // Important: here we must not mix
      dst[i] = float(src[i] * g);
    }
  }

  if(auto m = meter.load(std::memory_order_acquire))
  {
    // Only what was written now: the rest is from earlier buffers.
    constexpr auto max = ossia::telemetry::max_meter_channels;
    ossia::static_vector<std::span<const float>, max> written;
    for(std::size_t chan = 0, n = std::min(min_chan, max); chan < n; chan++)
      written.push_back(
          audio[chan].first(std::min(port.channel(chan).size(), audio[chan].size())));
    m->pending.accumulate(std::span{std::as_const(written)});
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
