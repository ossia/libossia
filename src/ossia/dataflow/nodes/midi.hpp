#pragma once
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/detail/flat_multiset.hpp>

#include <libremidi/ump_events.hpp>

#include <algorithm>
#include <functional>
#include <utility>

namespace ossia::nodes
{

using midi_size_t = uint8_t;
struct note_data
{
  time_value start{};
  time_value duration{};

  midi_size_t pitch{};
  midi_size_t velocity{};
};

inline bool is_note_off(const libremidi::ump& m) noexcept
{
  return (m.get_status_code() & 0xF0) == 0x80;
}

inline time_value note_end(const note_data& n) noexcept
{
  return n.start + n.duration;
}

struct note_comparator
{
  using is_transparent = std::true_type;
  bool operator()(const note_data& lhs, const note_data& rhs) const
  {
    return lhs.start < rhs.start;
  }
  bool operator()(const note_data& lhs, int64_t rhs) const
  {
    return lhs.start.impl < rhs;
  }
};

//! Forward playback finds the notes to start by their start date; going
//! backwards it is their end date that is crossed first, hence a second index.
struct note_end_comparator
{
  using is_transparent = std::true_type;
  bool operator()(const note_data& lhs, const note_data& rhs) const
  {
    return note_end(lhs) < note_end(rhs);
  }
  bool operator()(const note_data& lhs, int64_t rhs) const
  {
    return note_end(lhs).impl < rhs;
  }
};

class midi final : public ossia::nonowning_graph_node
{
  ossia::midi_outlet midi_out;

public:
  using note_set = ossia::flat_multiset<note_data, note_comparator>;
  using note_end_set = ossia::flat_multiset<note_data, note_end_comparator>;
  explicit midi(int64_t notes)
  {
    m_outlets.push_back(&midi_out);
    int64_t to_reserve = std::max(notes * 1.1, 128.);
    m_notes.reserve(to_reserve);
    m_orig_notes.reserve(to_reserve);
    m_by_end.reserve(to_reserve);
    m_playing_notes.reserve(to_reserve);
    m_to_stop.reserve(64);
    m_to_resume.reserve(64);
  }

  ~midi() override = default;

  std::string label() const noexcept override { return "midi"; }

  void set_channel(int c) { m_channel = c - 1; }

  void add_note(note_data nd)
  {
    m_orig_notes.insert(nd);
    m_by_end.insert(nd);
    // The playing scan takes start >= t.prev_date, and m_prev_date is where the
    // next tick starts: a note landing exactly there is still to be played.
    // With a strict comparison it was dropped, and every note at date 0 with it.
    if(nd.start >= m_prev_date)
    {
      m_notes.insert(nd);
    }
  }

  // The comparators only order on one date: erasing by key would remove every
  // note sharing it, and find() could return a note of another pitch.
  template <typename Set>
  static bool erase_exact(Set& set, const note_data& nd)
  {
    auto [first, last] = set.equal_range(nd);
    for(auto it = first; it != last; ++it)
    {
      if(it->pitch == nd.pitch)
      {
        set.erase(it);
        return true;
      }
    }
    return false;
  }

  template <typename Set>
  static bool contains_exact(const Set& set, const note_data& nd)
  {
    auto [first, last] = set.equal_range(nd);
    for(auto it = first; it != last; ++it)
      if(it->pitch == nd.pitch)
        return true;
    return false;
  }

  void remove_note(note_data nd)
  {
    erase_exact(m_orig_notes, nd);
    erase_exact(m_by_end, nd);
    erase_exact(m_notes, nd);
    if(erase_exact(m_playing_notes, nd))
      m_to_stop.insert(nd);
  }

  void replace_notes(note_set&& notes)
  {
    for(auto& note : m_playing_notes)
      m_to_stop.insert(note);
    m_playing_notes.clear();

    m_to_resume.clear();

    using namespace std;
    swap(m_orig_notes, notes);
    rebuild_end_index();
    m_notes.clear();

    auto start_it = m_orig_notes.lower_bound(m_prev_date.impl);
    if(start_it != m_orig_notes.end())
    {
      m_notes.tree().get_sequence_ref().assign(start_it, m_orig_notes.end());
    }
  }

  //! Moves the playhead before the next tick runs.
  void transport(ossia::time_value date)
  {
    requestTransport = true;
    m_transport_date = date;
  }

