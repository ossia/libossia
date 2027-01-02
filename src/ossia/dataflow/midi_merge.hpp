#pragma once
#include <ossia/dataflow/midi_note_tracker.hpp>
#include <ossia/dataflow/step_messages.hpp>
#include <ossia/dataflow/value_vector.hpp>
#include <ossia/detail/config.hpp>

#include <libremidi/ump.hpp>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace ossia
{
struct graph_edge;
struct inlet;
struct midi_inlet;

/**
 * Several MIDI streams into one inlet.
 *
 * The messages of a tick are ordered by date; those of one cable keep their
 * order, and at the same date the first cable goes first.
 *
 * A note is held by the cables that started it: the note off of one of them
 * only goes through once no other holds the same (group, channel, pitch), and so
 * does a pedal that goes up. As in midi_note_tracker a cable holds a note or not,
 * however many note ons it sent.
 *
 * Only made for an inlet that several cables feed, when they are connected. In a
 * tick it only allocates if the messages of the inlet just did.
 */
struct midi_merge
{
  struct source
  {
    //! Null for the address of the inlet
    const graph_edge* edge{};
    //! Its messages in the tick, as indices in the inlet's data
    std::size_t begin{};
    std::size_t end{};
    midi_group_tracker held;
    //! It was just added: what it holds is as of the end of the tick, and does not
    //! count yet.
    bool joins{};
  };

  struct head
  {
    int64_t date{};
    uint32_t source{};
  };

  std::vector<source> sources;
  std::vector<head> heads;
  value_vector<libremidi::ump> scratch;
  bool joining{};

  //! Whether another source holds it.
  [[nodiscard]] bool
  held_beside(const source& s, const midi_group_tracker::key& key) const noexcept
  {
    for(const auto& o : sources)
      if(&o != &s && !o.joins && o.held.holds(key))
        return true;
    return false;
  }

  //! Whether the message goes through.
  bool accept(source& s, const libremidi::ump& m) noexcept
  {
    const step_detail::note_message n{m};
    if(n.kind == step_detail::note_message::other)
      return true;
    const auto key = n.key();
    if(!n.ends())
    {
      s.held.hold(key.group, key.word, key.bit, n.midi1);
      return true;
    }
    s.held.forget(key);
    return !held_beside(s, key);
  }

  source* find(const graph_edge* e) noexcept
  {
    for(auto& s : sources)
      if(s.edge == e)
        return &s;
    return nullptr;
  }

  template <typename Edges>
  [[nodiscard]] bool matches(const Edges& edges, bool address) const noexcept
  {
    if(edges.size() + address != sources.size())
      return false;
    for(std::size_t i = 0; i < edges.size(); i++)
      if(sources[i].edge != edges[i])
        return false;
    return !address || !sources.back().edge;
  }

  //! The cables are now these, in this order, then the address if it holds
  //! something of its own. Those that were there keep what they hold;
  //! \p held_by gives what the others do.
  template <typename Edges, typename HeldBy>
  void
  follow(const Edges& edges, const midi_note_tracker* address, HeldBy&& held_by) noexcept
  {
    for(std::size_t i = sources.size(); i-- > 0;)
      if(const auto e = sources[i].edge;
         e ? std::find(edges.begin(), edges.end(), e) == edges.end() : !address)
        sources.erase(sources.begin() + i);

    reserve(edges.size() + bool(address), 0);
    std::size_t place = 0;
    const auto add = [&](const graph_edge* e, const midi_note_tracker& t) {
      auto it = std::find_if(
          sources.begin() + place, sources.end(), [e](const source& s) { return s.edge == e; });
      if(it == sources.end())
      {
        sources.push_back({.edge = e, .joins = true});
        it = sources.end() - 1;
        // With several groups, which one has what is not known: that does not
        // hold back the ends of the others.
        if(std::has_single_bit(t.groups))
          it->held.hold(std::countr_zero(t.groups), t);
        joining = true;
      }
      std::rotate(sources.begin() + place, it, it + 1);
      ++place;
    };
    for(const graph_edge* e : edges)
      add(e, held_by(*e));
    if(address)
      add(nullptr, *address);
  }

  void reserve(std::size_t cables, std::size_t messages)
  {
    sources.reserve(cables);
    heads.reserve(cables);
    scratch.reserve(messages);
  }

  //! The streams of a node that has several of its own to put together, and
  //! gives their begin and end itself.
  void set_streams(std::size_t streams, std::size_t messages)
  {
    clear();
    reserve(streams, messages);
    sources.resize(streams);
  }

  //! With more room, made outside of the audio thread; what there was is left in
  //! \p room.
  static void
  grow(std::unique_ptr<midi_merge>& merge, std::unique_ptr<midi_merge>& room) noexcept
  {
    if(!room)
      return;
    if(merge)
    {
      if(merge->sources.capacity() >= room->sources.capacity())
        return;
      room->sources.assign(merge->sources.begin(), merge->sources.end());
      room->joining = merge->joining;
      if(merge->scratch.capacity() > room->scratch.capacity())
        std::swap(merge->scratch, room->scratch);
    }
    std::swap(merge, room);
  }

  void clear() noexcept
  {
    sources.clear();
    joining = false;
  }

  //! What it holds is not stopped, see release(). A cable that is left alone is
  //! not followed: what it held here would not be true when another one comes.
  void remove(const graph_edge* e) noexcept
  {
    if(auto s = find(e))
      sources.erase(sources.begin() + (s - sources.data()));
    if(sources.size() < 2)
      clear();
  }

  //! \p messages holds what each source wrote, one after the other from
  //! \p first on.
  void merge(value_vector<libremidi::ump>& messages, std::size_t first)
  {
    if(joining)
      join(messages);
    if(messages.size() == first)
      return;

    int writers = 0;
    source* only{};
    for(auto& s : sources)
    {
      if(s.begin != s.end)
      {
        writers++;
        only = &s;
      }
    }

    if(writers == 1)
    {
      auto out = messages.begin() + only->begin;
      const auto end = messages.begin() + only->end;
      for(auto it = out; it != end; ++it)
      {
        if(accept(*only, *it))
        {
          if(out != it)
            *out = *it;
          ++out;
        }
      }
      messages.erase(out, end);
      return;
    }

    scratch.clear();
    if(messages.size() - first > scratch.capacity())
      scratch.reserve(messages.capacity());

    // The source whose next message is the earliest is on top
    const auto later = [](const head& a, const head& b) {
      return a.date != b.date ? a.date > b.date : a.source > b.source;
    };
    heads.clear();
    heads.reserve(sources.size());
    for(uint32_t i = 0; i < sources.size(); i++)
      if(const auto& s = sources[i]; s.begin != s.end)
        heads.push_back({messages[s.begin].timestamp, i});
    std::make_heap(heads.begin(), heads.end(), later);

    while(!heads.empty())
    {
      std::pop_heap(heads.begin(), heads.end(), later);
      auto& top = heads.back();
      auto& s = sources[top.source];
      // Its messages up to the next one of another source
      const head* const other = heads.size() > 1 ? &heads.front() : nullptr;
      do
      {
        const auto& m = messages[s.begin++];
        if(accept(s, m))
          scratch.push_back(m);
        if(s.begin == s.end)
          break;
        top.date = messages[s.begin].timestamp;
      } while(!other || later(*other, top));

      if(s.begin == s.end)
        heads.pop_back();
      else
        std::push_heap(heads.begin(), heads.end(), later);
    }
    messages.resize(first);
    messages.insert(messages.end(), scratch.begin(), scratch.end());
  }

  //! What \p s holds and no other source does is stopped, and \p s holds
  //! nothing any more.
  template <typename Messages>
  void release(source& s, const midi_note_tracker& held, Messages& out)
  {
    using group = midi_group_tracker;
    group alone = s.held;
    for(std::size_t w = 0; w < group::words; w++)
    {
      uint64_t unknown = group::word_of(held, w);
      s.held.for_each_used(
          [&](int g) { unknown &= ~group::word_of(s.held.held[g], w); });
      if(unknown == 0)
        continue;
      for(uint32_t gs = held.groups; gs != 0; gs &= gs - 1)
        alone.hold(std::countr_zero(gs), w, unknown, held.midi1);
    }
    for(const auto& o : sources)
      if(&o != &s && !o.joins)
        o.held.for_each_used([&](int g) {
          for(std::size_t w = 0; w < group::words; w++)
            group::word_of(alone.held[g], w) &= ~group::word_of(o.held.held[g], w);
        });
    s.held.clear();
    s.joins = false;
    alone.release(out);
  }

private:
  //! What a source held before its messages follows from the first one of each
  //! note: one that starts was not held, one that ends was.
  void join(const value_vector<libremidi::ump>& messages) noexcept
  {
    joining = false;
    for(auto& s : sources)
    {
      if(!std::exchange(s.joins, false))
        continue;
      for(std::size_t i = s.end; i-- > s.begin;)
      {
        const step_detail::note_message n{messages[i]};
        if(n.ends())
        {
          const auto k = n.key();
          s.held.hold(k.group, k.word, k.bit, n.midi1);
        }
        else if(n.kind != step_detail::note_message::other)
        {
          s.held.forget(n.key());
        }
      }
    }
  }
};

//! What the MIDI inlets of some nodes need to merge the cables that they are about
//! to get, made outside of the audio thread.
class OSSIA_EXPORT midi_merge_rooms
{
public:
  midi_merge_rooms();
  midi_merge_rooms(midi_merge_rooms&&) noexcept;
  midi_merge_rooms& operator=(midi_merge_rooms&&) noexcept;
  ~midi_merge_rooms();

  //! Does nothing for the other kinds of inlets.
  void add_cable(inlet* in) { add_cables(in, 1); }
  void add_cables(inlet* in, std::size_t count);
  void make();

  //! On the audio thread. What there was before is left here, to be freed
  //! elsewhere.
  void install() noexcept;

private:
  struct room
  {
    midi_inlet* in{};
    std::size_t cables{};
    std::unique_ptr<midi_merge> merge;
  };
  std::vector<room> m_rooms;
};
}
