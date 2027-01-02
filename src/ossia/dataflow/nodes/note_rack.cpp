#include <ossia/dataflow/nodes/effect_node_ports.hpp>
#include <ossia/dataflow/nodes/note_rack.hpp>
#include <ossia/dataflow/requested_frames.hpp>
#include <ossia/dataflow/step_messages.hpp>
#include <ossia/detail/algorithms.hpp>

#include <algorithm>
#include <cmath>

namespace ossia
{
using namespace step_detail;

rack_pad::rack_pad(int32_t i)
    : id{i}
{
  out->messages.reserve(256);
}

rack_pad::~rack_pad() = default;

std::shared_ptr<value_outlet> make_rack_event_outlet()
{
  auto o = std::make_shared<value_outlet>();
  (*o)->get_data().reserve(256);
  return o;
}

void note_rack_node::layout::finish()
{
  if(pads.size() > pad_set::max_pads)
    pads.resize(pad_set::max_pads);
  answers = {};
  enabled = {};
  playing = {};
  outlets.clear();
  for(int i = 0; i < std::ssize(pads); i++)
  {
    const auto& p = pads[i];
    const int first = p.note & 0x7F;
    for(int n = first, last = std::max(first, p.last_note & 0x7F); n <= last; n++)
      answers[n].set(i);
    enabled.set(i, p.enabled);
    if(p.graph == 0)
      continue;
    playing.set(i);
    outlets.push_back(&p.pad->out);
    for(const auto& e : p.events)
      if(e)
        outlets.push_back(e.get());
  }
}

note_rack_node::note_rack_node()
{
  m_inlets.push_back(&in);
  in->messages.reserve(1024);
}

note_rack_node::~note_rack_node() = default;

void note_rack_node::clear(rack_pad& p) noexcept
{
  p.owes_end |= p.shown.on();
  p.heard.reset();
  p.shown.reset();
  p.strikes.clear();
  p.restrikes.clear();
  p.restarts.clear();
  p.silences.clear();
  p.stop_at = 0;
  p.pedals = {};
  p.pedals_down = 0;
  p.groups = 0;
  p.channels = 0;
  p.sounding = false;
  p.fading = false;
  p.let_go = false;
  p.held.store(false, std::memory_order_relaxed);
  p.open.store(false, std::memory_order_relaxed);
  p.generation++;
}

void note_rack_node::replace(layout& l) noexcept
{
  for(auto& e : m_layout.pads)
    e.pad->present = false;
  std::swap(m_layout, l);
  std::swap(m_outlets, m_layout.outlets);

  m_sounding = {};
  m_fading = {};
  m_held = {};
  for(int i = 0; i < std::ssize(m_layout.pads); i++)
  {
    auto& e = m_layout.pads[i];
    auto& p = *e.pad;
    p.present = true;
    std::swap(p.now, e.settings);
    std::swap(p.events, e.events);
    if(std::exchange(p.graph, e.graph) != e.graph)
    {
      clear(p);
      p.owes_end = false;
    }
    m_sounding.set(i, p.sounding);
    m_fading.set(i, p.fading);
    m_held.set(i, !p.strikes.empty());
  }
  for(auto& e : l.pads)
    if(!e.pad->present)
      clear(*e.pad);
}

void note_rack_node::start() noexcept
{
  m_asked.clear();
  m_channels = {};
  for(auto& z : m_zones)
    z.plays_first = false;
  for(auto& e : m_layout.pads)
    clear(*e.pad);
  m_sounding = {};
  m_fading = {};
  m_held = {};
}

void note_rack_node::begin_gates() noexcept
{
  m_layout.playing.for_each([this](int i) {
    auto& p = pad(i);
    p.heard.begin();
    p.shown.begin();
    p.restrikes.clear();
    p.restarts.clear();
    p.silences.clear();
  });
}

namespace
{
constexpr uint32_t consumed = 0;

constexpr pad_set all_pads{{~uint64_t(0), ~uint64_t(0), ~uint64_t(0), ~uint64_t(0)}};

//! What goes with one note rather than with the channel.
bool is_per_note(const libremidi::ump& m) noexcept
{
  const uint32_t w = m.data[0];
  const uint32_t status = (w >> 20) & 0xF;
  switch(w >> 28)
  {
    case CMIDI2_MESSAGE_TYPE_MIDI_1_CHANNEL:
      return status >= 0x8 && status <= 0xA;
    case CMIDI2_MESSAGE_TYPE_MIDI_2_CHANNEL:
      return status <= 0x1 || status == 0x6 || (status >= 0x8 && status <= 0xA)
             || status == 0xF;
    default:
      return false;
  }
}

libremidi::ump with_note(libremidi::ump m, uint8_t note) noexcept
{
  m.data[0] = (m.data[0] & ~uint32_t(0x7F00)) | (uint32_t(note & 0x7F) << 8);
  return m;
}

void push(midi_messages& to, int64_t sample, bool midi1, uint32_t m1, int64_t m2) noexcept
{
  libremidi::ump m;
  if(midi1)
    m.data[0] = m1;
  else
    cmidi2_reverse(m2, m.data);
  m.timestamp = sample;
  to.push_back(m);
}

void push_note_off(
    midi_messages& to, int64_t sample, bool midi1, const rack_pad::strike& s) noexcept
{
  push(
      to, sample, midi1,
      uint32_t(cmidi2_ump_midi1_note_off(s.group, s.channel, s.sent, 0)),
      cmidi2_ump_midi2_note_off(s.group, s.channel, s.sent, 0, 0, 0));
}

bool shares_voice(const rack_pad& p, const rack_pad::strike& s) noexcept
{
  return ossia::any_of(p.strikes, [&](const auto& o) { return o.same_voice(s); });
}

constexpr uint8_t all_sound_off = 120;
constexpr uint8_t reset_controllers = 121;
constexpr uint8_t brightness = 74;

bool is_midi1(const libremidi::ump& m) noexcept
{
  return (m.data[0] >> 28) == CMIDI2_MESSAGE_TYPE_MIDI_1_CHANNEL;
}
bool is_midi2(const libremidi::ump& m) noexcept
{
  return (m.data[0] >> 28) == CMIDI2_MESSAGE_TYPE_MIDI_2_CHANNEL;
}
int group_of(const libremidi::ump& m) noexcept
{
  return (m.data[0] >> 24) & 0xF;
}
int channel_of(const libremidi::ump& m) noexcept
{
  return (m.data[0] >> 16) & 0xF;
}

float velocity_of(const libremidi::ump& m) noexcept
{
  return is_midi1(m) ? (m.data[0] & 0x7F) / 127.f : (m.data[1] >> 16) / 65535.f;
}
}

auto note_rack_node::channel_expression(const libremidi::ump& m) noexcept
    -> std::optional<expression>
{
  if(!is_midi1(m) && !is_midi2(m))
    return {};
  switch((m.data[0] >> 20) & 0xF)
  {
    case 0xB:
      return ((m.data[0] >> 8) & 0x7F) == brightness ? std::optional{slide}
                                                     : std::nullopt;
    case 0xD:
      return pressure;
    case 0xE:
      return bend;
    default:
      return {};
  }
}

float note_rack_node::value_of(expression e, const libremidi::ump& m) noexcept
{
  const uint32_t w = m.data[0];
  if(e == bend)
  {
    const double center = is_midi1(m) ? 0x2000 : 0x80000000u;
    const double x
        = is_midi1(m) ? ((w >> 8) & 0x7F) | ((w & 0x7F) << 7) : m.data[1];
    return float((x - center) / (x > center ? center - 1. : center));
  }
  if(!is_midi1(m))
    return float(m.data[1] / double(0xFFFFFFFFu));
  const bool of_channel = ((w >> 20) & 0xF) == 0xD;
  return (of_channel ? (w >> 8) & 0x7F : w & 0x7F) / 127.f;
}

int note_rack_node::master_of(int group, int channel) const noexcept
{
  const auto& z = m_zones[group];
  if(z.lower == 0 && z.upper == 0)
    // Without a declaration, the first channel is one if it plays nothing.
    return channel != 0 && !z.plays_first ? 0 : -1;
  if(channel >= 1 && channel <= z.lower)
    return 0;
  if(channel <= 14 && channel >= 15 - z.upper)
    return 15;
  return -1;
}

bool note_rack_node::concerns(
    const rack_pad::strike& s, const libremidi::ump& m) const noexcept
{
  const int channel = channel_of(m);
  return s.group == group_of(m)
         && (s.channel == channel || master_of(s.group, s.channel) == channel);
}

void note_rack_node::configure(const libremidi::ump& m) noexcept
{
  const uint32_t w = m.data[0];
  const uint32_t status = (w >> 20) & 0xF, first = (w >> 8) & 0x7F, second = w & 0x7F;
  const int channel = channel_of(m);
  if(!is_midi1(m) && !is_midi2(m))
    return;
  if(status == 0xB && first == reset_controllers)
  {
    auto& s = m_channels[group_of(m) * 16 + channel];
    s[pressure] = {};
    s[bend] = {};
    return;
  }
  if(channel != 0 && channel != 15)
    return;

  auto& z = m_zones[group_of(m)];
  int members = -1;
  if(is_midi1(m) && status == 0xB)
  {
    auto& selected = z.selected[channel != 0];
    switch(first)
    {
      case 101:
        selected[0] = second;
        break;
      case 100:
        selected[1] = second;
        break;
      case 98:
      case 99:
        selected = {0x7F, 0x7F};
        break;
      case 6:
        if(selected[0] == 0 && selected[1] == 6)
          members = second;
        break;
      default:
        break;
    }
  }
  else if(is_midi2(m) && status == 0x2 && first == 0 && second == 6)
  {
    members = m.data[1] >> 25;
  }
  if(members < 0)
    return;
  members = std::min(members, 15);
  auto& other = channel == 0 ? z.upper : z.lower;
  (channel == 0 ? z.lower : z.upper) = members;
  if(members > 0)
    other = std::min<int>(other, std::max(0, 14 - members));
}

void note_rack_node::say(
    rack_pad& p, rack_event e, int64_t sample, ossia::value v) noexcept
{
  const auto& outlet = p.events[int(e)];
  if(!outlet)
    return;
  auto& data = (*outlet)->get_data();
  sample = std::min(sample, m_last_sample);
  if(!data.empty())
    sample = std::max(sample, data.back().timestamp);
  if(data.size() < data.capacity())
    (*outlet)->write_value(std::move(v), sample);
  else if(!data.empty())
    data.back() = ossia::timed_value{std::move(v), sample};
}

float note_rack_node::bend_of(const rack_pad::strike& s) const noexcept
{
  float v = s.bend;
  const auto add = [&](int channel) {
    if(const auto& m = state(s.group, channel)[bend]; m.data[0] != 0)
      v += value_of(bend, m);
  };
  add(s.channel);
  if(const int master = master_of(s.group, s.channel); master >= 0)
    add(master);
  return std::clamp(v, -1.f, 1.f);
}

void note_rack_node::say_bend(rack_pad& p, int64_t sample) noexcept
{
  if(p.events[int(rack_event::bend)] && !p.strikes.empty())
    say(p, rack_event::bend, sample, bend_of(p.strikes.back()));
}

void note_rack_node::say_changes(
    rack_pad& p, const rack_pad::strike& before, int64_t sample) noexcept
{
  const auto& now = p.strikes.back();
  if(now.pressure != before.pressure)
    say(p, rack_event::pressure, sample, now.pressure);
  if(now.slide != before.slide)
    say(p, rack_event::slide, sample, now.slide);
  if(p.events[int(rack_event::bend)] && bend_of(now) != bend_of(before))
    say_bend(p, sample);
}

void note_rack_node::say_for_note(
    rack_pad& p, rack_pad::strike& s, const libremidi::ump& m, int64_t sample) noexcept
{
  const uint32_t w = m.data[0];
  const uint32_t status = (w >> 20) & 0xF;
  const bool heard = !p.fading && &s == &p.strikes.back();
  if(status == 0xA)
  {
    s.pressure = value_of(pressure, m);
    if(heard)
      say(p, rack_event::pressure, sample, s.pressure);
  }
  else if(is_midi2(m) && status == 0x6)
  {
    s.bend = value_of(bend, m);
    if(heard)
      say_bend(p, sample);
  }
  else if(is_midi2(m) && status == 0x0 && (w & 0xFF) == brightness)
  {
    s.slide = value_of(slide, m);
    if(heard)
      say(p, rack_event::slide, sample, s.slide);
  }
}

bool note_rack_node::has_room(rack_pad& p, std::size_t messages) noexcept
{
  const auto& to = p.out->messages;
  if(to.size() + p.strikes.size() + p.pedals_down + messages <= to.capacity())
    return true;
  p.refused.fetch_add(1, std::memory_order_relaxed);
  return false;
}

void note_rack_node::send(rack_pad& p, const libremidi::ump& m) noexcept
{
  if(has_room(p, 1))
    p.out->messages.push_back(m);
}

void note_rack_node::send_pedal(rack_pad& p, const libremidi::ump& m) noexcept
{
  const note_message n{m};
  uint16_t& channels = p.pedals[n.pitch * 16 + group_of(m)];
  const auto bit = uint16_t(1u << n.channel);
  if(const bool down = channels & bit; down == (n.kind == note_message::pedal_down))
    return send(p, m);

  if(n.kind == note_message::pedal_down)
  {
    // With the message that lets it go
    if(!has_room(p, 2))
      return;
    p.pedals_down++;
  }
  else
  {
    p.pedals_down--;
  }
  channels ^= bit;
  p.out->messages.push_back(m);
}

void note_rack_node::send_to_channel(const libremidi::ump& m) noexcept
{
  m_channels[group_of(m) * 16 + channel_of(m)][*channel_expression(m)] = m;
  m_held.for_each([&](int i) {
    auto& p = pad(i);
    if(ossia::any_of(p.strikes, [&](const auto& s) { return concerns(s, m); }))
      send(p, m);
  });
}

void note_rack_node::say_for_channel(
    expression e, const libremidi::ump& m, int64_t sample) noexcept
{
  m_held.for_each([&](int i) {
    auto& p = pad(i);
    if(e != bend)
      for(auto& s : p.strikes)
        if(concerns(s, m))
          (e == pressure ? s.pressure : s.slide) = value_of(e, m);
    if(p.fading || !concerns(p.strikes.back(), m))
      return;
    if(e == bend)
      say_bend(p, sample);
    else
      say(p, e == pressure ? rack_event::pressure : rack_event::slide, sample,
          value_of(e, m));
  });
}

void note_rack_node::show(int i, int64_t sample, bool on) noexcept
{
  auto& p = pad(i);
  const bool before = p.shown.on();
  p.shown.set(sample, on);
  p.open.store(on, std::memory_order_relaxed);
  if(before)
  {
    say(p, rack_event::off, sample, ossia::impulse{});
    say(p, rack_event::gate, sample, false);
  }
  if(on)
    say(p, rack_event::gate, sample, true);
}

bool note_rack_node::silence(rack_pad& p, int64_t sample) noexcept
{
  auto& to = p.out->messages;
  for(uint32_t gs = p.groups; gs != 0; gs &= gs - 1)
    for(uint32_t cs = p.channels; cs != 0; cs &= cs - 1)
    {
      const auto group = uint8_t(std::countr_zero(gs));
      const auto channel = uint8_t(std::countr_zero(cs));
      if(!has_room(p, 1))
        return false;
      push(
          to, sample, p.midi1,
          uint32_t(cmidi2_ump_midi1_cc(group, channel, all_sound_off, 0)),
          cmidi2_ump_midi2_cc(group, channel, all_sound_off, 0));
    }
  p.groups = 0;
  p.channels = 0;
  return true;
}

void note_rack_node::stop(int i, int64_t sample) noexcept
{
  auto& p = pad(i);
  auto& to = p.out->messages;
  silence(p, sample);
  while(!p.strikes.empty())
  {
    const auto s = p.strikes.back();
    p.strikes.pop_back();
    if(!shares_voice(p, s))
      push_note_off(to, sample, p.midi1, s);
  }
  p.sounding = false;
  p.fading = false;
  release(i);
  m_sounding.set(i, false);
  m_fading.set(i, false);
}

void note_rack_node::stop_until(int64_t sample) noexcept
{
  m_fading.for_each([&](int i) {
    if(const auto at = pad(i).stop_at; at <= sample)
      stop(i, at);
  });
}

void note_rack_node::cut(int i, int64_t sample) noexcept
{
  auto& p = pad(i);
  p.heard.set(sample, false);
  show(i, sample, false);
  p.stop_at = sample + m_fade;
  p.sounding = false;
  p.fading = true;
  m_sounding.set(i, false);
  m_fading.set(i, true);
}

void note_rack_node::hit(int i, int64_t sample) noexcept
{
  auto& p = pad(i);
  if(p.fading || (p.sounding && p.now.cuts_itself))
  {
    stop(i, sample);
    if(p.restrikes.size() < p.restrikes.capacity())
      p.restrikes.push_back(sample);
  }
  p.heard.set(sample, true);
  show(i, sample, true);
  say(p, rack_event::on, sample, ossia::impulse{});
  p.sounding = true;
  p.hits.fetch_add(1, std::memory_order_relaxed);
  m_sounding.set(i, true);
}

void note_rack_node::strike(int i, const libremidi::ump& m, bool asked) noexcept
{
  auto& p = pad(i);
  auto& to = p.out->messages;
  const uint32_t w = m.data[0];
  p.midi1 = (w >> 28) == CMIDI2_MESSAGE_TYPE_MIDI_1_CHANNEL;
  const int key = (w >> 8) & 0x7F;
  const int from_lowest = key - (m_layout.pads[i].note & 0x7F);
  rack_pad::strike s{
      .group = uint8_t((w >> 24) & 0xF),
      .channel = uint8_t((w >> 16) & 0xF),
      .key = uint8_t(key),
      .sent = uint8_t(std::clamp(p.now.sends + from_lowest, 0, 127)),
      .asked = asked};
  const auto known
      = ossia::find_if(p.strikes, [&](const auto& o) { return o.same_key(s); });
  // Of another key: the voice starts again
  const bool shared = known == p.strikes.end() && shares_voice(p, s);
  // With its own end
  if(!has_room(p, known != p.strikes.end() ? 1 : shared ? 3 : 2))
    return;
  const int master = master_of(s.group, s.channel);
  if(!ossia::any_of(p.strikes, [&](const auto& o) {
       return o.group == s.group && o.channel == s.channel;
     }))
  {
    // What the channel had before the note
    const auto recall = [&](int channel) {
      for(auto e : state(s.group, channel))
        if(e.data[0] != 0)
        {
          e.timestamp = m.timestamp;
          if(has_room(p, 3))
            to.push_back(e);
        }
    };
    if(master >= 0)
      recall(master);
    recall(s.channel);
  }
  const auto& own = state(s.group, s.channel)[slide];
  const auto& from = own.data[0] != 0 || master < 0 ? own : state(s.group, master)[slide];
  // Without it, the middle: where a sound controller is before it is touched.
  if(from.data[0] != 0)
    s.slide = value_of(slide, from);

  if(known != p.strikes.end())
  {
    std::rotate(known, known + 1, p.strikes.end());
    p.strikes.back() = s;
  }
  else
  {
    // The oldest one gives its place: it never stays without its end.
    if(shared)
      push_note_off(to, m.timestamp, p.midi1, s);
    if(p.strikes.size() == p.strikes.capacity())
    {
      const auto oldest = p.strikes.front();
      p.strikes.erase(p.strikes.begin());
      if(!oldest.same_voice(s) && !shares_voice(p, oldest))
        push_note_off(to, m.timestamp, p.midi1, oldest);
    }
    p.strikes.push_back(s);
  }
  p.groups |= uint16_t(1u << s.group);
  p.channels |= uint16_t(1u << s.channel);
  m_held.set(i, true);
  p.held.store(true, std::memory_order_relaxed);
  to.push_back(with_note(m, s.sent));

  say(p, rack_event::velocity, m.timestamp, velocity_of(m));
  say(p, rack_event::pressure, m.timestamp, s.pressure);
  say_bend(p, m.timestamp);
  say(p, rack_event::slide, m.timestamp, s.slide);
}

void note_rack_node::release(int i) noexcept
{
  m_held.set(i, false);
  pad(i).held.store(false, std::memory_order_relaxed);
}

bool note_rack_node::send_to_strikes(
    const libremidi::ump& m, int64_t sample, const pad_set& among, bool asked) noexcept
{
  const uint32_t w = m.data[0];
  const uint8_t group = (w >> 24) & 0xF, channel = (w >> 16) & 0xF, key = (w >> 8) & 0x7F;
  const bool ends = note_message{m}.kind == note_message::stop;
  bool found = false;
  (m_held & among).for_each([&](int i) {
    auto& p = pad(i);
    const auto matches = [&](const rack_pad::strike& s) {
      return s.key == key && s.channel == channel && s.group == group
             && s.asked == asked;
    };
    if(ends)
    {
      found |= end_strikes(i, m, sample, matches);
      return;
    }
    for(auto& s : p.strikes)
    {
      if(!matches(s))
        continue;
      found = true;
      send(p, with_note(m, s.sent));
      say_for_note(p, s, m, sample);
    }
  });
  return found;
}

template <typename Matches>
bool note_rack_node::end_strikes(
    int i, const libremidi::ump& off, int64_t sample, const Matches& matches) noexcept
{
  auto& p = pad(i);
  if(!ossia::any_of(p.strikes, matches))
    return false;
  if(p.now.toggled && p.shown.on())
  {
    for(auto& s : p.strikes)
      s.latched |= matches(s);
    return true;
  }
  for(auto it = p.strikes.begin(); it != p.strikes.end(); ++it)
    if(matches(*it)
       && !std::any_of(
           p.strikes.begin(), p.strikes.end(),
           [&](const auto& o) { return !matches(o) && o.same_voice(*it); })
       && !std::any_of(p.strikes.begin(), it, [&](const auto& o) {
            return matches(o) && o.same_voice(*it);
          }))
      p.out->messages.push_back(with_note(off, it->sent));

  const auto last = p.strikes.back();
  p.strikes.erase(
      std::remove_if(p.strikes.begin(), p.strikes.end(), matches), p.strikes.end());
  if(!p.strikes.empty())
  {
    if(!p.fading && !p.strikes.back().same_key(last))
      say_changes(p, last, sample);
    return true;
  }
  release(i);
  if(p.shown.on())
    close(i, closing_sample(p, sample));
  return true;
}

void note_rack_node::close(int i, int64_t sample) noexcept
{
  if(pad(i).now.takes_notes)
    show(i, sample, false);
  else
    cut(i, sample);
}

int64_t note_rack_node::closing_sample(const rack_pad& p, int64_t sample) noexcept
{
  // Even one that starts and ends at once is open for a sample.
  const auto& changes = p.shown.changes();
  const bool just_opened = !changes.empty() && changes.back().sample >= sample;
  return just_opened ? changes.back().sample + 1 : sample;
}

template <typename Matches>
void note_rack_node::end_toggled(int i, int64_t sample, const Matches& matches) noexcept
{
  auto& p = pad(i);
  for(std::size_t k = p.strikes.size(); k-- > 0;)
  {
    const auto s = p.strikes[k];
    if(!matches(s))
      continue;
    p.strikes.erase(p.strikes.begin() + k);
    if(!shares_voice(p, s))
      push_note_off(p.out->messages, sample, p.midi1, s);
  }
  if(!p.strikes.empty() || !p.shown.on())
    return;
  release(i);
  close(i, closing_sample(p, sample));
}

void note_rack_node::ask(int32_t pad, uint8_t velocity) noexcept
{
  // The starts leave room for the ends
  if(m_asked.size() < (velocity > 0 ? m_asked.capacity() / 2 : m_asked.capacity()))
    m_asked.push_back({pad, velocity});
  else if(velocity == 0)
    if(const auto it = ossia::find_if(
           m_layout.pads, [&](const auto& e) { return e.pad->id == pad; });
       it != m_layout.pads.end())
      it->pad->let_go = m_any_let_go = true;
}

void note_rack_node::end_asked(int i, int64_t sample) noexcept
{
  libremidi::ump off;
  off.data[0] = uint32_t(cmidi2_ump_midi1_note_off(0, 0, 0, 0));
  off.timestamp = sample;
  end_strikes(i, off, sample, [](const rack_pad::strike& s) { return s.asked; });
}

void note_rack_node::play_asked(int64_t sample) noexcept
{
  for(const auto& a : m_asked)
  {
    const auto it = ossia::find_if(
        m_layout.pads, [&](const auto& e) { return e.pad->id == a.pad; });
    if(it == m_layout.pads.end())
      continue;
    const int i = int(it - m_layout.pads.begin());
    if(a.velocity == 0)
    {
      end_asked(i, sample);
      continue;
    }
    pad_set only;
    only.set(i);
    libremidi::ump m;
    m.data[0] = uint32_t(cmidi2_ump_midi1_note_on(0, 0, it->note, a.velocity));
    m.timestamp = sample;
    play(&m, &m + 1, sample, only, true);
  }
  m_asked.clear();
  if(std::exchange(m_any_let_go, false))
    for(int i = 0; i < std::ssize(m_layout.pads); i++)
      if(std::exchange(pad(i).let_go, false))
        end_asked(i, sample);
}

void note_rack_node::play(
    libremidi::ump* begin, libremidi::ump* end, int64_t sample,
    const pad_set& among, bool asked) noexcept
{
  pad_set starts;
  bool any_start = false;
  bool any_left = false;
  bool any_channel = false;
  for(auto m = begin; m != end; ++m)
  {
    const note_message n{*m};
    if(n.kind == note_message::start)
    {
      const auto& answers = m_layout.answers[n.pitch];
      starts |= answers & among;
      any_start = true;
      if((answers & m_layout.playing).empty())
        unanswered[n.pitch / 32].fetch_or(
            uint32_t(1) << (n.pitch % 32), std::memory_order_relaxed);
    }
    else if(channel_expression(*m))
    {
      send_to_channel(*m);
      any_channel = true;
    }
    else if(!is_per_note(*m))
    {
      configure(*m);
      const bool pedal
          = n.kind == note_message::pedal_down || n.kind == note_message::pedal_up;
      m_layout.playing.for_each(
          [&](int i) { pedal ? send_pedal(pad(i), *m) : send(pad(i), *m); });
      if(silenced_channel(*m) >= 0)
        m_layout.playing.for_each([&](int i) {
          if(auto& s = pad(i).silences; s.size() < s.capacity())
            s.push_back({m->timestamp, (m->data[0] >> 8) & 0x7F});
        });
      if(silenced_channel(*m) >= 0)
        m_held.for_each([&](int i) {
          if(auto& p = pad(i); p.now.toggled && p.shown.on())
            end_toggled(
                i, sample, [&](const rack_pad::strike& s) { return concerns(s, *m); });
        });
    }
    else if(send_to_strikes(*m, sample, among, asked))
      m->data[0] = consumed;
    else
      any_left = true;
  }
  const auto say_channels = [&] {
    if(any_channel)
      for(auto m = begin; m != end; ++m)
        if(const auto e = channel_expression(*m))
          say_for_channel(*e, *m, sample);
  };
  if(!any_start)
    return say_channels();

  starts &= m_layout.enabled;
  pad_set ends;
  starts.for_each([&](int i) {
    if(const auto& p = pad(i); p.now.toggled && p.shown.on())
      ends.set(i);
  });
  starts -= ends;
  pad_set cuts;
  starts.for_each([&](int i) { cuts |= m_layout.pads[i].cuts; });
  ((cuts & m_sounding) - starts).for_each([&](int i) { cut(i, sample); });
  ends.for_each([&](int i) {
    if(pad(i).shown.on())
      end_toggled(i, sample, [](const auto&) { return true; });
  });
  starts &= m_layout.playing;
  starts.for_each([&](int i) { hit(i, sample); });

  for(auto m = begin; m != end; ++m)
    if(const note_message n{*m}; n.kind == note_message::start)
      (m_layout.answers[n.pitch] & starts).for_each([&](int i) { strike(i, *m, asked); });
  say_channels();

  // The end of a note that starts on the same sample
  if(any_left)
    for(auto m = begin; m != end; ++m)
      if(is_per_note(*m) && note_message{*m}.kind != note_message::start)
        send_to_strikes(*m, sample, among, asked);
}

void note_rack_node::restart_at(int64_t sample) noexcept
{
  (m_sounding | m_fading | m_held).for_each([&](int i) { stop(i, sample); });
  m_layout.playing.for_each([&](int i) {
    auto& p = pad(i);
    p.heard.set(sample, false);
    show(i, sample, false);
    if(p.restarts.size() < p.restarts.capacity())
      p.restarts.push_back(sample);
  });
}

void note_rack_node::run(const token_request&, exec_state_facade st) noexcept
{
  if(!std::exchange(m_first, false))
    return;
  const int64_t frames = std::max(1, st.bufferSize());
  m_last_sample = frames - 1;
  m_fade = std::max<int64_t>(1, std::llround(st.sampleRate() * fade_seconds));

  (m_sounding - m_layout.enabled).for_each([&](int i) { cut(i, 0); });
  m_layout.playing.for_each([&](int i) {
    auto& p = pad(i);
    if(std::exchange(p.owes_end, false))
    {
      say(p, rack_event::off, 0, ossia::impulse{});
      say(p, rack_event::gate, 0, false);
    }
    if(!p.now.toggled && p.shown.on())
    {
      if(p.strikes.empty())
        close(i, 0);
      else if(ossia::any_of(p.strikes, [](const auto& s) { return s.latched; }))
        end_toggled(i, 0, [](const auto& s) { return s.latched; });
    }
    // What had no room when it was cut
    if(p.groups != 0 && !p.sounding && !p.fading)
      silence(p, 0);
  });

  const requested_frames requested{*this, st};
  const int64_t start = requested.first();
  const auto play_all_asked = [&] {
    if(m_asked.empty() || start < 0)
      return;
    stop_until(start);
    play_asked(start);
  };

  auto& messages = in->messages;
  for(auto& m : messages)
    m.timestamp = std::clamp<int64_t>(m.timestamp, 0, frames - 1);
  sort_messages(messages, 1);
  requested.keep_inside(messages);

  auto m = messages.data();
  const auto last = m + messages.size();
  const auto play_until = [&](int64_t sample) {
    while(m != last && m->timestamp < sample)
    {
      const auto first = m;
      for(; m != last && m->timestamp == first->timestamp; ++m)
        if(channel_of(*m) == 0 && note_message{*m}.kind == note_message::start)
          m_zones[group_of(*m)].plays_first = true;
      stop_until(first->timestamp);
      play(first, m, first->timestamp, all_pads);
    }
  };
  for(const auto& tk : requested_tokens)
  {
    if(!tk.restarts)
      continue;
    const auto at = std::clamp<int64_t>(st.timings(tk).start_sample, 0, frames - 1);
    if(at > start)
      play_all_asked();
    play_until(at);
    stop_until(at);
    restart_at(at);
  }
  play_all_asked();
  play_until(never);
  stop_until(frames - 1);

  m_fading.for_each([&](int i) { pad(i).stop_at -= frames; });
  m_layout.playing.for_each([&](int i) {
    pad(i).heard.finish(*st.impl);
    pad(i).shown.finish(*st.impl);
  });
}

namespace
{
template <typename In, typename Out>
class rack_mix : public effect_node_ports<In, Out, 1>
{
public:
  explicit rack_mix(std::shared_ptr<rack_pad> p)
      : pad{std::move(p)}
  {
  }
  std::string label() const noexcept override { return "rack_mix"; }

protected:
  //! Whether the pad has nothing left of what it had, or this mix is new. The pad
  //! is only read from there on: until then it changes on another thread than the
  //! one that makes the mix.
  bool renewed() noexcept
  {
    const auto before = std::exchange(generation, pad->generation);
    return before != pad->generation;
  }