  void transport_impl(ossia::time_value date)
  {
    // Whatever was playing has to be released: the playhead no longer follows
    // from it.
    m_to_stop.insert(m_playing_notes.begin(), m_playing_notes.end());
    m_playing_notes.clear();
    m_to_resume.clear();

    // Everything starting at or after the new position is to be played again,
    // and a note the position lands inside of is resumed from its middle -
    // the note-on scan can never pick those up, since it only matches notes
    // starting at or after the beginning of a tick.
    const auto first = m_orig_notes.lower_bound(date.impl);
    m_notes.tree().get_sequence_ref().assign(first, m_orig_notes.end());
    for(auto it = m_orig_notes.begin(); it != first; ++it)
      if(note_end(*it) > date)
        m_to_resume.insert(*it);

    m_prev_date = date;
  }

  void update_note(note_data oldNote, note_data newNote)
  {
    // OPTIMIZEME
    remove_note(oldNote);
    add_note(newNote);
  }

  void set_notes(note_set&& notes)
  {
    m_notes = std::move(notes);
    m_orig_notes = m_notes;
    rebuild_end_index();

    auto max_it = m_notes.lower_bound({m_prev_date});
    if(max_it != m_notes.begin()) // TODO handle the begin case correctly
      m_notes.erase(m_notes.begin(), max_it);
  }

  bool mustStop{};
  bool requestTransport{};

  //! Whether anything may still sound: played, or resumed, by the ticks run.
  [[nodiscard]] bool holds_notes() const noexcept
  {
    return !m_playing_notes.empty() || !m_to_stop.empty();
  }

private:
  void rebuild_end_index()
  {
    m_by_end.clear();
    m_by_end.insert(m_orig_notes.begin(), m_orig_notes.end());
  }

  //! Notes the playhead landed inside of after a transport: they are entered
  //! from the beginning of the tick rather than from their own start date.
  void resume_notes(ossia::midi_port& mp, int64_t tick_start)
  {
    for(const note_data& note : m_to_resume)
    {
      mp.messages.push_back(
          libremidi::from_midi1::note_on(m_channel, note.pitch, note.velocity));
      mp.messages.back().timestamp = tick_start;
      m_playing_notes.insert(note);
    }
    m_to_resume.clear();
  }

  //! Reverse playback, the mirror of the forward pass: going backwards a note
  //! is entered when its end date is crossed and left when its start date is,
  //! so it sounds over the same span of the timeline in both directions.
  void rewind(
      const ossia::token_request& t, ossia::midi_port& mp, double samplesratio,
      int64_t tick_start)
  {
    // physical_write_duration divides an absolute duration by a signed speed,
    // so it comes out negative when rewinding.
    const auto tick_end
        = tick_start + std::abs(t.physical_write_duration(samplesratio));
    const auto stamp = [&](time_value at) {
      return std::clamp(
          t.to_physical_time_in_tick(at, samplesratio), tick_start,
          std::max(tick_start, tick_end - 1));
    };

    // Enter the notes whose end the playhead went back over, from their tail.
    // ]date; prev_date] : an end landing exactly on prev_date was not sounding
    // there, the interval of a note being [start; end[.
    {
      const note_data lo{t.date, 0_tv};
      const note_data hi{t.prev_date, 0_tv};
      for(auto it = m_by_end.upper_bound(lo), last = m_by_end.upper_bound(hi);
          it != last; ++it)
      {
        if(contains_exact(m_playing_notes, *it))
          continue;

        mp.messages.push_back(
            libremidi::from_midi1::note_on(m_channel, it->pitch, it->velocity));
        mp.messages.back().timestamp = stamp(note_end(*it));

        m_playing_notes.insert(*it);
        erase_exact(m_notes, *it);
      }
    }

    // Leave the ones whose start it went back over. After entering, so that a
    // note falling entirely inside this tick is played then released, the same
    // way the forward pass handles a note shorter than its tick.
    for(auto it = m_playing_notes.begin(); it != m_playing_notes.end();)
    {
      if(it->start > t.date)
      {
        mp.messages.push_back(
            libremidi::from_midi1::note_off(m_channel, it->pitch, 0));
        mp.messages.back().timestamp = stamp(it->start);
        it = m_playing_notes.erase(it);
      }
      else
      {
        ++it;
      }
    }

    // Everything the playhead went back over the start of has to be playable
    // again. Exactly once: m_notes is a multiset, and a note that had not been
    // played yet is still in it.
    const auto first = m_orig_notes.upper_bound({t.date});
    const auto last = m_orig_notes.upper_bound({t.prev_date});
    for(auto it = first; it != last; ++it)
    {
      erase_exact(m_notes, *it);
      m_notes.insert(*it);
    }
  }

