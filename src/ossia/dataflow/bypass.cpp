#include <ossia/dataflow/bypass.hpp>
#include <ossia/dataflow/data_copy.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph_utils.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/requested_frames.hpp>
#include <ossia/dataflow/step_messages.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/math.hpp>

#include <algorithm>
#include <array>
#include <span>
#include <utility>

namespace ossia
{
namespace
{
//! What stops every note and pedal of the 16 channels, over the usual messages.
//! Not for all ports: so much memory for each costs the nodes that never fill it.
constexpr std::size_t max_messages = 16 * 128 + 16 + 128;
}

bypass_buffers::bypass_buffers(int channels, int frames, int midi_ports)
{
  audio.resize(std::size_t(std::max(channels, 0)) * std::size_t(std::max(frames, 0)));
  midi.reserve(max_messages);
  ports.resize(std::max(midi_ports, 0));
  for(auto& p : ports)
    p.reserve(max_messages);
}

namespace
{
struct frame_range
{
  int64_t begin{};
  int64_t end{};
};

frame_range frames_of(const token_request& tk, execution_state& e, int64_t size)
{
  const auto [start, length] = exec_state_facade{&e}.timings(tk);
  const int64_t begin = std::clamp<int64_t>(start, 0, size);
  return {begin, std::clamp<int64_t>(begin + length, begin, size)};
}

//! The frames from the first to the last request of the execution.
frame_range frames_of(const graph_node& node, execution_state& e, int64_t size)
{
  frame_range r{size, 0};
  for(const auto& tk : node.requested_tokens)
  {
    const auto [b, en] = frames_of(tk, e, size);
    r.begin = std::min(r.begin, b);
    r.end = std::max(r.end, en);
  }
  r.end = std::max(r.begin, r.end);
  return r;
}

struct passed_ports
{
  ossia::inlet* in{};
  ossia::outlet* out{};
};

//! What goes through the node, one pair per type of port
struct passed_list
{
  explicit passed_list(graph_node& node) noexcept
  {
    const auto* const buffers = node.bypass_storage();
    if(!buffers || (!node.bypass_state().passes && buffers->dry == 0))
      return;
    add(node, buffers->route);
    for(const auto& r : buffers->more)
      add(node, r);
  }

  const passed_ports* begin() const noexcept { return m_ports.data(); }
  const passed_ports* end() const noexcept { return m_ports.data() + m_count; }
  bool empty() const noexcept { return m_count == 0; }

  ossia::inlet* to(const ossia::outlet* out) const noexcept
  {
    for(const auto& p : *this)
      if(p.out == out)
        return p.in;
    return nullptr;
  }
  ossia::inlet* of(std::size_t which) const noexcept
  {
    for(const auto& p : *this)
      if(p.in->which() == which)
        return p.in;
    return nullptr;
  }

private:
  void add(graph_node& node, bypass_route r) noexcept
  {
    auto& in = node.root_inputs();
    auto& out = node.root_outputs();
    if(!ossia::valid_index(r.inlet, in) || !ossia::valid_index(r.outlet, out))
      return;
    const auto which = in[r.inlet]->which();
    if(which != out[r.outlet]->which() || of(which) || m_count == m_ports.size())
      return;
    m_ports[m_count++] = {in[r.inlet], out[r.outlet]};
  }

  std::array<passed_ports, 5> m_ports{};
  std::size_t m_count{};
};

int32_t approach(int32_t pos, int32_t target, int64_t frames) noexcept
{
  if(pos < target)
    return int32_t(std::min<int64_t>(pos + frames, target));
  else
    return int32_t(std::max<int64_t>(pos - frames, target));
}

struct fade_ramp
{
  int32_t pos;
  int32_t target;
  int32_t full;

