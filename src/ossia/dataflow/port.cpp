// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include <ossia/audio/audio_parameter.hpp>
#include <ossia/dataflow/dataflow.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph_edge.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/step_messages.hpp>
#include <ossia/dataflow/telemetry.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/math/safe_math.hpp>
#include <ossia/network/value/destination.hpp>
#include <ossia/protocols/midi/midi_parameter.hpp>
#include <ossia/protocols/midi/midi_protocol.hpp>

#include <algorithm>

namespace ossia
{

namespace
{
void apply_map(ossia::net::node_base& dest, const ossia::value& v)
{
  if(dest.children().empty())
    return;

  const auto& m = *v.target<ossia::value_map_type>();
  for(const auto& [k, child_v] : m)
  {
    if(auto cld = dest.find_child(k))
    {
      if(!cld->children().empty())
      {
        if(child_v.get_type() == ossia::val_type::MAP)
          apply_map(*cld, child_v);
      }
      else if(cld->get_parameter())
      {
        if(child_v.get_type() != ossia::val_type::MAP)
          cld->get_parameter()->push_value(child_v);
      }
    }
  }
}

struct push_data_to_node
{
  ossia::net::node_base& dest;
  void operator()(const value_port& p) const
  {
    // TODO do the unit conversion
    for(auto& val : p.get_data())
    {
      if(val.value.get_type() == ossia::val_type::MAP)
      {
        apply_map(dest, val.value);
      }
    }
  }

  /**
   * A whole device, or one of its channels: what is written to the port goes
   * out of the port the device is on.
   *
   * A port bound to a channel sends on that channel, whatever channel the
   * process authored, so that an inlet and an outlet on the same node are a
   * round trip -- the read side filters by the same number.
   */
  void operator()(const midi_port& p) const
  {
#if defined(OSSIA_PROTOCOL_MIDI)
    auto& proto = dest.get_device().get_protocol();
    auto midi = dynamic_cast<ossia::net::midi::midi_stream*>(&proto);
    if(!midi)
      return;

    const auto chan = midi->stream_channel(dest);
    for(auto& val : p.messages)
    {
      if(!chan)
      {
        midi->push_value(val);
        continue;
      }

      switch(val.get_type())
      {
        using enum libremidi::midi2::message_type;
        case MIDI_1_CHANNEL:
        case MIDI_2_CHANNEL: {
          libremidi::ump m = val;
          m.data[0] = (m.data[0] & ~uint32_t(0x000F0000))
                      | (uint32_t((*chan - 1) & 0x0F) << 16);
          midi->push_value(m);
          break;
        }
        default:
          midi->push_value(val);
          break;
      }
    }
#endif
  }

  void operator()(const audio_port& p) const { }

  // Geometries reach their address through the renderer
  void operator()(const geometry_port& p) const { }
  void operator()() const noexcept { }
};
struct push_data
{
  ossia::net::parameter_base& dest;
  void operator()(const value_port& p) const
  {
    // TODO do the unit conversion
    for(auto& val : p.get_data())
      dest.push_value(val.value);
  }

  void operator()(const midi_port& p) const
  {
#if defined(OSSIA_PROTOCOL_MIDI)
    auto& proto = dest.get_node().get_device().get_protocol();
    if(auto midi = dynamic_cast<ossia::net::midi::midi_stream*>(&proto))
    {
      for(auto& val : p.messages)
        midi->push_value(val);
    }
#endif
  }

  void operator()(const audio_port& p) const
  {
#if defined(OSSIA_PROTOCOL_AUDIO)
    if(auto audio = dynamic_cast<ossia::audio_parameter*>(&dest))
    {
      audio->push_value(p);
    }
#endif
  }