  const std::shared_ptr<rack_pad> pad;
  std::optional<uint32_t> generation;
};

class rack_audio_mix final : public rack_mix<audio_inlet, audio_outlet>
{
public:
  explicit rack_audio_mix(std::shared_ptr<rack_pad> p)
      : rack_mix{std::move(p)}
  {
    m_channels.reserve(64);
  }

  void start() noexcept override
  {
    m_level = 0.;
    m_tail = 0.;
    m_channels.clear();
  }

  void run(const token_request& tk, exec_state_facade st) noexcept override
  {
    if(tk.restarts)
      start();
    const window w{tk, st};
    const audio_port& i = *in[0];
    audio_port& o = *out;
    const double step
        = 1. / std::max(1., std::round(st.sampleRate() * note_rack_node::fade_seconds));

    if(!generation)
    {
      volume = pad->now.volume;
      pan = pad->now.pan;
    }
    if(renewed())
    {
      m_level = 0.;
      hold();
    }
    // What the pad had may have more channels than what it has.
    const std::size_t channels
        = std::max(i.channels(), m_tail > 0. ? m_channels.size() : 0);
    make_channels(o, channels, st.bufferSize());
    if(channels > m_channels.size())
      m_channels.resize(std::min(channels, m_channels.capacity()));

    const double frames = std::max<int64_t>(1, w.to - w.from);
    const double d_volume = (pad->now.volume - volume) / frames;
    const double d_pan = (pad->now.pan - pan) / frames;

    std::size_t next = 0;
    const auto& restrikes = pad->restrikes;
    while(next < restrikes.size() && restrikes[next] < w.from)
      next++;

    pad->heard.for_each_part(w.from, w.to, [&](int64_t a, int64_t b, bool on, float) {
      while(a < b)
      {
        int64_t to = b;
        if(next < restrikes.size())
        {
          if(restrikes[next] == a)
          {
            hold();
            next++;
          }
          if(next < restrikes.size())
            to = std::clamp(restrikes[next], a + 1, b);
        }
        if(on)
          m_level = 1.;
        render(i, o, w, a, to, on ? 0. : step, step, d_volume, d_pan);
        a = to;
      }
    });
    volume = pad->now.volume;
    pan = pad->now.pan;
  }

private:
  struct channel
  {
    //! The last sample that was heard, and the one that fades.
    double last{};
    double held{};
  };

