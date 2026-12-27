#pragma once
#include <ossia/dataflow/midi_note_tracker.hpp>
#include <ossia/dataflow/midi_port.hpp>
#include <ossia/network/value/value.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

/**
 * What the nodes that open and close at given samples do with the messages that
 * go through them.
 */
namespace ossia::step_detail
{
struct note_message
{
  enum kind_t : uint8_t
  {
    other,
    start,
    stop,
    pedal_down,
    pedal_up
  };
  kind_t kind{other};
  uint8_t channel{};
  //! Of a pedal: midi_note_tracker::pedal_index.
  uint8_t pitch{};
  uint8_t group{};
  bool midi1{};

  explicit note_message(const libremidi::ump& m) noexcept
  {
    const uint32_t w = m.data[0];
    const uint32_t type = w >> 28;
    midi1 = type == CMIDI2_MESSAGE_TYPE_MIDI_1_CHANNEL;
    if(!midi1 && type != CMIDI2_MESSAGE_TYPE_MIDI_2_CHANNEL)
      return;
    const uint32_t status = (w >> 20) & 0xF;
    group = (w >> 24) & 0xF;
    channel = (w >> 16) & 0xF;
    pitch = (w >> 8) & 0x7F;
    if((status & 0xE) == 0x8)
      kind = (status & 1) && !(midi1 && (w & 0x7F) == 0) ? start : stop;
    else if(const int pedal = midi_note_tracker::pedal_index(pitch);
            status == 0xB && pedal >= 0)
    {
      kind = (midi1 ? (w & 0x7F) >= 64 : m.data[1] >= 0x80000000u) ? pedal_down
                                                                     : pedal_up;
      pitch = uint8_t(pedal);
    }
  }

  //! It ends what a stream may hold: never lost, whatever is closed or full.
  bool ends() const noexcept { return kind == stop || kind == pedal_up; }

  bool is_pedal() const noexcept { return kind == pedal_down || kind == pedal_up; }

  //! Of a note or a pedal
  midi_group_tracker::key key() const noexcept
  {
    if(is_pedal())
      return {
          group, uint8_t(midi_note_tracker::channels * midi_note_tracker::pitches / 64),
          uint64_t(1) << (pitch * midi_note_tracker::channels + channel)};
    return {
        group, uint8_t(channel * 2 + pitch / 64), uint64_t(1) << (pitch % 64)};
  }
  bool held(const midi_group_tracker& t) const noexcept { return t.holds(key()); }
};

//! The channel of an All Sound Off or of an All Notes Off, -1 for the rest.
inline int silenced_channel(const libremidi::ump& m) noexcept
{
  const uint32_t w = m.data[0];
  const uint32_t type = w >> 28;
  if(type != CMIDI2_MESSAGE_TYPE_MIDI_1_CHANNEL
     && type != CMIDI2_MESSAGE_TYPE_MIDI_2_CHANNEL)
    return -1;
  const uint32_t controller = (w >> 8) & 0x7F;
  return ((w >> 20) & 0xF) == 0xB && (controller == 120 || controller == 123)
             ? int((w >> 16) & 0xF)
             : -1;
}

using midi_messages = value_vector<libremidi::ump>;

//! In time order: what is at the same sample keeps its order. The messages come
//! from few streams that are each in order: little moves.
inline void sort_messages(midi_messages& m, std::size_t from) noexcept
{
  for(std::size_t i = std::max<std::size_t>(from, 1); i < m.size(); i++)
  {
    if(m[i].timestamp >= m[i - 1].timestamp)
      continue;
    const auto x = m[i];
    std::size_t j = i;
    for(; j > 0 && m[j - 1].timestamp > x.timestamp; j--)
      m[j] = m[j - 1];
    m[j] = x;
  }
}

//! Goes over the changes of a gate along with the messages of a stream.
template <typename Gate, typename Change, typename Message>
void with_changes(
    const Gate& gate, const midi_messages& messages, bool off_first,
    Change&& change, Message&& message) noexcept
{
  const auto& changes = gate.changes();
  bool on = gate.before();
  std::size_t next = 0;
  const auto apply = [&](const auto& c) {
    on = c.on;
    change(c);
  };
  for(const auto& m : messages)
  {
    for(; next < changes.size(); next++)
    {
      const auto& c = changes[next];
      if(c.sample > m.timestamp)
        break;
      // The answers of a lane to the end of its notes come at the same sample.
      if(off_first && !c.on && c.sample == m.timestamp && note_message{m}.ends())
        break;
      apply(c);
    }
    message(m, on);
  }
  for(; next < changes.size(); next++)
    apply(changes[next]);
}

//! The notes that a stream holds, as they were started. Unlike in
//! midi_note_tracker, a channel that is told to be silent holds none: these are
//! to be started again.
class held_notes
{
public:
  void clear() noexcept { m_notes.clear(); }

