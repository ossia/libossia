#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/nodes/midi.hpp>
#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/clip.hpp>
#include <ossia/editor/scenario/launcher.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/editor/scenario/track.hpp>
#include <ossia/editor/state/message.hpp>
#include <ossia/editor/state/state.hpp>
#include <ossia/editor/state/state_element.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace ossia
{
namespace
{
//! What a seek into the window sends of its start state: the values, not the
//! events.
void send_values(const time_event& ev, int32_t sample)
{
  for(const auto& proc : ev.get_time_processes())
    if(auto st = dynamic_cast<nodes::state_writer*>(proc->node.get()); 
       st && st->state() == node_state::active)
    {
      st->write_inlets(sample, true);
      for(auto& elt : st->data)
        if(auto m = elt.target<ossia::message>();
           m && m->message_value.valid() && !m->message_value.target<ossia::impulse>())
          m->launch();
    }
}

int32_t samples_between(int32_t from, int32_t to) noexcept
{
  return from >= 0 ? to - from : -1;
}
}

clip_ends::clip_ends()
    : start_sync{std::make_shared<time_sync>()}
    , end_sync{std::make_shared<time_sync>()}
    , start{*start_sync->emplace(
          start_sync->get_time_events().begin(), {}, expressions::make_expression_true())}
    , end{*end_sync->emplace(
          end_sync->get_time_events().begin(), {}, expressions::make_expression_true())}
{
}

clip_ends::~clip_ends() = default;

bool clip_ends::starts()
{
  start->set_status(start->holds() ? status::HAPPENED : status::DISPOSED);
  rearm();
  return start->get_status() == status::HAPPENED;
}

bool clip_ends::enters()
{
  start->set_status(start->get_offset_status());
  rearm();
  return start->get_status() == status::HAPPENED;
}

bool clip_ends::ends()
{
  if(end->get_status() == status::NONE)
    end->set_status(end->holds() ? status::HAPPENED : status::DISPOSED);
  return end->get_status() == status::HAPPENED;
}

void clip_ends::rearm()
{
  if(end->get_status() != status::NONE)
    end->set_status(status::NONE);
}

std::optional<time_value>
clip_ends::fires_in(time_sync& sync, const token_request& tok)
{
  if(!sync.has_sync_rate() || !sync.is_evaluating() || !sync.is_asked())
    return std::nullopt;
  const auto date = tok.get_quantification_date(sync.get_sync_rate());
  if(!date || *date < tok.prev_date || *date >= tok.date)
    return std::nullopt;
  sync.set_trigger_date(*date);
  return *date - tok.prev_date;
}

bool clip_ends::fires_after(time_sync& sync)
{
  sync.enter_evaluation();
  return sync.is_asked() && !sync.has_sync_rate();
}

void clip_ends::fired(time_sync& sync, bool at_max)
{
  sync.set_is_being_triggered(false);
  expressions::reset(const_cast<expression&>(sync.get_expression()));
  sync.finish_evaluation(at_max);
}

void clip_ends::give_up(time_sync& sync)
{
  sync.leave_evaluation();
  sync.observe_expression(false);
  sync.set_is_being_triggered(false);
}

void clip_ends::reset()
{
  for(auto sync : {start_sync.get(), end_sync.get()})
  {
    sync->leave_evaluation();
    sync->reset();
    sync->look_again();
  }
  at = phase::before;
  late = time_value{};
}

void clip::release_notes(time_interval& itv)
{
  for(const auto& proc : itv.get_time_processes())
  {
    // It keeps its own list of the notes which play
    if(auto notes = dynamic_cast<nodes::midi_node_process*>(proc.get()))
      notes->stop();
    if(proc->node)
      proc->node->request_note_release();
    if(auto s = dynamic_cast<scenario*>(proc.get()))
    {
      for(const auto& child : s->get_time_intervals())
        if(child->running())
          release_notes(*child);
    }
    else if(auto c = dynamic_cast<clip*>(proc.get()))
    {
      if(c->running())
        release_notes(*c->content());
    }
    else if(auto t = dynamic_cast<track*>(proc.get()))
    {
      for(auto played : t->playing())
        release_notes(*played->content());
    }
    else if(auto l = dynamic_cast<launcher*>(proc.get()))
    {
      l->release_notes();
    }
  }
  itv.node->request_note_release();
}

int32_t clip::sample_at(const token_request& parent, int64_t into) noexcept
{
  if(parent.start_sample < 0 || parent.length_sample < 0)
    return -1;
  const int64_t whole = std::abs((parent.date - parent.prev_date).impl);
  if(whole <= 0)
    return parent.start_sample;
  const int64_t length = parent.length_sample;
  if(into > (std::numeric_limits<int64_t>::max() - whole) / std::max<int64_t>(length, 1))
    return int32_t(
        parent.start_sample + std::llround(length * (double(into) / double(whole))));
  return int32_t(parent.start_sample + (length * into + whole / 2) / whole);
}

bool clip::has_room(const graph_node& n) noexcept
{
  return n.requested_tokens.size() + 2
         < std::max(n.requested_tokens.capacity(), graph_node::split_requests);
}

std::size_t
clip::passes_in(time_value period, int buffer_size, int sample_rate) noexcept
{
  if(period <= time_value{} || buffer_size <= 0 || sample_rate <= 0)
    return graph_node::split_requests;
  const double buffer = double(buffer_size) * flicks_per_second<double> / sample_rate;
  const auto passes = std::size_t(std::min<double>(
      buffer_size, std::ceil(max_speed * buffer / double(period.impl))));
  // What is inside can be requested once more when it stops
  return passes < graph_node::split_requests / 2 - 2
             ? graph_node::split_requests
             : 2 * passes + graph_node::split_requests;
}

clip::clip(time_value content_duration)
    : m_start_sync{std::make_shared<time_sync>()}
    , m_end_sync{std::make_shared<time_sync>()}
    , m_start{*m_start_sync->emplace(
          m_start_sync->get_time_events().begin(), [](auto&&...) {},
          expressions::make_expression_true())}
    , m_end{*m_end_sync->emplace(
          m_end_sync->get_time_events().begin(), [](auto&&...) {},
          expressions::make_expression_true())}
    , m_content{time_interval::create(
          {}, *m_start, *m_end, content_duration, content_duration, content_duration)}
{
  node = m_content->node;
  static_cast<nodes::interval&>(*node).enable_envelope();
}

clip::~clip()
{
  cleanup();
}

void clip::cleanup()
{
  m_content->cleanup();
  m_start_sync->cleanup();
  m_end_sync->cleanup();
}

int64_t clip::content_start() const noexcept
{
  const int64_t start = m_settings.content_start.impl;
  return m_settings.end == clip_end_mode::loop ? played_range().fold(start) : start;
}

int64_t clip::played_content() const noexcept
{
  return m_position - content_start() + m_pass * played_range().length();
}

clip_loop clip::played_range() const noexcept
{
  const int64_t duration = m_content->get_nominal_duration().impl;
  if(m_settings.end == clip_end_mode::loop)
    return clip_loop::of(m_settings, duration);
  return {0, duration};
}

bool clip::repeat_sounds(const clip_loop& r, bool stays) noexcept
{
  const auto& processes = m_content->get_time_processes();
  const bool is_short = m_settings.end == clip_end_mode::loop && r.end > r.begin
                        && stays && m_position >= r.begin
                        && r.end - r.begin < short_loop.impl && !m_content->has_tempo()
                        && !processes.empty();
  if(!is_short && !m_repeats) [[likely]]
    return false;

  const bool whole
      = is_short
        && !(m_content->has_own_scenes() && m_content->scene_clock()->has_markers())
        && std::ranges::all_of(processes, [](const auto& p) {
          return p->can_repeat();
        });
  const auto range_if = [&](bool b) {
    return std::pair{time_value{b ? r.begin : 0}, time_value{b ? r.end - r.begin : 0}};
  };
  const auto [begin, length] = range_if(is_short);
  for(const auto& p : processes)
    p->set_repeat(begin, length);
  const auto [content_begin, content_length] = range_if(whole);
  m_content->set_repeat(content_begin, content_length);
  m_repeats = is_short;
  return whole;
}

void clip::place(int64_t position, entry how, const token_request& parent)
{
  m_position = position;
  m_ended = false;
  const int64_t duration = m_content->get_nominal_duration().impl;
  m_finished = position >= duration;
  const time_value date{std::clamp<int64_t>(position, 0, std::max<int64_t>(duration, 0))};

  const seek_scope scope{seek_scope::silent, 0, parent.speed};
  const bool was_running = m_content->running();
  if(!was_running)
  {
    m_content->set_offset(time_value{});
    m_content->start();
  }
  m_content->expect_tempo(date, parent);

  // What was requested before in this tick is still to be played.
  if(how == entry::loop && !m_content->node->requested_tokens.empty())
    m_content->loop_to(date);
  else if(how == entry::offset)
    m_content->offset(date);
  else if(was_running || date != time_value{})
    m_content->transport(date);

  if(m_finished && m_settings.end == clip_end_mode::hold)
    for(const auto& process : m_content->get_time_processes())
      process->hold_at(date);
}

void clip::enter(
    time_value date, entry how, bool with_state, const token_request& parent,
    time_value into)
{
  m_enter = false;
  m_moved = false;
  m_end_sent = false;
  if(m_ends)
    m_ends->rearm();
  m_date = date;
  m_content->set_parent_speed(parent.speed);
  // A launch, not a seek of the score: all that the content sets is sent
  const seek_scope scope{
      seek_scope::start, std::max(sample_at(parent, into.impl), 0), parent.speed};
  const double factor = m_content->local_time_factor(parent);
  const int64_t position = content_start() + int64_t(std::floor(date.impl * factor));
  const bool loops = m_settings.end == clip_end_mode::loop;
  const auto loop = played_range();
  m_pass = loops ? loop.passes(position) : 0;
  place(loops ? loop.fold(position) : position, how, parent);
  m_running = true;

  if(with_state)
    m_start->tick(
        time_value{}, parent.offset + into, parent.speed, sample_at(parent, into.impl));
}

void clip::leave()
{
  if(!m_running)
    return;
  m_running = false;
  m_ended = false;
  m_date = time_value{};
  m_position = 0;
  m_pass = 0;
  if(m_content->running())
    m_content->stop();
}

void clip::finish_content(const token_request& parent, int64_t into)
{
  if(m_settings.end == clip_end_mode::loop || m_position < 0
     || std::exchange(m_finished, true))
    return;
  m_content->end_reached(
      parent.offset + time_value{into}, parent, sample_at(parent, into),
      time_value{m_position});
}

void clip::end_content()
{
  if(std::exchange(m_ended, true))
    return;
  if(m_settings.end != clip_end_mode::hold)
    m_content->stop();
  else
    release_notes(*m_content);
}

void clip::loop_content(int64_t position, const token_request& parent, int64_t into)
{
  const seek_scope scope{
      seek_scope::silent, std::max(sample_at(parent, into), 0), parent.speed};
  if(m_ended)
  {
    place(position, entry::transport, parent);
    return;
  }
  m_content->loop_to(time_value{position});
  m_position = position;
}

bool clip::loop_past(
    int64_t past, const token_request& parent, int64_t into, int64_t left)
{
  const auto [begin, end] = played_range();
  const bool room = has_room(*m_content->node);
  if(!room)
    past += int64_t(double(left) * std::abs(m_content->local_time_factor(parent)));

  const int64_t length = end - begin;
  int64_t position{};
  if(parent.backward())
  {
    // What is before the loop comes once
    const int64_t passes
        = begin > 0 ? std::min(past / length, m_pass - 1) : past / length;
    position = end + passes * length - past;
    m_pass -= 1 + passes;
  }
  else
  {
    position = begin + past % length;
    m_pass += 1 + past / length;
  }

  if(room && position >= 0)
    loop_content(position, parent, into);
  else
    end_content();
  m_position = position;
  return room;
}

void clip::hold_content(const token_request& parent, time_value into, int64_t date)
{
  static_cast<nodes::interval&>(*m_content->node).play_envelope(date, date);
  int32_t sample = sample_at(parent, into.impl);
  if(sample >= 0 && parent.length_sample > 0)
    sample = std::min(sample, parent.start_sample + parent.length_sample - 1);
  m_content->tick_offset_speed_precomputed(
      time_value{}, parent.offset + into, parent, sample, sample >= 0 ? 0 : -1);
}

void clip::play(
    const token_request& parent, time_value into, time_value from, time_value to)
{
  auto& itv = *static_cast<nodes::interval*>(m_content->node.get());
  itv.set_envelope(
      {.length = m_settings.length.infinite() ? int64_t{-1} : m_settings.length.impl,
       .fade_in = m_settings.fade_in.impl,
       .fade_out = m_settings.fade_out.impl,
       .fade_in_done = m_settings.fade_in_done.impl,
       .fade_out_left = m_settings.fade_out_left.impl,
       .fade_in_power = m_settings.fade_in_power,
       .fade_out_power = m_settings.fade_out_power,
       .gain = m_settings.gain,
       .ended = into.impl + std::abs((to - from).impl)
                < std::abs((parent.date - parent.prev_date).impl)});
  m_content->set_parent_speed(parent.speed);
  if(fade_level)
  {
    auto tok = parent;
    tok.offset = parent.offset + into;
    tok.start_sample = sample_at(parent, into.impl);
    tok.length_sample = samples_between(
        tok.start_sample, sample_at(parent, into.impl + std::abs((to - from).impl)));
    tok.prev_date = from;
    tok.date = to;
    static_cast<nodes::fade_level_node&>(*fade_level)
        .play(tok, itv.envelope().level(double(to.impl)));
  }
  if(to < from)
    play_backward(parent, into, from, to);
  else
    play_forward(parent, into, from, to);
  m_date = to;
}

void clip::play_forward(
    const token_request& parent, time_value into, time_value from, time_value to)
{
  const int64_t total = (to - from).impl;
  int64_t played = 0;
  auto& itv = *static_cast<nodes::interval*>(m_content->node.get());
  const auto loop = played_range();
  const auto [begin, end] = loop;
  const bool repeats = repeat_sounds(loop, true);
  const auto least = [&, length = double(end - begin)](double factor) -> int64_t {
    const int64_t one = one_sample(parent);
    return length < double(one) * factor ? one : 0;
  };

  do
  {
    if(end <= begin)
      break;
    if(m_position >= end && !repeats)
    {
      if(m_settings.end == clip_end_mode::loop)
      {
        if(!loop_past(0, parent, into.impl + played, total - played))
          break;
      }
      else
      {
        const auto ahead = int64_t(
            double(total - played) * std::abs(m_content->local_time_factor(parent)));
        if(total > 0)
        {
          finish_content(parent, into.impl + played);
          end_content();
        }
        if(m_settings.end == clip_end_mode::hold)
          hold_content(parent, into + time_value{played}, from.impl + played);
        m_position += ahead;
        break;
      }
    }

    const double factor = m_content->local_time_factor(parent);
    const int64_t left = total - played;
    int64_t step = left;
    if(m_position < 0)
    {
      if(factor <= 0.)
        break;
      step = std::min<int64_t>(left, int64_t(std::ceil(double(-m_position) / factor)));
      m_position = std::min<int64_t>(
          0, m_position + int64_t(std::ceil(double(step) * factor)));
      if(step < left)
        m_position = 0;
      played += step;
      continue;
    }

    if(m_ended)
      place(m_position, entry::transport, parent);

    const int64_t content_left = end - m_position;
    const bool ends = !repeats && factor > 0. && left > 0
                      && m_content->advance_for(time_value{left}, parent) >= content_left;
    // A pass that lasts longer than it should leaves the next ones less
    int64_t late = 0;
    if(ends)
    {
      const auto needed = int64_t(std::ceil(double(content_left) / factor));
      step = std::clamp<int64_t>(std::max(needed, least(factor)), 1, left);
      if(step > needed)
        late = int64_t(double(step - needed) * factor);
    }

    const time_value offset = parent.offset + into + time_value{played};
    const int32_t s0 = sample_at(parent, into.impl + played);
    const int32_t s1 = sample_at(parent, into.impl + played + step);
    itv.play_envelope(from.impl + played, from.impl + played + step);
    if(ends)
      m_content->tick_offset_speed_precomputed(
          time_value{content_left}, offset, parent, s0, samples_between(s0, s1));
    else
      m_content->tick_offset(
          time_value{step}, offset, parent, s0, samples_between(s0, s1));
    m_position = m_content->get_date().impl;
    played += step;
    if(late > 0 && m_settings.end == clip_end_mode::loop
       && !loop_past(late, parent, into.impl + played, total - played))
      break;
  } while(played < total);

  if(from < m_settings.length && std::exchange(m_end_sent, false) && m_ends)
    m_ends->rearm();
  if(to >= m_settings.length && !m_settings.length.infinite()
     && !std::exchange(m_end_sent, true))
  {
    const time_value at = into + m_settings.length - from;
    finish_content(parent, at.impl);
    send_end(parent, at.impl);
  }
}

void clip::send_end(const token_request& parent, int64_t into)
{
  if(!m_ends || m_ends->ends())
    m_end->tick(
        time_value{}, parent.offset + time_value{into}, parent.speed,
        sample_at(parent, into));
}

void clip::play_backward(
    const token_request& parent, time_value into, time_value from, time_value to)
{
  const int64_t total = (from - to).impl;
  int64_t played = 0;
  auto& itv = *static_cast<nodes::interval*>(m_content->node.get());
  const auto loops_back = [this] {
    return m_settings.end == clip_end_mode::loop
           && (m_pass > 0 || played_range().begin <= 0);
  };
  m_finished = false;
  const auto loop = played_range();
  const auto [begin, end] = loop;
  bool stays = true;
  if(m_settings.end == clip_end_mode::loop && begin > 0 && !m_content->has_tempo())
  {
    const auto reached = [&, start = content_start(),
                          factor = std::abs(m_content->local_time_factor(parent))](
                             time_value date) {
      return start + int64_t(std::floor(double(date.impl) * factor));
    };
    stays = reached(to) >= end;
    if(m_repeats && end > begin)
      m_pass = std::llround(double(reached(from) - m_position) / double(end - begin));
  }
  const bool repeats = repeat_sounds(loop, stays);
  const auto least = [&, length = double(end - begin)](double factor) -> int64_t {
    const int64_t one = one_sample(parent);
    return length < double(one) * factor ? one : 0;
  };

  while(played < total)
  {
    if(end <= begin)
      break;
    // What is before the loop was only played in the first pass
    const int64_t first = m_pass > 0 ? begin : 0;
    if(m_position <= first && !repeats)
    {
      if(!loops_back())
      {
        end_content();
        m_position -= int64_t(
            double(total - played) * std::abs(m_content->local_time_factor(parent)));
        break;
      }
      if(!loop_past(0, parent, into.impl + played, total - played))
        break;
      continue;
    }

    const double factor = std::abs(m_content->local_time_factor(parent));
    if(factor <= 0.)
      break;
    const int64_t left = total - played;
    int64_t step = left;
    const int64_t past = repeats ? 0 : m_position - end;
    if(past > 0)
    {
      step = std::min<int64_t>(left, int64_t(std::ceil(double(past) / factor)));
      m_position = std::max<int64_t>(
          end, m_position - int64_t(std::ceil(double(step) * factor)));
      if(m_settings.end == clip_end_mode::hold)
        hold_content(parent, into + time_value{played}, from.impl - played);
      played += step;
      continue;
    }
    if(m_ended)
      place(m_position, entry::transport, parent);

    int64_t late = 0;
    int64_t back = m_content->take_backward_step(time_value{left}, parent);
    if(!repeats && back >= m_position - first)
    {
      back = m_position - first;
      const auto needed = int64_t(std::ceil(double(back) / factor));
      step = std::clamp<int64_t>(std::max(needed, least(factor)), 1, left);
      if(step > needed)
        late = int64_t(double(step - needed) * factor);
    }

    const int32_t s0 = sample_at(parent, into.impl + played);
    const int32_t s1 = sample_at(parent, into.impl + played + step);
    itv.play_envelope(from.impl - played, from.impl - played - step);
    m_content->tick_offset_speed_precomputed(
        time_value{-back}, parent.offset + into + time_value{played}, parent, s0,
        samples_between(s0, s1));
    m_position = m_content->get_date().impl;
    played += step;
    if(late > 0 && loops_back()
       && !loop_past(late, parent, into.impl + played, total - played))
      break;
  }
}

void clip::state(const token_request& tok)
{
  if(m_enter || !m_running)
  {
    // A seek into the window sends the values of the start state. A launch
    // sends all of it, wherever it starts from.
    const bool launched = m_entry == entry::start || tok.prev_date == time_value{};
    const auto sends = std::exchange(m_sends, seek_sends::nothing);
    if(!m_running && !launched && sends == seek_sends::latest)
      send_values(*m_start, tok.start_sample);
    const seek_scope scope{scope_of(sends)};
    enter(tok.prev_date, m_entry, launched, tok);
    m_entry = entry::start;
  }
  play(tok, time_value{}, tok.prev_date, tok.date);
}

void clip::start()
{
  leave();
  m_sends = seek_sends::latest;
  m_enter = true;
  m_entry = entry::start;
}

void clip::stop()
{
  leave();
  m_sends = seek_sends::nothing;
  m_enter = false;
  m_entry = entry::start;
}

void clip::pause()
{
  if(m_running && m_content->running())
    m_content->pause();
}

void clip::resume()
{
  if(m_running && m_content->running())
    m_content->resume();
}

void clip::loop_to(time_value date)
{
  jump(entry::loop, date);
}

seek_sends clip::sends_alone(entry how) noexcept
{
  return how == entry::offset ? seek_sends::latest : seek_sends::nothing;
}

seek_scope::kind clip::scope_of(seek_sends sends) noexcept
{
  switch(sends)
  {
    case seek_sends::nothing:
      return seek_scope::silent;
    case seek_sends::kept:
      return seek_scope::known;
    case seek_sends::latest:
      break;
  }
  return seek_scope::start;
}

void clip::jump(entry how, time_value date)
{
  m_enter = true;
  m_entry = how;
  m_sends = seek_scope::sends(date, how == entry::offset);
  if(!unmuted() || bypassed())
  {
    if(m_sends == seek_sends::kept)
      m_sends = sends_alone(how);
  }
  else if(seek_scope::collects())
  {
    held(seek_scope::at(date));
  }
}

void clip::held(const seek_frame& f)
{
  const auto state_at = [&](const time_event& ev, time_value date) {
    for(const auto& proc : ev.get_time_processes())
      if(auto st = dynamic_cast<nodes::state_writer*>(proc->node.get()))
        st->held(f.order_of(date));
  };
  if(f.date > time_value{} || !f.running)
    state_at(*m_start, time_value{});
  if(f.date >= m_settings.length && !m_settings.length.infinite())
    state_at(*m_end, m_settings.length);
  auto content = f;
  content.ended = f.date >= m_settings.length && !m_settings.length.infinite();
  held_content(content);
}

double clip::seek_factor(double speed) const noexcept
{
  token_request parent;
  parent.speed = speed;
  return m_content->local_time_factor(parent);
}

void clip::held_content(const seek_frame& f)
{
  const auto [begin, end] = played_range();
  const double factor = seek_factor(f.speed);
  const int64_t length = end - begin;
  const int64_t first = content_start();
  const int64_t position = first + int64_t(std::floor(f.date.impl * factor));
  if(length <= 0 || factor <= 0.)
    return;

  // From where the content was at `from` to where it was at `to`, had it no loop
  const auto play = [&](int64_t from, int64_t to, int64_t at, bool runs, bool by_owner,
                        bool wraps = false, bool only_values = false) {
    const auto date = [&](int64_t p) {
      return time_value{std::llround(double(std::max(p, int64_t{}) - first) / factor)};
    };
    auto frame
        = f.part(
            {this, node->graph_order}, date(from), std::min(date(to), f.date),
            time_value{at}, runs, factor, wraps);
    frame.by_owner = by_owner;
    frame.only_values |= only_values;
    frame.ended = m_settings.end != clip_end_mode::loop && (f.ended || at >= end);
    m_content->held(frame);
  };

  if(m_settings.end != clip_end_mode::loop)
  {
    if(position < 0)
      return;
    const bool runs = f.running && position < end;
    // Held, its processes get an empty tick
    const bool ticks
        = runs || (f.running && m_settings.end == clip_end_mode::hold);
    const int64_t to = std::min(position, end);
    play(first, to, to, runs, ticks);
    return;
  }

  int64_t pass = std::max<int64_t>(0, (position - begin) / length);
  if(pass > 0 && !f.running && (position - begin) % length == 0)
    pass--;
  const auto start_of = [&](int64_t p) { return p > 0 ? begin + p * length : first; };
  // What is before the loop is not set again by its passes
  if(pass > 1 && first < begin)
    play(first, start_of(1), end, false, f.by_owner);
  else if(pass > 1)
    play(first, first, first, false, f.by_owner, false, true);
  if(pass > 0)
    play(start_of(pass - 1), start_of(pass), end, false, f.by_owner, pass > 1);
  if(position >= 0)
    play(
        start_of(pass), position, position - pass * length, f.running, f.by_owner,
        pass > 0);
}

void clip::offset_impl(time_value date)
{
  jump(entry::offset, date);
}

void clip::transport_impl(time_value date)
{
  jump(entry::transport, date);
}

void clip::mute_impl(bool b)
{
  m_content->mute_from_parent(b);
  mute_states();
}

void clip::bypass_impl(bool b)
{
  m_content->bypass_from_parent(b);
  mute_states();
}

void clip::mute_states()
{
  const bool silent = !unmuted() || bypassed();
  m_start->mute(silent);
  m_end->mute(silent);
}
}