  //! The sound jumps there: what was heard fades from where it is.
  void hold() noexcept
  {
    bool any = false;
    for(auto& c : m_channels)
    {
      c.held = c.last;
      any |= c.last != 0.;
    }
    m_tail = any ? 1. : 0.;
  }

  void render(
      const audio_port& i, audio_port& o, const window& w, int64_t from, int64_t to,
      double close, double fade, double d_volume, double d_pan) noexcept
  {
    const std::size_t channels = o.channels();
    if(m_level <= 0. && m_tail <= 0.)
    {
      for(auto& c : m_channels)
        c.last = 0.;
      return;
    }
    double level = m_level, tail = m_tail;
    for(std::size_t c = 0; c < channels; c++)
    {
      const auto src = source(i, c, w.to);
      auto& dst = o.channel(c);
      channel* const ch = c < m_channels.size() ? &m_channels[c] : nullptr;
      const double held = ch ? ch->held : 0.;
      double v = volume + d_volume * (from - w.from);
      double p = pan + d_pan * (from - w.from);
      level = m_level;
      tail = m_tail;
      for(int64_t k = from; k < to; k++)
      {
        v += d_volume;
        p += d_pan;
        level = std::max(0., level - close);
        double side = 1.;
        if(channels == 2)
          side = c == 0 ? std::min(1., 1. - p) : std::min(1., 1. + p);
        dst[k] = (src ? (*src)[k] * level * v * side : 0.) + held * tail;
        tail = std::max(0., tail - fade);
      }
      if(ch && to > from)
        ch->last = dst[to - 1];
    }
    if(channels == 0)
    {
      level = std::max(0., level - close * (to - from));
      tail = std::max(0., tail - fade * (to - from));
    }
    m_level = level;
    m_tail = tail;
  }

