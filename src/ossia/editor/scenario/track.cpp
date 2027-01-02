#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/flat_set.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/track.hpp>
#include <ossia/editor/state/detail/state_flatten_visitor.hpp>
#include <ossia/editor/state/state.hpp>
#include <ossia/editor/state/state_element.hpp>

#include <algorithm>
#include <limits>
#include <utility>

namespace ossia
{
namespace
{
//! The last of the values which `before` accepts, but those of the clips which did
//! not play
template <typename T, typename F>
const T* last_of(
    const std::vector<T>& values, const F& before, time_value position = Infinite)
{
  // A trigger at the position is still waited for
  const auto waits = [&](const T& v) {
    return v.date == position
           && (v.start ? v.ends->starts_on_trigger() : v.ends->ends_on_trigger());
  };
  auto it = std::partition_point(values.begin(), values.end(), before);
  while(it != values.begin())
    if(--it; !it->ends
             || ((it->start ? it->ends->started() : it->ends->ended()) && !waits(*it)))
      return &*it;
  return nullptr;
}
}

track_content::track_content() = default;
track_content::~track_content() = default;

void track_content::reserve(std::size_t n)
{
  m_clips.reserve(n);
}

void track_content::add(track_clip c)
{
  m_clips.push_back(std::move(c));
}

int64_t track_content::covered_until(const track_clip& c) noexcept
{
  if(c.settings.length.infinite() || (c.ends && c.until.infinite()))
    return std::numeric_limits<int64_t>::max();
  const auto end = c.start.impl + std::max<int64_t>(c.settings.length.impl, 1);
  return c.ends ? std::max(end, c.until.impl) : end;
}

void clip_states::side::add(const ossia::state& st)
{
  for(const auto& elt : st)
  {
    if(auto sub = elt.target<ossia::state>())
      add(*sub);
    else if(auto m = elt.target<ossia::message>(); m && m->message_value.valid())
      messages.push_back(*m);
  }
}

void clip_states::side::send(int32_t sample, const execution_state* st)
{
  for(auto& m : messages)
    m.launch();
  if(st)
    for(auto& [target, value] : controls)
      target.write(value, sample, *st);
  if(st && written && !controls.empty())
    written();
}

void track_content::add_state(
    time_value date, bool start, const ossia::state& st,
    const std::shared_ptr<clip_ends>& ends)
{
  for(const auto& elt : st)
  {
    if(auto sub = elt.target<ossia::state>())
    {
      add_state(date, start, *sub, ends);
    }
    else if(auto m = elt.target<ossia::message>())
    {
      if(!m->message_value.valid() || m->message_value.target<ossia::impulse>())
        continue;
      auto lane = ossia::find_if(m_states, [&](const auto& l) {
        const auto& d = l.values.front().message.dest;
        return &d.value.get() == &m->dest.value.get() && d.index == m->dest.index;
      });
      if(lane == m_states.end())
        lane = m_states.emplace(m_states.end());
      lane->values.push_back({date, start, false, *m, ends});
    }
  }
}

void track_content::add_state(
    time_value date, bool start, const inlet_target& target, const ossia::value& v,
    const std::shared_ptr<clip_ends>& ends)
{
  if(!v.valid() || v.target<ossia::impulse>())
    return;
  auto lane = ossia::find_if(
      m_controls, [&](const auto& l) { return l.target.inlet == target.inlet; });
  if(lane == m_controls.end())
    lane = m_controls.insert(m_controls.end(), inlet_lane{target, {}, {}});
  lane->values.push_back({date, start, false, v, ends});
}

void track_content::finish()
{
  std::stable_sort(
      m_clips.begin(), m_clips.end(),
      [](const track_clip& a, const track_clip& b) { return a.start < b.start; });

  m_last_end.assign(m_clips.size(), 0);
  const auto fill = [this](auto& self, std::size_t first, std::size_t last) -> int64_t {
    if(first >= last)
      return std::numeric_limits<int64_t>::min();
    const auto mid = first + (last - first) / 2;
    return m_last_end[mid] = std::max(
               {covered_until(m_clips[mid]), self(self, first, mid),
                self(self, mid + 1, last)});
  };
  fill(fill, 0, m_clips.size());

  // Where one ends and another starts, the start comes last.
  const auto by_date = [](const auto& a, const auto& b) {
    return a.date != b.date ? a.date < b.date : a.start < b.start;
  };
  for(auto& lane : m_states)
    std::stable_sort(lane.values.begin(), lane.values.end(), by_date);
  for(auto& lane : m_controls)
    std::stable_sort(lane.values.begin(), lane.values.end(), by_date);

  ossia::flat_set<time_value> starts, ends;
  for(const auto& c : m_clips)
    if(!c.player)
    {
      starts.insert(c.start);
      ends.insert(c.end());
    }
  const auto find_sender = [&](auto& lanes) {
    for(auto& lane : lanes)
      for(auto& v : lane.values)
        v.by_track = (v.start ? starts : ends).contains(v.date);
  };
  find_sender(m_states);
  find_sender(m_controls);

  m_playing.reserve(m_clips.size());
  m_has_ends = ossia::any_of(m_clips, [](const track_clip& c) { return bool(c.ends); });
}

void track_content::send_states_before(
    time_value date, int32_t sample, const execution_state* st, bool sought)
{
  // What starts at the date itself is about to be played.
  const auto before = [&](const auto& m) {
    return m.date < date || (m.date == date && !m.start);
  };
  // Another pass of the loop may have set it
  const auto last = [&](auto& lane) -> const auto* {
    using value_type = typename std::decay_t<decltype(lane.values)>::value_type;
    if(sought && lane.seek.status == seek_value::dropped)
      return static_cast<const value_type*>(nullptr);
    if(sought && lane.seek.status == seek_value::kept)
    {
      const auto* v = static_cast<const value_type*>(lane.seek.item);
      return v->start && v->date == date ? nullptr : v;
    }
    return last_of(lane.values, before, date);
  };
  for(auto& lane : m_states)
    if(const auto m = last(lane))
      const_cast<ossia::message&>(m->message).launch();
  if(!st)
    return;
  bool any = false;
  for(auto& lane : m_controls)
    if(const auto v = last(lane))
    {
      lane.target.write(v->value, sample, *st);
      any = true;
    }
  if(any && restored)
    restored(date);
}

void track_content::begin_seek() noexcept
{
  const auto reset = [](auto& lanes) {
    for(auto& l : lanes)
      if(l.seek.status != seek_value::listed)
        l.seek.status = seek_value::unused;
  };
  reset(m_states);
  reset(m_controls);
}

void track_content::held(const seek_frame& pass, time_value from, const track& t)
{
  // What is at the position itself is about to be played
  const auto before = [&](const auto& m) {
    return m.date < pass.date || (m.date == pass.date && (!m.start || pass.running));
  };
  uint32_t index{};
  const auto add = [&](auto& lane, const void* target, auto set) {
    const auto found
        = last_of(lane.values, before, pass.running ? pass.date : time_value{Infinite});
    index++;
    if(!found)
      return;
    const auto& v = *found;
    auto when = pass.order_of(v.date);
    when.node = t.node->graph_order;
    when.by_node = !v.by_track && when.before == 0;
    when.at_end = !v.start;
    when.index = index;
    if(!seek_scope::add(lane.seek, when))
      return;
    lane.seek.target = target;
    lane.seek.owner = &t;
    lane.seek.item = &v;
    lane.seek.by_owner = pass.by_owner;
    set(lane.seek, v);
  };

  for(auto& lane : m_states)
  {
    const auto& dest = lane.values.front().message.dest;
    add(lane, &dest.value.get(), [](seek_value& s, const dated_message& m) {
      s.partial = !m.message.dest.index.empty();
      s.part = &m.message.dest;
      s.send = [](const seek_value& v, int32_t, ossia::state* into) {
        const auto& msg = static_cast<const dated_message*>(v.item)->message;
        if(into)
          merge_flatten_and_filter(*into, msg);
        else
          const_cast<ossia::message&>(msg).launch();
      };
    });
  }
  for(auto& lane : m_controls)
  {
    add(lane, lane.target.inlet, [](seek_value& s, const dated_value&) {
      s.send = [](const seek_value& v, int32_t sample, ossia::state*) {
        const auto& self = *static_cast<const track*>(v.owner);
        const auto& value = static_cast<const dated_value*>(v.item)->value;
        if(!self.execution)
          return;
        for(auto& l : self.m_content->m_controls)
          if(l.target.inlet == v.target)
            l.target.write(value, sample, *self.execution);
      };
    });
  }

  for(auto& c : m_clips)
  {
    if(c.muted || !c.player)
      continue;
    if(c.start > pass.date || (c.start == pass.date && !pass.running))
      break;
    const auto end = c.end();
    if(end <= from && from > time_value{})
      continue;
    const bool runs
        = pass.running
          && (pass.date < end
              || (pass.date == end && c.ends && c.ends->ends_on_trigger()));
    const auto until = std::min(end, pass.date);
    if(!runs && until == c.start)
      continue;
    if(c.ends)
    {
      const auto& start = *c.ends->start;
      if(c.start == pass.date ? c.ends->starts_on_trigger()
                                    || !expressions::evaluate(start.get_expression())
                              : !c.ends->started())
        continue;
    }
    c.player->set_settings(c.settings);
    const seek_pass player{c.player.get(), c.player->node->graph_order};
    auto frame = pass.part(player, c.start, until, until - c.start, runs);
    frame.ended = !runs && until == end;
    // The clips that start together do it one after the other
    if(frame.pass.start == &t)
      frame.pass = player;
    // One that starts at the position sends all it starts with by itself. It is
    // looked at so that nothing older is sent after it.
    frame.only_values |= c.start == pass.date;
    c.player->held_content(frame);
  }
}

track::track()
    : m_content{std::make_unique<track_content>()}
{
  auto n = std::make_shared<ossia::nodes::forward_node>();
  n->audio_in.sources.reserve(128);
  node = std::move(n);
}

track::~track() = default;

void track::swap_content(std::unique_ptr<track_content>& content) noexcept
{
  // As many clips as the content has can play, and those it no longer has
  // until they are forgotten.
  auto& room = content->m_playing;
  if(room.capacity() >= m_playing.size())
  {
    room.assign(m_playing.begin(), m_playing.end());
    std::swap(room, m_playing);
  }
  std::swap(content, m_content);
  if(!unmuted())
    mute_impl(true);
  if(bypassed())
    bypass_impl(true);
}

std::shared_ptr<ossia::clip> track::release(const ossia::clip& c) noexcept
{
  forget(c);
  for(auto& placed : m_content->m_clips)
    if(placed.player.get() == &c)
      return std::exchange(placed.player, nullptr);
  return nullptr;
}

void track::forget(const ossia::clip& c) noexcept
{
  auto it = ossia::find(m_playing, &c);
  if(it == m_playing.end())
    return;
  (*it)->leave();
  *it = m_playing.back();
  m_playing.pop_back();
}

void track::reset_ends()
{
  if(m_content->m_has_ends)
    for(const auto& c : m_content->m_clips)
      if(c.ends)
        c.ends->reset();
}

void track::start()
{
  reset_ends();
  m_jumped = false;
  m_sends = seek_sends::latest;
  m_date = time_value{};
  m_last_date.store(0, std::memory_order_relaxed);
}

void track::stop()
{
  for(auto c : m_playing)
    c->leave();
  m_playing.clear();
  reset_ends();
  m_jumped = false;
  m_sends = seek_sends::nothing;
  m_date = time_value{};
  m_last_date.store(0, std::memory_order_relaxed);
}

void track::pause()
{
  for(auto c : m_playing)
    c->pause();
}

void track::resume()
{
  for(auto c : m_playing)
    c->resume();
}

void track::mute_impl(bool b)
{
  for(auto& c : m_content->m_clips)
    if(c.player)
      c.player->mute_from_parent(b);
}

void track::bypass_impl(bool b)
{
  for(auto& c : m_content->m_clips)
    if(c.player)
      c.player->bypass_from_parent(b);
}

void track::jump(clip::entry how, time_value date)
{
  m_jumped = true;
  m_entry = how;
  m_sends = seek_scope::sends(date, how == clip::entry::offset);
  if(!unmuted() || bypassed())
  {
    if(m_sends == seek_sends::kept)
      m_sends = clip::sends_alone(how);
  }
  else if(seek_scope::collects())
  {
    m_content->begin_seek();
    held(seek_scope::at(date));
  }
}

void track::held(const seek_frame& f)
{
  for_each_pass(
      {this, node->graph_order}, f, m_loops, m_start_offset, m_loop_duration,
      [this](const seek_frame& pass, time_value from) {
    m_content->held(pass, from, *this);
  });
}

void track::offset_impl(time_value date)
{
  jump(clip::entry::offset, date);
}

void track::transport_impl(time_value date)
{
  jump(clip::entry::transport, date);
}

void track::loop_impl(time_value)
{
  m_jumped = true;
  m_sends = seek_sends::nothing;
  m_entry = clip::entry::loop;
}

void track::state_impl(const token_request& tok)
{
  node->request(tok);
  if(clip_inputs)
    clip_inputs->request(tok);
  if(clip_outputs)
    clip_outputs->request(tok);

  // The place in the content is the one of the first tick after the seek: the
  // loop and the start offset of the track are counted in it.
  const bool advances = tok.prev_date != tok.date;
  bool jumped = false;
  auto sends = seek_sends::nothing;
  if(advances)
  {
    sends = std::exchange(m_sends, seek_sends::nothing);
    if(sends == seek_sends::kept && !tok.forward())
      sends = clip::sends_alone(m_entry);
    jumped = m_jumped || tok.prev_date != m_date;
    if(jumped && !m_jumped)
      m_entry = clip::entry::transport;
    m_jumped = false;
    m_date = tok.date;
    m_last_date.store(m_date.impl, std::memory_order_relaxed);
    if(jumped && sends != seek_sends::nothing && unmuted() && !bypassed()
       && tok.forward())
      m_content->send_states_before(
          tok.prev_date, tok.start_sample, execution.get(), sends == seek_sends::kept);
  }

  const auto lo = std::min(tok.prev_date, tok.date);
  const auto hi = advances ? std::max(tok.prev_date, tok.date) : lo + time_value{1};
  m_visited = 0;
  if(!m_content->m_has_ends) [[likely]]
    m_content->for_each_in(
        lo, hi, [&](const track_clip& c) { tick_clip(c, tok, jumped, sends); });
  else // What waits for a trigger from the end of the tick on can start there
    m_content->for_each_in(lo, hi + time_value{1}, [&](const track_clip& c) {
      if(c.start < hi || (c.ends && c.ends->starts_on_trigger()))
        tick_clip(c, tok, jumped, sends);
    });

  // The clips which played before and are not under the playhead anymore: the
  // ticked ones were moved to the front.
  for(std::size_t i = m_visited; i < m_playing.size(); i++)
    m_playing[i]->leave();
  m_playing.resize(m_visited);
}

void track::send_states_of(
    const track_clip& c, window w, const token_request& tok) const
{
  if(!c.states || !tok.forward() || !unmuted() || bypassed())
    return;
  const auto sample = [&](time_value date) {
    return clip::sample_at(tok, (date - tok.prev_date).impl);
  };
  if(w.begins && tok.prev_date <= w.start)
    c.states->start.send(sample(w.start), execution.get());
  if(tok.date >= w.end && (tok.prev_date < w.end || w.start == w.end || w.goes_on)
     && (!c.ends || c.ends->ends()))
    c.states->end.send(sample(w.end), execution.get());
}

bool track::plays(const track_clip& c, const token_request& tok, bool jumped)
{
  using status = time_event::status;
  auto& ends = *c.ends;
  if(tok.forward() && tok.prev_date <= c.start)
    return ends.starts();
  const auto decided = ends.start->get_status();
  if(jumped || (!tok.forward() && tok.prev_date >= c.end()))
    return ends.enters();
  if(c.player && c.player->running())
    return true;
  return decided == status::NONE ? ends.enters() : decided == status::HAPPENED;
}

void track::tick_clip(
    const track_clip& c, const token_request& tok, bool jumped, seek_sends sends)
{
  if(c.muted)
    return;
  if(c.ends)
  {
    if(c.ends->at != clip_ends::phase::before || c.ends->starts_on_trigger()
       || c.ends->ends_on_trigger())
      return tick_triggered(c, tok, jumped, sends);
    if(std::min(tok.prev_date, tok.date) >= c.start + std::max(c.settings.length, time_value{1})
       || (!tok.paused() && !plays(c, tok, jumped)))
      return;
  }
  play_window(c, c.settings, {c.start, c.end()}, tok, jumped, sends);
}

void track::tick_triggered(
    const track_clip& c, const token_request& tok, bool jumped, seek_sends sends)
{
  using enum clip_ends::phase;
  auto& e = *c.ends;
  const auto length = c.settings.length;
  const auto since = [&] { return c.start + e.late; };
  if(tok.paused())
  {
    if(e.at == plays || e.at == fades)
      play_window(c, c.settings, {since(), time_value{Infinite}}, tok, jumped, sends);
    return;
  }
  if(!tok.forward())
  {
    // As if the triggers had come at their dates
    if(e.at != plays || e.late != time_value{})
      e.reset();
    e.at = tok.date <= c.start ? before : tok.date < c.end() ? plays : done;
    if(track::plays(c, tok, jumped))
      play_window(c, c.settings, {c.start, c.end()}, tok, jumped, sends);
    return;
  }

  if(jumped || (e.at == before ? tok.prev_date > c.start : tok.prev_date < since()))
  {
    e.reset();
    if(const auto in = tok.prev_date - c.start; in > time_value{})
    {
      const bool inside = in < length || (in == length && e.ends_on_trigger());
      e.at = inside && e.enters() ? plays : done;
      e.ready = c.settings.min_length < length ? in : c.settings.min_length;
    }
  }

  const auto until = std::max(c.until, c.end());
  bool begins = false;
  if(e.at == before || e.at == waits)
  {
    begins = true;
    auto start = std::max(c.start, tok.prev_date);
    if(e.starts_on_trigger())
    {
      e.at = waits;
      if(const auto into = clip_ends::fires_in(*e.start_sync, tok))
        start = tok.prev_date + *into;
      else if(clip_ends::fires_after(*e.start_sync))
        start = tok.date;
      else
        begins = false;
    }
    if(!begins || (start >= until && start > c.start))
    {
      if(tok.date < until)
        return;
      e.at = done;
      clip_ends::give_up(*e.start_sync);
      return;
    }
    if(e.at == waits)
      clip_ends::fired(*e.start_sync, false);
    e.at = e.starts() ? plays : done;
    e.late = start - c.start;
    e.ready = c.settings.min_length;
  }
  if(e.at == done)
    return;

  auto s = c.settings;
  const auto start = since();
  const auto left = until - start;
  if(e.at == fades)
  {
    s.length = e.stopped + time_value{1};
    s.fade_out = e.fade;
    s.fade_out_left = e.fade_left;
    play_window(c, s, {start, start + e.stopped}, tok, jumped, sends);
    if(tok.date >= start + e.stopped)
      e.at = done;
    return;
  }

  const bool on_trigger = e.ends_on_trigger();
  s.length = std::min(on_trigger ? s.max_length : s.length, left);
  s.fade_out = std::min(s.fade_out, s.length);
  std::optional<time_value> stop;
  if(on_trigger && tok.date > start && tok.date - start >= e.ready)
  {
    if(const auto into = clip_ends::fires_in(*e.end_sync, tok))
      stop = tok.prev_date + *into - start;
    else if(clip_ends::fires_after(*e.end_sync))
      stop = tok.date - start;
  }
  const bool triggered = stop && *stop < s.length;
  if(triggered)
  {
    const bool fades = c.player && clip::fading_out(s, *stop);
    e.fade = fades      ? s.fade_out
             : c.player ? std::min(s.fade_out, left - *stop)
                        : time_value{};
    e.fade_left = fades ? s.fade_out_left : time_value{};
    e.stopped = fades ? s.length : *stop + e.fade;
    s.length = e.stopped;
    if(e.fade > time_value{})
    {
      s.length += time_value{1};
      s.fade_out = e.fade;
    }
    else
      s.fade_out = time_value{};
    s.fade_out_left = e.fade_left;
  }
  const auto end = triggered ? start + e.stopped
                             : (s.length.infinite() ? time_value{Infinite} : start + s.length);
  play_window(c, s, {start, end, begins, true}, tok, jumped, sends);

  if(triggered && e.fade > time_value{} && unmuted() && !bypassed())
    c.player->send_end(tok, (start + *stop - tok.prev_date).impl);
  if(triggered || tok.date >= end)
  {
    if(on_trigger)
      clip_ends::fired(*e.end_sync, !triggered);
    e.at = triggered && tok.date < end ? fades : done;
  }
}

void track::play_window(
    const track_clip& c, const clip_settings& settings, window w,
    const token_request& tok, bool jumped, seek_sends sends)
{
  if(!c.player)
  {
    send_states_of(c, w, tok);
    return;
  }

  auto& player = *c.player;
  player.set_ends(c.ends.get());
  const auto inside = [&](time_value d) { return std::clamp(d, w.start, w.end); };
  const time_value from = inside(tok.prev_date) - w.start;
  const time_value to = inside(tok.date) - w.start;
  const time_value into = tok.forward() ? inside(tok.prev_date) - tok.prev_date
                                        : tok.prev_date - inside(tok.prev_date);

  const auto how = jumped ? m_entry : clip::entry::transport;
  const bool starts = tok.forward() && from == time_value{};
  const auto enter = [&](clip::entry entry) {
    const seek_scope scope{clip::scope_of(starts ? seek_sends::latest : sends)};
    player.enter(from, entry, starts, tok, into);
  };
  if(!player.running())
  {
    if(tok.paused())
      return;
    player.set_settings(settings);
    enter(starts && !jumped ? clip::entry::start : how);
    m_playing.push_back(&player);
  }
  else
  {
    player.set_settings(settings);
    if(player.date() != from)
      player.set_moved();
    if(jumped || (player.moved() && !tok.paused()))
      enter(how);
  }

  const auto it = std::find(m_playing.begin() + m_visited, m_playing.end(), &player);
  if(it == m_playing.end())
    return;
  std::iter_swap(m_playing.begin() + m_visited, it);

  player.play(tok, into, from, to);

  const bool ended = tok.forward() ? tok.date >= w.end : tok.date <= w.start;
  if(ended && !tok.paused())
  {
    player.leave();
    m_playing[m_visited] = m_playing.back();
    m_playing.pop_back();
  }
  else
  {
    m_visited++;
  }
}
}
