#include <ossia/audio/audio_parameter.hpp>
#include <ossia/audio/audio_protocol.hpp>
#include <ossia/dataflow/telemetry.hpp>
#include <ossia/network/base/device.hpp>
#include <ossia/network/base/node_functions.hpp>

#include <algorithm>
#include <array>
#include <utility>

namespace ossia
{
audio_protocol::audio_protocol()
    : protocol_base{flags{}}
{
}

audio_protocol::~audio_protocol() = default;

void audio_protocol::clear_buffers() noexcept
{
  m_tick = {};
  m_tick_pos = 0;

  auto clear = [](ossia::audio_parameter* p) {
    if(p)
      for(auto& chan : p->audio)
        chan = {};
  };

  clear(main_audio_in);
  clear(main_audio_out);
  for(auto p : audio_ins)
    clear(p);
  for(auto p : audio_outs)
    clear(p);
  for(auto p : in_mappings)
    clear(p);
  for(auto p : out_mappings)
    clear(p);
}

void audio_protocol::stop()
{
  clear_buffers();
}

void audio_protocol::setup_tree(int inputs, int outputs)
{
  // The parameters that go away when the channel count shrinks would otherwise
  // keep spans into the previous driver's buffers.
  clear_buffers();

  auto& dev = get_device();
  auto& root = dev.get_root_node();

  audio_ins.clear();
  audio_outs.clear();

  main_audio_in
      = ossia::net::find_parameter_or_create_node<ossia::audio_parameter>(root, "/in/main");
  main_audio_out
      = ossia::net::find_parameter_or_create_node<ossia::audio_parameter>(root, "/out/main");
  main_audio_in->stage = audio_parameter::gain_stage::pull;
  main_audio_out->stage = audio_parameter::gain_stage::external;
  for(int i = 0; i < inputs; i++)
  {
    audio_ins.push_back(ossia::net::find_parameter_or_create_node<ossia::audio_parameter>(
        root, "/in/" + std::to_string(i + 1)));
    audio_ins.back()->stage = audio_parameter::gain_stage::pull;
    audio_ins.back()->upstream = main_audio_in;
  }
  for(int i = 0; i < outputs; i++)
  {
    audio_outs.push_back(ossia::net::find_parameter_or_create_node<ossia::audio_parameter>(
        root, "/out/" + std::to_string(i + 1)));
    audio_outs.back()->stage = audio_parameter::gain_stage::external;
  }
  reset_main_gain_ramp();
  main_audio_in->hardware_inputs = &audio_ins;

  main_audio_in->audio.resize(inputs);
  for(int i = 0; i < inputs; i++)
  {
    audio_ins[i]->audio.resize(1);
  }

  for(auto p : in_mappings)
  {
    p->upstream = main_audio_in;
    p->hardware_inputs = &audio_ins;
  }
  for(auto p : out_mappings)
    p->hardware_inputs = &audio_ins;

  main_audio_out->audio.resize(outputs);
  for(int i = 0; i < outputs; i++)
  {
    audio_outs[i]->audio.resize(1);
  }
}

namespace
{
void scale(float* out, std::size_t frames, float start, float target) noexcept
{
  if(start == target)
  {
    if(target == 1.f)
      return;
    for(std::size_t i = 0; i < frames; i++)
      out[i] *= target;
  }
  else
  {
    const float step = (target - start) / float(frames);
    for(std::size_t i = 0; i < frames; i++)
      out[i] *= start + step * float(i + 1);
  }
}
}

void audio_protocol::apply_main_gain(const audio_tick_state& state) noexcept
{
  const std::size_t from = std::exchange(m_tick_pos, 0);
  m_tick = {};
  if(from < state.frames)
    scale_outputs(state, from, state.frames - from);
}

template <typename F>
void audio_protocol::each_output_gain(F f) noexcept
{
  const float main = main_audio_out ? main_audio_out->gain() : 1.f;
  if(main_audio_out)
    f(*main_audio_out, main);
  for(auto out : audio_outs)
    f(*out, main * out->gain());
}

void audio_protocol::scale_outputs(
    const audio_tick_state& state, std::size_t from, std::size_t count) noexcept
{
  if(count == 0)
    return;
  const bool reset = m_main_gain_reset.exchange(false, std::memory_order_relaxed);
  // Read here rather than at the start of the tick: what the graph did to the
  // gain during this part applies to it.
  each_output_gain([&](audio_parameter& p, float gain) {
    p.m_sent.jump |= reset;
    p.m_sent.set(gain, count);
  });

  for(int c = 0; c < state.n_out; c++)
  {
    const auto* out = ossia::valid_index(c, audio_outs) ? audio_outs[c] : main_audio_out;
    if(out)
      scale(state.outputs[c] + from, count, out->m_sent.from, out->m_sent.after(count));
  }

  each_output_gain([&](audio_parameter& p, float) { p.m_sent.advance(count); });
}

void audio_protocol::advance_tick(std::size_t count)
{
  // This part of the buffer is complete: it gets the gains it ended with, that
  // the next parts can change.
  if(m_tick_pos < m_tick.frames)
  {
    count = std::min(count, std::size_t(m_tick.frames - m_tick_pos));
    scale_outputs(m_tick, m_tick_pos, count);
    m_tick_pos += count;
  }

  if(main_audio_in)
  {
    for(auto& chan : main_audio_in->audio)
    {
      if(!chan.empty())
      {
        chan = chan.subspan(count);
      }
    }
  }
  if(main_audio_out)
  {
    for(auto& chan : main_audio_out->audio)
    {
      if(!chan.empty())
      {
        chan = chan.subspan(count);
      }
    }
  }

  for(auto in : audio_ins)
  {
    for(auto& chan : in->audio)
    {
      if(!chan.empty())
      {
        chan = chan.subspan(count);
      }
    }
  }

  for(auto in : (m_deferred ? m_live.in_mappings : in_mappings))
  {
    for(auto& chan : in->audio)
    {
      if(!chan.empty())
      {
        chan = chan.subspan(count);
      }
    }
  }

  for(auto out : audio_outs)
  {
    for(auto& chan : out->audio)
    {
      if(!chan.empty())
      {
        chan = chan.subspan(count);
      }
    }
  }

  for(auto out : (m_deferred ? m_live.out_mappings : out_mappings))
  {
    for(auto& chan : out->audio)
    {
      if(!chan.empty())
      {
        chan = chan.subspan(count);
      }
    }
  }

  for(auto virt : (m_deferred ? m_live.virtaudio : virtaudio))
  {
    for(auto& chan : virt->audio)
    {
      if(!chan.empty())
      {
        chan = chan.subspan(count);
      }
    }
    virt->m_offset += count;
  }
}

bool audio_protocol::pull(ossia::net::parameter_base&)
{
  return false;
}

bool audio_protocol::push(const ossia::net::parameter_base&, const ossia::value& v)
{
  return false;
}

bool audio_protocol::push_bundle(const std::vector<const ossia::net::parameter_base*>&)
{
  return false;
}

bool audio_protocol::push_raw(const ossia::net::full_parameter_data&)
{
  return false;
}

bool audio_protocol::push_raw_bundle(const std::vector<ossia::net::full_parameter_data>&)
{
  return false;
}

bool audio_protocol::observe(ossia::net::parameter_base&, bool)
{
  return false;
}

bool audio_protocol::update(ossia::net::node_base& node_base)
{
  return false;
}

void audio_protocol::set_device(ossia::net::device_base& dev)
{
  m_dev = &dev;
  dev.on_node_renamed.connect<&audio_protocol::on_node_renamed>(*this);
}

void audio_protocol::on_node_renamed(
    const ossia::net::node_base&, const std::string&) noexcept
{
  // An address with a pattern may now match a bus that it did not, or no longer.
  m_buses_revision++;
}

namespace
{
template <typename T>
void erase_one(std::vector<T*>& v, T* p)
{
  if(auto it = ossia::find(v, p); it != v.end())
    v.erase(it);
}
}

void audio_protocol::register_parameter(mapped_audio_parameter& p)
{
  p.hardware_inputs = &audio_ins;
  if(p.is_output)
  {
    out_mappings.push_back(&p);
  }
  else
  {
    p.upstream = main_audio_in;
    in_mappings.push_back(&p);
  }
}

void audio_protocol::unregister_parameter(mapped_audio_parameter& p)
{
  // Wherever it is: its direction may have changed since it was registered.
  erase_one(out_mappings, &p);
  erase_one(in_mappings, &p);
}

void audio_protocol::register_parameter(virtual_audio_parameter& p)
{
  virtaudio.push_back(&p);
  if(!m_deferred)
    m_buses_revision++;
}

void audio_protocol::unregister_parameter(virtual_audio_parameter& p)
{
  erase_one(virtaudio, &p);
  if(!m_deferred)
    m_buses_revision++;
}

void audio_protocol::defer_port_changes(bool b)
{
  m_deferred = b;
  m_live = b ? current_ports() : ports{};
}

audio_protocol::ports audio_protocol::current_ports() const
{
  return {in_mappings, out_mappings, virtaudio};
}

void audio_protocol::swap_ports(ports& p) noexcept
{
  std::swap(m_live, p);
  if(m_live.virtaudio != p.virtaudio)
    m_buses_revision++;
}

void audio_protocol::setup_buffers(ossia::audio_tick_state state)
{
  // The tree itself is only built in setup_tree, off the audio thread: here we
  // merely rebind the spans, and ignore the channels the tree does not have.
  const int n_in = std::min(state.n_in, int(audio_ins.size()));
  const int n_out = std::min(state.n_out, int(audio_outs.size()));

  // using idx_t = std::span<float>::index_type;
  const std::span<float>::size_type fc = state.frames;
  m_tick = state;
  m_tick_pos = 0;
  if(fc > max_frames())
    m_max_frames.store(fc, std::memory_order_relaxed);
  each_output_gain([&](audio_parameter& p, float gain) { p.m_sent.begin(gain, fc); });

  // Prepare virtual audio inputs
  const float main_in = main_audio_in ? main_audio_in->gain() : 1.f;
  for(auto virt : (m_deferred ? m_live.virtaudio : virtaudio))
  {
    virt->begin_tick(state.frames);
    if(virt->input_mapping.empty())
      continue;

    // Scaled as the mapped inputs are when read: by the bus, /in/main and /in/N.
    const float bus = virt->gain() * main_in;
    const auto& map = virt->input_mapping;
    for(std::size_t i = 0; i < virt->m_inputs.size(); i++)
    {
      const std::span dst{virt->m_inputs[i].data(), std::size_t(fc)};
      const int c = i < map.size() ? map[i] : -1;
      if(c < 0 || c >= state.n_in)
      {
        std::fill(dst.begin(), dst.end(), 0.f);
        continue;
      }
      const float g = c < n_in ? bus * audio_ins[c]->gain() : bus;
      const float* src = state.inputs[c];
      for(std::size_t f = 0; f < dst.size(); f++)
        dst[f] = src[f] * g;
    }
  }

  // Prepare audio inputs
  for(int i = 0; i < n_in; i++)
  {
    main_audio_in->audio[i] = {state.inputs[i], fc};
    audio_ins[i]->audio[0] = {state.inputs[i], fc};
  }

  for(auto mapped : (m_deferred ? m_live.in_mappings : in_mappings))
  {
    mapped->audio.resize(mapped->mapping.size());
    for(std::size_t i = 0; i < mapped->mapping.size(); i++)
    {
      auto map_channel = mapped->mapping[i];
      if(map_channel < state.n_in)
        mapped->audio[i] = {state.inputs[map_channel], fc};
      else
        mapped->audio[i] = {};
    }
  }

  // Prepare audio outputs
  for(int i = 0; i < state.n_out; i++)
  {
    for(int j = 0; j < (int)state.frames; j++)
    {
      state.outputs[i][j] = 0;
    }
  }

  for(int i = 0; i < n_out; i++)
  {
    main_audio_out->audio[i] = {state.outputs[i], fc};
    audio_outs[i]->audio[0] = {state.outputs[i], fc};
  }

  for(auto mapped : (m_deferred ? m_live.out_mappings : out_mappings))
  {
    mapped->audio.resize(mapped->mapping.size());
    for(std::size_t i = 0; i < mapped->mapping.size(); i++)
    {
      auto map_channel = mapped->mapping[i];
      if(map_channel < state.n_out)
        mapped->audio[i] = {state.outputs[map_channel], fc};
      else
        mapped->audio[i] = {};
    }
  }
}

void audio_protocol::finish_tick(const audio_tick_state& state) noexcept
{
  for(auto virt : (m_deferred ? m_live.virtaudio : virtaudio))
  {
    const std::size_t frames = std::min(virt->m_tick_frames, std::size_t(state.frames));
    // Both hold a part of the bus: added up in the one that is made again at
    // the start of each tick.
    const bool inputs = !virt->input_mapping.empty();
    auto& data = inputs ? virt->m_inputs : virt->m_audio_data;
    if(!virt->m_written)
    {
      if(!inputs)
        for(auto& chan : data)
          std::fill_n(chan.begin(), frames, 0.f);
    }
    else if(inputs)
    {
      for(std::size_t c = 0; c < data.size(); c++)
        for(std::size_t f = 0; f < frames; f++)
          data[c][f] += virt->m_audio_data[c][f];
    }

    const auto& map = virt->output_mapping;
    const std::size_t routed = std::min(map.size(), data.size());
    for(std::size_t i = 0; i < routed; i++)
    {
      const int c = map[i];
      if(c < 0 || c >= state.n_out)
        continue;
      float* out = state.outputs[c];
      const auto& src = data[i];
      for(std::size_t f = 0; f < frames; f++)
        out[f] += src[f];
    }

    if(auto m = virt->meter.load(std::memory_order_acquire))
    {
      std::array<const float*, ossia::telemetry::max_meter_channels> chans;
      const auto n = std::min(data.size(), chans.size());
      for(std::size_t c = 0; c < n; c++)
        chans[c] = data[c].data();
      m->pending.accumulate(chans.data(), int(n), n > 0 ? frames : 0);
    }
    virt->end_tick();
  }
}
}