  std::vector<channel> m_channels;
  double m_level{};
  double m_tail{};
  double volume{1.};
  double pan{0.};
};

class rack_midi_mix final : public rack_mix<midi_inlet, midi_outlet>
{
public:
  explicit rack_midi_mix(std::shared_ptr<rack_pad> p)
      : rack_mix{std::move(p)}
  {
    out->messages.reserve(256);
  }
  void start() noexcept override { held.clear(); }

  void run(const token_request&, exec_state_facade) noexcept override
  {
    if(!std::exchange(m_first, false))
      return;
    auto& o = out->messages;
    const auto release = [&](int64_t sample) {
      held.release(o, sample);
      held.clear();
    };
    if(renewed())
      release(0);
    with_changes(
        pad->heard, in[0]->messages, true,
        [&](const step_gate::change& c) {
      if(!c.on)
        release(c.sample);
    },
        [&](const libremidi::ump& m, bool on) {
      const note_message n{m};
      if(n.ends() ? !n.held(held) : !on && !silences(m))
        return;
      held.track(m);
      o.push_back(m);
    });
  }

private:
  bool silences(const libremidi::ump& m) const noexcept
  {
    return silenced_channel(m) >= 0
           && ossia::contains(
               pad->silences,
               rack_pad::silence{m.timestamp, (m.data[0] >> 8) & 0x7F});
  }
  midi_group_tracker held;
};

class rack_value_mix final : public rack_mix<value_inlet, value_outlet>
{
public:
  using rack_mix::rack_mix;
  void start() noexcept override { last.valid = false; }