  //! The sample of the tick a date falls on. A date inside the tick can
  //! map to a sample past the span the tick was handed, which belongs to the
  //! next tick.
  static int64_t stamp_in_tick(
      const ossia::token_request& t, time_value at, double samplesratio,
      int64_t tick_start) noexcept
  {
    const auto tick_end
        = tick_start + std::abs(t.physical_write_duration(samplesratio));
    return std::clamp(
        t.to_physical_time_in_tick(at, samplesratio), tick_start,
        std::max(tick_start, tick_end - 1));
  }

  //! Note-offs for every note whose end date has been reached.
  //! Overdue ends (the note both started and finished inside a single tick, or
  //! a tick was skipped) are stamped at the beginning of the tick instead of
  //! being dropped: t.in_range() can never become true for them again.
  void stop_finished_notes(
      const ossia::token_request& t, ossia::midi_port& mp, double samplesratio,
      int64_t tick_start)
  {
    for(auto it = m_playing_notes.begin(); it != m_playing_notes.end();)
    {
      const note_data& note = *it;
      const auto end_time = note.start + note.duration;

      if(end_time < t.date)
      {
        mp.messages.push_back(libremidi::from_midi1::note_off(m_channel, note.pitch, 0));
        mp.messages.back().timestamp
            = stamp_in_tick(t, end_time, samplesratio, tick_start);

        it = m_playing_notes.erase(it);
      }
      else
      {
        ++it;
      }
    }
  }

  void run(const ossia::token_request& t, ossia::exec_state_facade e) noexcept override
  {
    ossia::midi_port& mp = *midi_out;

    struct scope_guard
    {
      midi& self;
      const ossia::token_request& t;
      ossia::midi_port& mp;
      std::size_t first_message;
      ~scope_guard()
      {
        // Consumers (VST3 event lists, MIDI outputs...) expect events in
        // chronological order, and a note-off must win over a note-on sharing
        // its timestamp, else back-to-back notes on the same pitch cancel out.
        // Inserted in place: std::stable_sort takes a buffer from the heap.
        const auto before = [](const auto& lhs, const auto& rhs) {
          if(lhs.timestamp != rhs.timestamp)
            return lhs.timestamp < rhs.timestamp;
          return is_note_off(lhs) && !is_note_off(rhs);
        };
        const auto begin = mp.messages.begin() + first_message;
        for(auto it = begin; it != mp.messages.end(); ++it)
          if(it != begin && before(*it, *(it - 1)))
            std::rotate(std::upper_bound(begin, it, *it, before), it, it + 1);

        self.m_prev_date = t.date;
      }
    } guard{*this, t, mp, mp.messages.size()};

    const auto samplesratio = e.modelToSamples();
    const auto tick_start = t.physical_start(samplesratio);

    if(t.discontinuity)
      transport_impl(t.prev_date);
    else if(requestTransport)
      transport_impl(m_transport_date);
    requestTransport = false;

    play(t, mp, samplesratio, tick_start);

    // The run is cut at the end of this tick. When another one starts right
    // there, it releases the notes on its first sample.
    if(t.end_discontinuous && !restarts_after(t, samplesratio))
    {
      const auto tick_end
          = tick_start + std::abs(t.physical_write_duration(samplesratio));
      const auto stop = [&](const note_data& note) {
        mp.messages.push_back(libremidi::from_midi1::note_off(m_channel, note.pitch, 0));
        mp.messages.back().timestamp = std::max(tick_start, tick_end - 1);
      };
      for(const auto& note : m_playing_notes)
        stop(note);
      m_playing_notes.clear();
    }
  }

  bool restarts_after(const ossia::token_request& t, double samplesratio) const noexcept
  {
    const auto* first = requested_tokens.data();
    const auto* last = first + requested_tokens.size();
    if(std::less<>{}(&t, first) || !std::less<>{}(&t + 1, last))
      return false;
    const auto& next = *(&t + 1);
    return next.discontinuity
           && next.physical_start(samplesratio)
                  == t.physical_start(samplesratio)
                         + std::abs(t.physical_write_duration(samplesratio));
  }