  // Geometries reach their address through the renderer
  void operator()(const geometry_port& p) const { }
  void operator()() const noexcept { }
};
/*
void process_port_values(
    ossia::value_port& source,
    ossia::net::parameter_base& sink)
{
  if(!source.domain)
    return;

  const auto& addr_dom = sink.get_domain();
  if(!addr_dom)
    return;

  for(ossia::timed_value& value : source.get_data())
  {
    process_control_value(value.value, source.domain, addr_dom);
  }
}*/
}

inlet::~inlet() = default;

outlet::~outlet() = default;

void inlet::pre_process() { }

void inlet::post_process() { }

void outlet::pre_process() { }

void outlet::post_process() { }

struct outlet_inserter
{
  ossia::execution_state& e;
  ossia::net::parameter_base* addr;
  void operator()(const ossia::audio_port& data) const noexcept
  {
#if defined(OSSIA_PROTOCOL_AUDIO)
    if(data.empty())
      return;

#if !defined(NDEBUG)
    auto audio_addr = dynamic_cast<ossia::audio_parameter*>(addr);
    assert(audio_addr);
#else
    auto audio_addr = static_cast<ossia::audio_parameter*>(addr);
#endif

    e.insert(*audio_addr, data);
#endif
  }

  void operator()(const ossia::value_port& data) const noexcept
  {
    if(data.get_data().empty())
      return;

    //auto vp = data;
    // TODO process_port_values(vp, *addr);
    e.insert(*addr, data);
  }

  void operator()(const ossia::midi_port& data) const noexcept
  {
#if defined(OSSIA_PROTOCOL_MIDI)
    if(data.messages.empty())
      return;

    if(auto p = dynamic_cast<ossia::net::midi::midi_parameter*>(addr))
      e.insert(*p, data);
#endif
  }

  // Geometries reach their address through the renderer
  void operator()(const ossia::geometry_port& data) const noexcept { }