  void track(const libremidi::ump& m) noexcept
  {
    m_notes.track(m);
    if(const int channel = silenced_channel(m); channel >= 0)
    {
      auto& notes = m_notes.held[(m.data[0] >> 24) & 0xF].notes;
      notes[channel * 2] = 0;
      notes[channel * 2 + 1] = 0;
    }
    if(const note_message n{m}; n.kind == note_message::start)
    {
      const uint32_t w = m.data[0];
      const bool midi1 = w >> 28 == CMIDI2_MESSAGE_TYPE_MIDI_1_CHANNEL;
      m_started[n.channel * midi_note_tracker::pitches + n.pitch]
          = {.velocity = midi1 ? uint16_t(w & 0x7F) : uint16_t(m.data[1] >> 16),
             .midi1 = midi1};
    }
  }

  //! Starts them again, under the pedals that are down.
  void play(midi_messages& out, int64_t timestamp) const
  {
    m_notes.for_each_used([&](int g) { play(out, timestamp, uint8_t(g)); });
  }

private:
  void play(midi_messages& out, int64_t timestamp, uint8_t group) const
  {
    const auto& held = m_notes.held[group];
    for(uint64_t ps = held.pedals; ps != 0; ps &= ps - 1)
    {
      const int key = std::countr_zero(ps);
      const auto channel = uint8_t(key % midi_note_tracker::channels);
      const auto controller
          = midi_note_tracker::pedal_controllers[key / midi_note_tracker::channels];
      push(
          out, timestamp, held.midi1,
          cmidi2_ump_midi1_cc(group, channel, controller, 127),
          cmidi2_ump_midi2_cc(group, channel, controller, 0xFFFFFFFF));
    }
    for(std::size_t w = 0; w < held.notes.size(); w++)
      for(uint64_t bits = held.notes[w]; bits != 0; bits &= bits - 1)
      {
        const int key = int(w) * 64 + std::countr_zero(bits);
        const auto channel = uint8_t(key / midi_note_tracker::pitches);
        const auto pitch = uint8_t(key % midi_note_tracker::pitches);
        const auto& n = m_started[key];
        push(
            out, timestamp, n.midi1,
            cmidi2_ump_midi1_note_on(group, channel, pitch, n.velocity & 0x7F),
            cmidi2_ump_midi2_note_on(group, channel, pitch, 0, n.velocity, 0));
      }
  }

  //! Of the last one of its channel and pitch, whatever its group
  struct started
  {
    uint16_t velocity{};
    bool midi1{};
  };

  static void
  push(midi_messages& out, int64_t timestamp, bool midi1, uint32_t m1, int64_t m2)
  {
    libremidi::ump u;
    if(midi1)
      u.data[0] = m1;
    else
      cmidi2_reverse(m2, u.data);
    u.timestamp = timestamp;
    out.push_back(u);
  }

  midi_group_tracker m_notes;
  std::array<started, midi_note_tracker::channels * midi_note_tracker::pitches>
      m_started{};
};

struct last_value
{
  ossia::value value;
  bool valid{};
  void set(const ossia::value& v)
  {
    value = v;
    valid = true;
  }
};
}