  void play(
      const ossia::token_request& t, ossia::midi_port& mp, double samplesratio,
      int64_t tick_start) noexcept
  {
    for(const note_data& note : m_to_stop)
    {
      mp.messages.push_back(libremidi::from_midi1::note_off(m_channel, note.pitch, 0));
      mp.messages.back().timestamp = tick_start;
    }
    m_to_stop.clear();

    if(mustStop)
    {
      for(auto& note : m_playing_notes)
      {
        mp.messages.push_back(libremidi::from_midi1::note_off(m_channel, note.pitch, 0));
        mp.messages.back().timestamp = tick_start;
      }

      m_notes = m_orig_notes;
      m_playing_notes.clear();
      m_to_resume.clear();

      mustStop = false;
    }
    else
    {
      // Not when rewinding: everything may well have been played already, and
      // going back over it is exactly what has to bring it back.
      if(!t.backward() && m_notes.empty() && m_playing_notes.empty()
         && m_to_resume.empty())
        return;

      resume_notes(mp, tick_start);

      if(t.backward())
      {
        rewind(t, mp, samplesratio, tick_start);
      }
      else if(t.forward())
      {
        stop_finished_notes(t, mp, samplesratio, tick_start);

        // Look for all the messages
        auto max_it = m_notes.lower_bound({t.date});
        for(auto it = m_notes.begin(); it < max_it;)
        {
          note_data& note = const_cast<note_data&>(*it);
          auto start_time = note.start;
          if(start_time >= t.prev_date && start_time < t.date)
          {
            // Send note_on
            mp.messages.push_back(
                libremidi::from_midi1::note_on(m_channel, note.pitch, note.velocity));
            mp.messages.back().timestamp
                = stamp_in_tick(t, start_time, samplesratio, tick_start);

            m_playing_notes.insert(note);
            it = m_notes.erase(it);
            max_it = std::lower_bound(
                it, m_notes.end(), t.date.impl + 1, note_comparator{});
          }
          else
          {
            ++it;
          }
        }

        // Notes short enough to begin and end inside this tick were not in
        // m_playing_notes when the first pass ran: stop them here.
        stop_finished_notes(t, mp, samplesratio, tick_start);
      }
    }
  }

  note_set m_notes;
  note_set m_orig_notes;
  note_set m_playing_notes;
  note_set m_to_stop;
  note_set m_to_resume;
  note_end_set m_by_end;
  time_value m_prev_date{};
  time_value m_transport_date{};

  int m_channel{};
};

class midi_node_process final : public ossia::node_process
{
public:
  using ossia::node_process::node_process;

  // The interval gives transport_impl the date of the parent (a seek, or the
  // process added while its box plays), which maps to the notes the way the
  // tokens of state() do, so a process joining a playing box plays in step
  // with it.
  void state(const ossia::token_request& tok) override
  {
    // Looping or the start offset changed since the notes were last placed:
    // the playhead is elsewhere in them
    if(m_started || !placed_with_current_settings()) [[unlikely]]
    {
      m_started = false;
      remember_settings();
      ossia::token_request moved = tok;
      moved.discontinuity = true;
      state_placed(moved);
    }
    else
    {
      state_placed(tok);
    }
  }

  void state_placed(const ossia::token_request& tok)
  {
    if(!this->m_loops)
      return node_process::state(tok);
    tok.loop(
        this->m_start_offset, this->m_loop_duration,
        [this](const ossia::token_request& tr) {
      if(this->m_start_offset >= ossia::time_value{})
        state_impl(tr);
      else if(ossia::token_request clipped; tr.clip_before_zero(clipped))
        state_impl(clipped);
    }, [](ossia::time_value) { });
  }

  void transport_impl(ossia::time_value date) override
  {
    midi& n = *static_cast<midi*>(node.get());
    remember_settings();
    // Otherwise what was requested before the jump plays first, and the next
    // token carries it.
    if(n.requested_tokens.empty())
      n.transport(notesTime(date));
  }

  void start() override
  {
    remember_settings();
    m_started = true;
    node_process::start();
  }

  //! Where a date of the parent falls in the notes
  ossia::time_value notesTime(ossia::time_value date) const noexcept
  {
    const int64_t loop = this->m_loop_duration.impl;
    if(!this->m_loops || loop <= 0)
      return this->m_start_offset + date;
    const int64_t in_loop = ((date.impl % loop) + loop) % loop;
    return this->m_start_offset + ossia::time_value{in_loop};
  }

  void stop() override
  {
    midi& n = *static_cast<midi*>(node.get());
    if(n.requested_tokens.empty())
    {
      // The next run places the notes: those of a seek before this are not heard.
      n.requestTransport = false;
      if(!n.holds_notes())
        return;
      n.request_stop_token();
    }
    n.set_end_discontinuous(true);
  }

private:
  bool placed_with_current_settings() const noexcept
  {
    return m_placed_loops == this->m_loops
           && m_placed_loop_duration == this->m_loop_duration
           && m_placed_start_offset == this->m_start_offset;
  }
  void remember_settings() noexcept
  {
    m_placed_loops = this->m_loops;
    m_placed_loop_duration = this->m_loop_duration;
    m_placed_start_offset = this->m_start_offset;
  }

  // The looping and start offset notesTime() last placed the notes with
  ossia::time_value m_placed_loop_duration{};
  ossia::time_value m_placed_start_offset{};
  bool m_placed_loops{};
  bool m_started{};
};
}