  //! Gain of the k-th frame from the current one
  double operator()(int64_t k) const noexcept
  {
    return gain(approach(pos, target, k + 1));
  }
  double gain(int32_t p) const noexcept { return p == full ? 1. : double(p) / full; }
  bool constant() const noexcept { return pos == target; }
};

void scale(double* p, frame_range r, const fade_ramp& g) noexcept
{
  if(g.constant())
  {
    if(g.pos == 0)
      std::fill(p + r.begin, p + std::max(r.begin, r.end), 0.);
    else if(g.pos != g.full)
      for(int64_t i = r.begin; i < r.end; i++)
        p[i] *= g.gain(g.pos);
  }
  else
  {
    for(int64_t i = r.begin; i < r.end; i++)
      p[i] *= g(i - r.begin);
  }
}

void add(double* p, const double* src, frame_range r, const fade_ramp& g) noexcept
{
  if(g.constant())
  {
    if(g.pos == 0)
      return;
    for(int64_t i = r.begin; i < r.end; i++)
      p[i] += src[i] * g.gain(g.pos);
  }
  else
  {
    for(int64_t i = r.begin; i < r.end; i++)
      p[i] += src[i] * g(i - r.begin);
  }
}

void silence(audio_channel& c, frame_range r) noexcept
{
  for(int64_t i = r.begin, n = std::min<int64_t>(r.end, c.size()); i < n; i++)
    c[i] = 0.;
}

//! The input, only where the node was asked to play.
void pass_audio(
    graph_node& node, execution_state& e, audio_port& in, audio_port& out) noexcept
{
  using std::swap;
  swap(in.get(), out.get());

  for(auto& chan : out)
  {
    int64_t done = 0;
    const auto size = int64_t(chan.size());
    for(const auto& tk : node.requested_tokens)
    {
      const auto r = frames_of(tk, e, size);
      if(r.begin == r.end)
        continue;
      silence(chan, {done, r.begin});
      done = std::max(done, r.end);
    }
    silence(chan, {done, size});
  }
}

//! What the node just played, and its input when the route leads to this
//! outlet, each at its own gain.
void fade_audio(
    graph_node& node, execution_state& e, audio_port& out, const audio_vector* in,
    std::span<const double> saved, fade_ramp wet, fade_ramp dry) noexcept
{
  const auto size = int64_t(e.bufferSize);
  const std::size_t in_channels = in ? in->size() : 0;
  if(in_channels > out.channels())
    audio_buffer_pool::set_channels(out.get(), in_channels);
  for(auto& chan : out)
    if(int64_t(chan.size()) < size)
      chan.resize(size);

  int64_t done = 0;
  for(const auto& tk : node.requested_tokens)
  {
    const auto r = frames_of(tk, e, size);
    if(r.begin == r.end)
      continue;

    std::size_t c = 0;
    for(auto& chan : out)
    {
      scale(chan.data(), {done, r.begin}, {wet.pos, wet.pos, wet.full});
      scale(chan.data(), r, wet);
      if(c < in_channels)
      {
        const double* src
            = saved.empty() ? (*in)[c].data() : saved.data() + c * std::size_t(size);
        add(chan.data(), src, r, dry);
      }
      c++;
    }
    done = std::max(done, r.end);
    wet.pos = approach(wet.pos, wet.target, r.end - r.begin);
    dry.pos = approach(dry.pos, dry.target, r.end - r.begin);
  }

  for(auto& chan : out)
    scale(chan.data(), {done, int64_t(chan.size())}, {wet.pos, wet.pos, wet.full});
}

bool stops_a_note(const libremidi::ump& m) noexcept
{
  return step_detail::note_message{m}.ends();
}

//! The notes that what feeds this inlet holds
midi_note_tracker given_notes(const ossia::inlet& in, const execution_state& e) noexcept
{
  midi_note_tracker t;
  for(const graph_edge* edge : in.sources)
    if(edge->out && edge->out->which() == midi_port::which)
      t.merge(static_cast<const midi_outlet*>(edge->out)->held);
  if(const auto* held = e.held_notes(in))
    t.merge(*held);
  return t;
}

bool fed_with_a_delay(const ossia::inlet& in) noexcept
{
  return ossia::any_of(
      in.sources, [](const graph_edge* edge) { return edge->delayed(); });
}

void give_storage(graph_node& node, bypass_buffers& buffers) noexcept
{
  auto it = buffers.ports.begin();
  const auto give = [&](midi_port& port) {
    if(it == buffers.ports.end())
      return;
    if(port.messages.capacity() < it->capacity())
    {
      it->assign(port.messages.begin(), port.messages.end());
      std::swap(*it, port.messages);
    }
    ++it;
  };
  for(ossia::inlet* i : node.root_inputs())
    if(i->which() == midi_port::which)
      give(static_cast<midi_inlet*>(i)->data);
  for(ossia::outlet* o : node.root_outputs())
    if(o->which() == midi_port::which)
      give(static_cast<midi_outlet*>(o)->data);
}

//! No note starts out of what the node was asked to play, but none is left
//! held because its end falls outside.
void pass_midi(const requested_frames& frames, midi_port& in, midi_port& out) noexcept
{
  frames.keep_inside(in.messages);
  std::swap(in.messages, out.messages);
}

void pass_values(value_port& in, value_port& out) noexcept
{
  auto& values = in.get_data();
  if(in.has_effective_type() && out.has_effective_type())
  {
    const auto from = in.effective_type();
    const auto to = out.effective_type();
    if(from != to)
      for(auto& v : values)
        process_control_value(v.value, from, to);
  }
  std::swap(values, out.get_data());
}

void keep_last_value(value_port& port) noexcept
{
  auto& values = port.get_data();
  auto last = values.end();
  while(last != values.begin())
  {
    --last;
    if(last->value.valid() && !last->value.target<ossia::impulse>())
    {
      if(last != values.begin())
        std::swap(*values.begin(), *last);
      values.erase(values.begin() + 1, values.end());
      values.front().timestamp = 0;
      return;
    }
  }
  values.clear();
}
}

void teardown_bypassed(graph_node& node, execution_state& e, bool ran) noexcept
{
  if(ran)
  {
    graph_util::teardown_node(node, e);
    return;
  }

  graph_util::teardown_outlets(node, e);
  for_each_inlet(node, [&](ossia::inlet& in) {
    if(in.which() == value_port::which)
    {
      in.post_process();
      keep_last_value(static_cast<value_inlet&>(in).data);
    }
    else
    {
      graph_util::teardown_inlet(in, e);
    }
  });
}

bool run_bypassed(graph_node& node, execution_state& e) noexcept
{
  bypass_control& b = node.bypass_state();
  auto* const buffers = node.bypass_storage();
  int16_t no_input{};
  int16_t& in_pos = buffers ? buffers->dry : no_input;
  const auto fade = int32_t(
      std::clamp(e.sampleRate * bypass_control::fade_seconds, 1., double(INT16_MAX)));

  if(!b.started)
  {
    b.started = true;
    b.wet = fade;
    in_pos = 0;
  }
  b.wet = std::min<int32_t>(b.wet, fade);
  in_pos = std::min<int32_t>(in_pos, fade);

  const passed_list passed{node};
  const int32_t wet_target = b.bypassed ? 0 : fade;
  const int32_t dry_target = b.passes && !passed.empty() ? fade : 0;
  // Only sound fades: another node has nothing to run for meanwhile.
  const bool plays = ossia::any_of(node.root_outputs(), [](const ossia::outlet* o) {
    return o->which() == audio_port::which;
  });
  const bool starts = b.switched && !node.requested_tokens.empty()
                      && (node.processed_frames() == 0
                          || node.requested_tokens.front().prev_date <= 0_tv
                          || node.requested_tokens.front().start_discontinuous);
  if(b.snap || starts || !plays)
  {
    b.snap = false;
    b.wet = wet_target;
    in_pos = dry_target;
  }

  if(node.requested_tokens.empty())
    return false;

  const bool switched = b.switched;
  const bool just_switched = b.just_switched;
  b.switched = false;
  b.just_switched = switched;
  const auto range = frames_of(node, e, e.bufferSize);
  auto* const audio_in = static_cast<audio_inlet*>(passed.of(audio_port::which));
  auto* const midi_in = static_cast<midi_inlet*>(passed.of(midi_port::which));

  if(switched && buffers)
    give_storage(node, *buffers);

  // What the node was given before the switch and must no longer hold: what
  // its sources hold, and what they stop in this tick.
  const auto stops = [&](const ossia::inlet& i) {
    return switched || (just_switched && fed_with_a_delay(i));
  };
  bool holds_notes = false;
  if(b.bypassed && (switched || just_switched))
    for(const ossia::inlet* i : node.root_inputs())
      if(i->which() == midi_port::which && stops(*i))
        holds_notes |= (switched && !given_notes(*i, e).empty())
                       || ossia::any_of(
                           static_cast<const midi_inlet*>(i)->data.messages,
                           stops_a_note);

  const bool runs = b.wet > 0 || wet_target > 0 || holds_notes;

  bool midi_passes = false;
  std::span<const double> saved;
  value_vector<libremidi::ump> local_midi;
  auto& midi = buffers ? buffers->midi : local_midi;

  if(runs)
  {
    if(audio_in && buffers)
    {
      const auto& channels = audio_in->data.get();
      const std::size_t frames = e.bufferSize;
      if(channels.size() * frames <= buffers->audio.size())
      {
        double* dst = buffers->audio.data();
        for(const auto& chan : channels)
        {
          std::copy_n(chan.data(), std::min(frames, chan.size()), dst);
          dst += frames;
        }
        saved = {buffers->audio.data(), channels.size() * frames};
      }
    }

    if(b.bypassed)
    {
      // The node only gets what stops the notes it was given.
      for(ossia::inlet* i : node.root_inputs())
      {
        if(i->which() != midi_port::which)
          continue;
        auto& port = *static_cast<midi_inlet*>(i);
        auto& msgs = port.data.messages;
        if(i == midi_in)
        {
          midi.assign(msgs.begin(), msgs.end());
          midi_passes = true;
        }
        if(stops(port))
          msgs.erase(
              std::remove_if(
                  msgs.begin(), msgs.end(),
                  [](const libremidi::ump& m) { return !stops_a_note(m); }),
              msgs.end());
        else
          msgs.clear();
        if(switched)
        {
          const auto offs = msgs.size();
          given_notes(port, e).release(msgs, range.begin);
          std::rotate(msgs.begin(), msgs.begin() + offs, msgs.end());
        }
      }
    }
  }

  // Before those of the tokens: they are done in order.
  if(switched)
    for(ossia::outlet* o : node.root_outputs())
      if(o->which() == midi_port::which)
        static_cast<midi_outlet*>(o)->release_held_notes_at(range.begin);

  if(!runs)
    node.keep_position_changes();
  for(auto& request : node.requested_tokens)
  {
    if(request.releases_notes || request.stops_notes) [[unlikely]]
      graph_util::apply_stops_before(node, request, e);
    node.begin_request(request, e);
    if(runs)
      node.run(request, {&e});
    if(b.bypassed)
      node.run_pass_through(request, node.passing_route(), {&e});
    node.process_time(request, e);
  }

  if(b.bypassed)
  {
    if(midi_passes)
      std::swap(midi, midi_in->data.messages);

    for(ossia::outlet* o : node.root_outputs())
      if(o->which() != audio_port::which)
        o->visit(clear_data{});

    if(b.passes)
      for(const auto [in, out] : passed)
      {
        switch(in->which())
        {
          case midi_port::which:
            pass_midi(
                {node, {&e}}, static_cast<midi_inlet*>(in)->data,
                static_cast<midi_outlet*>(out)->data);
            break;
          case value_port::which:
            pass_values(
                static_cast<value_inlet*>(in)->data,
                static_cast<value_outlet*>(out)->data);
            break;
          case geometry_port::which:
            std::swap(
                static_cast<geometry_inlet*>(in)->data,
                static_cast<geometry_outlet*>(out)->data);
            break;
          default:
            break;
        }
      }
  }

  const bool plain = !runs && in_pos == dry_target;
  if(plain)
  {
    if(in_pos > 0 && audio_in)
      for(const auto [in, out] : passed)
        if(in == audio_in)
          pass_audio(node, e, audio_in->data, static_cast<audio_outlet*>(out)->data);
  }
  else
  {
    for(ossia::outlet* o : node.root_outputs())
    {
      if(o->which() != audio_port::which)
        continue;
      const auto* input
          = audio_in && passed.to(o) ? &audio_in->data.get() : nullptr;
      fade_audio(
          node, e, static_cast<audio_outlet*>(o)->data, input, saved,
          {b.wet, wet_target, fade}, {in_pos, dry_target, fade});
    }
  }

  for(const auto& tk : node.requested_tokens)
  {
    const auto r = frames_of(tk, e, e.bufferSize);
    b.wet = approach(b.wet, wet_target, r.end - r.begin);
    in_pos = approach(in_pos, dry_target, r.end - r.begin);
  }

  if(!b.bypassed && b.wet == fade && in_pos == 0)
  {
    b.engaged = false;
    b.started = false;
  }
  return runs;
}
}