  void run(const token_request&, exec_state_facade st) noexcept override
  {
    if(!std::exchange(m_first, false))
      return;
    if(renewed())
      start();
    // A pad that opens on the last sample closes on the one after.
    const int64_t last_sample = std::max(1, st.bufferSize()) - 1;
    auto& data = in[0]->get_data();
    const auto& changes = pad->shown.changes();
    std::size_t restarted = 0;
    const auto restart = [&](int64_t sample) {
      for(; restarted < pad->restarts.size() && pad->restarts[restarted] <= sample;
          restarted++)
        start();
    };
    std::size_t next = 0;
    bool on = pad->shown.before();
    const auto apply = [&](const step_gate::change& c, bool same_sample) {
      restart(c.sample);
      on = c.on;
      if(on && last.valid && !same_sample)
        out->write_value(last.value, c.sample);
      else if(!on && pad->now.back_to.valid())
        out->write_value(pad->now.back_to, std::min(c.sample, last_sample));
    };
    for(auto& v : data)
    {
      for(; next < changes.size() && changes[next].sample <= v.timestamp; next++)
        apply(changes[next], changes[next].sample == v.timestamp);
      restart(v.timestamp);
      // Something that happens is not a state to come back to.
      if(!v.value.target<ossia::impulse>())
        last.set(v.value);
      if(on)
        out->write_value(std::move(v.value), v.timestamp);
    }
    for(; next < changes.size(); next++)
      apply(changes[next], false);
    restart(never);
  }

private:
  last_value last;
};
}

std::shared_ptr<effect_node> make_rack_mix(int kind, std::shared_ptr<rack_pad> pad)
{
  switch(kind)
  {
    case audio_port::which:
      return std::make_shared<rack_audio_mix>(std::move(pad));
    case midi_port::which:
      return std::make_shared<rack_midi_mix>(std::move(pad));
    case value_port::which:
      return std::make_shared<rack_value_mix>(std::move(pad));
    default:
      return {};
  }
}
}