  void operator()(ossia::value_port&& data) const noexcept = delete;
};

void outlet::write(execution_state& e)
{
#if defined(OSSIA_PROTOCOL_AUDIO)
  if(which() == audio_port::which)
  {
    // The nodes may run at the same time: what they send to an audio address
    // always goes through the execution state, that mixes it.
    const auto& self = static_cast<const audio_outlet&>(*this);
    if(self.data.empty() || !(scope & port::scope_t::both))
      return;
    apply_to_destination(
        address, e.exec_devices(),
        [&](ossia::net::parameter_base* addr, bool) {
      if(auto p = dynamic_cast<ossia::audio_parameter*>(addr))
      {
        if(ossia::contains(self.feedback_buses, p))
          e.insert_feedback(*p, self.data);
        e.insert(*p, self.data);
      }
        },
        do_nothing_for_nodes{});
    return;
  }
#endif

  apply_to_destination(
      address, e.exec_devices(),
      [&](ossia::net::parameter_base* addr, bool unique) {
    if(unique)
    {
      // TODO right now with visit this branch is useless - there is never
      // any move
      // TODO we don't really care about moves anyways
      if(scope & port::scope_t::local)
      {
        visit(outlet_inserter{e, addr});
      }
      else if(scope & port::scope_t::global)
      {
        visit(push_data{*addr});
      }
    }
    else
    {
      if(scope & port::scope_t::local)
      {
        visit(outlet_inserter{e, addr});
      }
      else if(scope & port::scope_t::global)
      {
        ((const outlet&)(*this)).visit(push_data{*addr});
      }
    }
      },
      [&](ossia::net::node_base* node, bool) {
    // A node has no parameter to stage the write in, so there is no local
    // branch to take: either it goes out or the port propagates nothing.
    if(scope & (port::scope_t::local | port::scope_t::global))
      visit(push_data_to_node{*node});
      });
}

value_inlet::~value_inlet() = default;

value_outlet::~value_outlet() = default;
audio_inlet::~audio_inlet() = default;

audio_outlet::~audio_outlet() = default;

texture_inlet::~texture_inlet() = default;
texture_outlet::~texture_outlet() = default;

geometry_inlet::~geometry_inlet() = default;
geometry_outlet::~geometry_outlet() = default;

namespace
{
//! Scales the samples in [start; end) by a gain that goes from `from` to `to`.
void scale(double* samples, std::size_t start, std::size_t end, double from, double to)
{
  if(from == to)
  {
    if(to == 1.)
      return;
    for(std::size_t i = start; i < end; i++)
      samples[i] *= to;
  }
  else
  {
    const double step = (to - from) / double(end - start);
    for(std::size_t i = start; i < end; i++)
      samples[i] *= from + step * double(i - start + 1);
  }
}
}

void audio_outlet::post_process()
{
  if(!ossia::safe_isfinite(gain))
    gain = m_applied_gain;

  auto& messages = m_gain_messages;
  messages.clear();
  for(const auto& msg : gain_inlet.data.get_data())
    if(const auto g = ossia::convert<float>(msg.value); ossia::safe_isfinite(g))
      messages.push_back(
          {std::max<int64_t>(msg.timestamp, 0), uint32_t(messages.size()), g});
  // Several cables may bring them, each in its own order.
  if(!std::ranges::is_sorted(messages, {}, &gain_message::at))
    std::ranges::sort(messages, {}, [](const gain_message& m) {
      return std::pair{m.at, m.order};
    });

  std::size_t frames = 0;
  for(const auto& chan : data)
    frames = std::max(frames, chan.size());

  if(upmix != upmix_mode::none)
  {
    const std::size_t in = data.channels();
    const std::size_t out = upmix_channels;
    if(in > 0 && in < out)
    {
      data.set_channels(out);
      for(std::size_t c = in; c < out; c++)
      {
        auto& chan = data.channel(c);
        if(upmix == upmix_mode::repeat)
          chan.assign(data.channel(c % in).begin(), data.channel(c % in).end());
        else
          chan.clear();
        chan.resize(frames);
      }
    }
  }

  // TODO pan inlet
  const std::size_t C = data.channels();
  if(frames == 0)
  {
    if(!messages.empty())
      gain = messages.back().gain;
    m_applied_gain = gain;
    m_applied_channels = 0;
    m_pan_changed = false;
    if(meter)
      meter->pending.accumulate(data.get());
    return;
  }

  const auto weight = [](const ossia::double_vector& pan, std::size_t c, std::size_t C) {
    return (C != 1 && ossia::valid_index(c, pan)) ? pan[c] : 1.;
  };
  const auto& previous_pan = m_pan_changed ? m_applied_pan : m_pan;
  const std::size_t previous_channels = std::exchange(m_applied_channels, C);
  m_pan_changed = false;

  // The pan changes over the whole buffer, the gain from the frame of each
  // message to the next. The channels that were not there have nothing to ramp
  // from at the start.
  const auto apply
      = [&](std::size_t start, std::size_t end, double from_gain, double to_gain) {
    for(std::size_t c = 0; c < C; c++)
    {
      auto& chan = data.channel(c);
      const std::size_t N = chan.size();
      const std::size_t last = std::min(end, N);
      if(start >= last)
        continue;

      const double to_pan = weight(m_pan, c, C);
      double from_pan = to_pan;
      if(c < previous_channels)
      {
        from_pan = weight(previous_pan, c, previous_channels);
        if(!ossia::safe_isfinite(from_pan))
          from_pan = to_pan;
      }
      else if(start == 0)
      {
        scale(chan.data(), start, last, to_gain * to_pan, to_gain * to_pan);
        continue;
      }
      const auto pan_at = [&](std::size_t i) {
        return from_pan == to_pan ? to_pan
                                  : from_pan + (to_pan - from_pan) * double(i) / double(N);
      };
      scale(
          chan.data(), start, last, from_gain * pan_at(start), to_gain * pan_at(last));
    }
  };

  double from = previous_channels > 0 ? m_applied_gain : gain;
  std::size_t start = 0;
  double next = gain;
  bool after_end = false;
  for(const auto& msg : messages)
  {
    const auto at = std::size_t(msg.at);
    if(at >= frames)
    {
      // Nothing was played from there on: what comes next gets it.
      next = msg.gain;
      after_end = true;
      continue;
    }
    if(at > start)
    {
      apply(start, at, from, gain);
      from = gain;
      start = at;
    }
    gain = msg.gain;
  }
  apply(start, frames, from, gain);
  m_applied_gain = gain;
  if(after_end)
    gain = next;

  if(meter)
    meter->pending.accumulate(data.get());
}

midi_inlet::~midi_inlet() = default;

void midi_inlet::prepare_merge(std::size_t cables)
{
  if(cables + bool(address) < 2)
    return;
  if(!merge)
    merge = std::make_unique<midi_merge>();
  merge->reserve(cables + 1, std::max<std::size_t>(128, data.messages.capacity()));
}

midi_merge& midi_inlet::begin_merge(const midi_note_tracker* address)
{
  if(!merge)
    merge = std::make_unique<midi_merge>();
  if(!merge->matches(sources, address))
  {
    [[unlikely]];
    static constexpr midi_note_tracker nothing{};
    merge->reserve(sources.size() + 1, data.messages.capacity());
    merge->follow(
        sources, address, [](const graph_edge& e) -> const midi_note_tracker& {
      return e.out && e.out->which() == midi_port::which
                 ? static_cast<const midi_outlet*>(e.out)->held
                 : nothing;
    });
  }
  return *merge;
}

void midi_inlet::release_source(const graph_edge& edge, const midi_note_tracker& held)
{
  if(!merge || merge->sources.empty())
    held.release(data.messages);
  else if(auto s = merge->find(&edge))
    merge->release(*s, held, data.messages);
}

void midi_inlet::forget_source(const graph_edge* edge) noexcept
{
  if(merge)
    merge->remove(edge);
}

midi_merge_rooms::midi_merge_rooms() = default;
midi_merge_rooms::midi_merge_rooms(midi_merge_rooms&&) noexcept = default;
midi_merge_rooms& midi_merge_rooms::operator=(midi_merge_rooms&&) noexcept = default;
midi_merge_rooms::~midi_merge_rooms() = default;

void midi_merge_rooms::add_cables(inlet* in, std::size_t count)
{
  if(!in || in->which() != midi_port::which)
    return;
  const auto it = ossia::find_if(m_rooms, [in](const room& r) { return r.in == in; });
  if(it != m_rooms.end())
    it->cables += count;
  else
    m_rooms.push_back({static_cast<midi_inlet*>(in), count, {}});
}

void midi_merge_rooms::make()
{
  std::erase_if(m_rooms, [](const room& r) { return r.cables < 2; });
  for(auto& r : m_rooms)
  {
    r.merge = std::make_unique<midi_merge>();
    r.merge->reserve(r.cables + 1, 1024);
  }
}

void midi_merge_rooms::install() noexcept
{
  for(auto& r : m_rooms)
    midi_merge::grow(r.in->merge, r.merge);
}

midi_outlet::~midi_outlet() = default;

void midi_outlet::post_process()
{
  auto& msgs = data.messages;
  if(m_release_at.empty())
  {
    [[likely]];
    held.track(msgs.data(), msgs.data() + msgs.size());
    return;
  }

  // The messages before a release were played before the node's process
  // stopped or jumped: they are stopped along with what was held, and the
  // note offs go between them and what the node played afterwards. The note
  // offs and pedals up the node itself sent for it come first.
  std::size_t from = 0;
  for(const int64_t ts : m_release_at)
  {
    std::size_t split = from;
    while(split < msgs.size()
          && (msgs[split].timestamp < ts
              || (msgs[split].timestamp == ts
                  && step_detail::note_message{msgs[split]}.ends())))
      split++;

    held.track(msgs.data() + from, msgs.data() + split);
    const auto played = msgs.size();
    held.release(msgs, ts);
    held.clear();

    std::rotate(msgs.begin() + split, msgs.begin() + played, msgs.end());
    from = split + msgs.size() - played;
  }
  m_release_at.clear();
  held.track(msgs.data() + from, msgs.data() + msgs.size());
}

}
