// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/editor/scenario/detail/continuity.hpp>
#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/hash_map.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/editor/exceptions.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/seek.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

namespace ossia
{
using DateMap = ossia::ptr_map<time_sync*, ossia::time_value>;
using EventPtr = std::shared_ptr<ossia::time_event>;
using IntervalPtr = std::shared_ptr<ossia::time_interval>;
static void process_timesync_dates(time_sync& t, DateMap& map)
{
  map.insert(std::make_pair(&t, t.get_date()));

  for(EventPtr& ev : t.get_time_events())
  {
    for(IntervalPtr& cst : ev->next_time_intervals())
    {
      if(!cst->graphal)
        process_timesync_dates(cst->get_end_event().get_time_sync(), map);
    }
  }
}

static void process_offset(
    time_sync& timesync, ossia::time_value offset,
    ossia::flat_set<ossia::time_event*>& seen_events)
{
  time_value date = timesync.get_date();

  for(const std::shared_ptr<ossia::time_event>& ev_ptr : timesync.get_time_events())
  {
    if(seen_events.insert(ev_ptr.get()).second == false)
      continue;

    auto& event = *ev_ptr;
    time_event::status eventStatus;

    // evaluate event status considering its time sync date
    if(date < offset)
    {
      eventStatus = event.get_offset_status();
    }
    else if(date == offset)
    {
      eventStatus = time_event::status::PENDING;
    }
    else
    {
      eventStatus = time_event::status::NONE;
    }

    // evaluate event status considering previous time intervals
    for(const auto& timeInterval : event.previous_time_intervals())
    {
      time_value intervalOffset
          = offset - timeInterval->get_start_event().get_time_sync().get_date();

      if(intervalOffset < Zero)
      {
        eventStatus = time_event::status::NONE;
      }
      else if(
          intervalOffset >= Zero && intervalOffset <= timeInterval->get_max_duration())
      {
        eventStatus = intervalOffset > timeInterval->get_min_duration()
                          ? time_event::status::PENDING
                          : time_event::status::NONE;
      }
      else if(intervalOffset > timeInterval->get_max_duration())
      {
        eventStatus = event.get_offset_status();
      }
    }

    // setup event status
    event.set_status(eventStatus);

    // add HAPPENED event to offset event list
    if(eventStatus == time_event::status::HAPPENED)
    {
      // propagate offset processing to setup all TimeEvents
      for(const auto& timeInterval : event.next_time_intervals())
      {
        process_offset(
            timeInterval->get_end_event().get_time_sync(), offset, seen_events);
      }
    }
  }
}

bool scenario::happened(const time_event& ev) const noexcept
{
  return ev.seek_mark == m_seek_mark + 1;
}

//! Marks what happened in the pass, as if every trigger fired at its date.
void scenario::find_happened(time_sync& sync, const seek_frame& pass)
{
  const auto date = sync.get_date();
  // Where a pass ends, what is there happens in its last tick. What is at the
  // position happens in the next one, if nothing else is waited for.
  if(date > pass.date
     || (pass.running && date == pass.date
         && sync.get_expression() != expressions::expression_true()))
    return;

  const bool here = pass.running && date == pass.date;
  for(const auto& ev : sync.get_time_events())
  {
    if(ev->seek_mark >= m_seek_mark)
      continue;
    // Its condition is for the next tick to look at
    if(here && ev->get_expression() != expressions::expression_true())
      continue;
    const auto& previous = ev->previous_time_intervals();
    if(!previous.empty() && ossia::none_of(previous, [&](const auto& itv) {
         return !itv->graphal && happened(itv->get_start_event());
       }))
      continue;

    const bool happens = ev->get_offset_status() == time_event::status::HAPPENED;
    ev->seek_mark = m_seek_mark + happens;
    if(!happens)
      continue;
    for(const auto& itv : ev->next_time_intervals())
      if(!itv->graphal)
        find_happened(itv->get_end_event().get_time_sync(), pass);
  }
}

bool scenario::goes_first(const time_interval& a, const time_interval& b) const noexcept
{
  const auto& a_sync = a.get_start_event().get_time_sync();
  const auto& b_sync = b.get_start_event().get_time_sync();
  if(&a_sync != &b_sync)
    return sync_compare{}(&a_sync, &b_sync);
  // Not the order in the sync: it changes when an interval is moved
  const auto it = ossia::find_if(
      m_intervals, [&](const auto& itv) { return itv.get() == &a || itv.get() == &b; });
  return &a != &b && it != m_intervals.end() && it->get() == &a;
}

bool scenario::decides(const group_start& a, const group_start& b) const noexcept
{
  if(a.interval->exclusive_group != b.interval->exclusive_group)
    return a.interval->exclusive_group < b.interval->exclusive_group;
  if(a.into != b.into)
    return a.into > b.into;
  if(a.launched != b.launched)
    return a.launched;
  return goes_first(*a.interval, *b.interval);
}

//! The order in which playing chooses among the members of a group: the last
//! date, then goes_first(). It has to be the same for every pair, or a seek
//! could reject them all.
bool scenario::replaces(
    const time_interval& other, const time_interval& itv) const noexcept
{
  // One of no length never plays: it stops nothing.
  if(other.get_max_duration() == 0_tv)
    return false;
  const auto date = itv.get_start_event().get_time_sync().get_date();
  const auto other_date = other.get_start_event().get_time_sync().get_date();
  return other_date != date ? other_date > date : goes_first(other, itv);
}

time_value scenario::replaced_at(const time_interval& itv) const noexcept
{
  time_value res{Infinite};
  if(m_mode != scenario_execution_mode::exclusive_groups || itv.exclusive_group < 0)
    return res;

  for(const auto& ptr : m_intervals)
  {
    const time_interval& other = *ptr;
    if(&other != &itv && other.exclusive_group == itv.exclusive_group
       && happened(other.get_start_event()) && replaces(other, itv))
      res = std::min(res, other.get_start_event().get_time_sync().get_date());
  }
  return res;
}

bool scenario::ends_at(const time_interval& itv, time_value position) const noexcept
{
  const auto it = m_offset_durations.find(const_cast<time_interval*>(&itv));
  const auto max
      = it != m_offset_durations.end() ? it->second.max : itv.get_max_duration();
  return position == itv.get_nominal_duration() && position >= max;
}

//! Whether what is at the position happens in the next tick, for sure.
bool scenario::happens_next(time_sync& sync) const noexcept
{
  if(!fires_by_itself(sync) || sync.has_sync_rate())
    return false;
  const auto date = sync.get_date();
  bool any = false;
  for(const auto& ev : sync.get_time_events())
  {
    for(const auto& itv : ev->previous_time_intervals())
    {
      const auto& start = itv->get_start_event();
      if(itv->graphal || !happened(start)
         || start.get_time_sync().get_date() + itv->get_nominal_duration() > date)
        return false;
      any = true;
    }
  }
  return any;
}

void scenario::sent_by_seek(time_event& ev) noexcept
{
  ev.sought_tick = 0;
  if(ev.sought_serial != seek_scope::serial())
    return;
#if defined(OSSIA_SCENARIO_DATAFLOW) && defined(__cpp_rtti)
  for(const auto& proc : ev.get_time_processes())
    if(auto writer = dynamic_cast<ossia::nodes::state_writer*>(proc->node.get()))
      writer->only_events = std::exchange(writer->seek.sends_values, false);
#endif
}

void scenario::held_in_pass(const seek_frame& pass, bool with_running)
{
  m_seek_mark += 2;
  find_happened(*m_nodes[0], pass);

#if defined(OSSIA_SCENARIO_DATAFLOW) && defined(__cpp_rtti)
  const bool sends_reached = seek_scope::sends_reached();
  for(const auto& sync : m_nodes)
  {
    const auto date = sync->get_date();
    if(date > pass.date)
      continue;
    auto when = pass.order_of(date);
    using sent_by = ossia::nodes::state_writer::sent_by;
    auto who = sent_by::seek;
    const bool here = pass.running && date == pass.date;
    if(here)
      who = sends_reached && when.age == 0 && when.before == 0 && happens_next(*sync)
                ? sent_by::seek_only_values
                : sent_by::tick;
    const bool by_tick = who == sent_by::tick;

    for(const auto& ev : sync->get_time_events())
    {
      if(!happened(*ev))
        continue;
      when.at_position = when.at_end = sends_reached && !by_tick && when.age == 0
                                       && when.before == 0
                                       && !ev->previous_time_intervals().empty();
      if(here && !by_tick)
      {
        ev->sought_tick = m_tick_count + 1;
        ev->sought_serial = seek_scope::serial();
      }
      for(const auto& proc : ev->get_time_processes())
        if(auto writer = dynamic_cast<ossia::nodes::state_writer*>(proc->node.get()))
        {
          writer->held(when, who);
          if(when.at_position)
            seek_scope::add_reached(proc->node);
        }
    }
  }
#endif

  for(const auto& itv : m_intervals)
  {
    if(itv->graphal || !happened(itv->get_start_event()))
      continue;
    const auto start = itv->get_start_event().get_time_sync().get_date();
    const auto end
        = std::min(start + itv->get_nominal_duration(), replaced_at(*itv));
    // At its end, all it still does is what is at the end
    const bool runs = pass.running && end >= pass.date
                      && !(end == pass.date && ends_at(*itv, end - start));
    // One that starts at the position is not moved
    if(runs && !with_running && start != pass.date)
      continue;
    const auto until = std::min(end, pass.date);
    auto frame = pass.part(
        {itv.get(), itv->node->graph_order}, start, until, until - start, runs);
    frame.ended = !runs && until == start + itv->get_nominal_duration()
                  && !(pass.running && until == pass.date);
    frame.speed = itv->speed_in(pass.speed);
    itv->held(frame);
  }
}

void scenario::held(const seek_frame& f)
{
  while(!m_finishing.empty())
    restore_finished(*m_finishing.begin()->first);

  for_each_pass(
      {this, node->graph_order}, f, m_loops, m_start_offset, m_loop_duration,
      [this](const seek_frame& pass, time_value) { held_in_pass(pass, true); });
}

void scenario::held_before(const seek_frame& f)
{
  if(!unmuted() || bypassed())
    return;
  while(!m_finishing.empty())
    restore_finished(*m_finishing.begin()->first);

  for_each_pass(
      {this, node->graph_order}, f, m_loops, m_start_offset, m_loop_duration,
      [this](const seek_frame& pass, time_value) { held_in_pass(pass, false); });
}

time_value scenario::position_at(time_value date) const noexcept
{
  if(m_loops && m_loop_duration > 0_tv)
    date = time_value{date.impl % m_loop_duration.impl};
  return std::max(m_start_offset + date, 0_tv);
}

void scenario::stop_no_longer_running(
    const interval_set& before, const interval_set& after)
{
  for(time_interval* itv : before)
  {
    if(after.find(itv) == after.end())
    {
      if(itv->running())
      {
        record(*itv, scenario_execution_event::stopped);
        mark_end_discontinuous{}(*itv);
      }
      stop_on_seek(*itv);
    }
  }
  for(time_interval* itv : after)
    if(before.find(itv) == before.end())
      record(*itv, scenario_execution_event::started);
}

void scenario::stop_on_seek(time_interval& itv)
{
#if defined(__cpp_rtti)
  const auto set_seeking = [&itv](bool b) {
    for(const auto& proc : itv.get_time_processes())
      if(auto sc = dynamic_cast<scenario*>(proc.get()))
        sc->m_seeking = b;
  };
  set_seeking(true);
  itv.stop();
  set_seeking(false);
#else
  itv.stop();
#endif
}

bool scenario::replaced_in_group(const time_interval& itv) const noexcept
{
  if(m_mode != scenario_execution_mode::exclusive_groups || itv.exclusive_group < 0)
    return false;

  return ossia::any_of(m_intervals, [&](const auto& ptr) {
    const time_interval& other = *ptr;
    return &other != &itv && other.exclusive_group == itv.exclusive_group
           && (uint8_t(other.get_start_event().get_status())
               & ~uint8_t(time_event::status::FINISHED))
                  == uint8_t(time_event::status::HAPPENED)
           && replaces(other, itv);
  });
}

void scenario::loop_impl(ossia::time_value offset)
{
  m_looping = true;
  {
    const seek_scope scope{seek_scope::silent};
    if(offset > 0_tv && seek_scope::collects() && unmuted() && !bypassed())
      held_in_pass(
          {.date = offset,
           .limit = 0,
           .pass = {this, node->graph_order},
           .speed = seek_scope::at(offset).speed,
           .running = true,
           .by_owner = true},
          false);
    const auto before = seek_scope::set_pass({0, {this, node->graph_order}});
    transport_to(offset);
    seek_scope::set_pass(before);
  }
  m_looping = false;

  // The requests are kept, except those for a date past the end of the loop:
  // it is never reached.
  if(m_loops && m_loop_duration > 0_tv)
  {
    const auto end = m_start_offset + m_loop_duration;
    const auto unreachable = [&](const quantized_interval& q) {
      return !q.date.infinite() && q.date >= end;
    };
    m_itv_to_start.erase(
        std::remove_if(m_itv_to_start.begin(), m_itv_to_start.end(), unreachable),
        m_itv_to_start.end());
    for(const auto& q : m_itv_to_stop)
      if(unreachable(q))
        abandon(q);
    m_itv_to_stop.erase(
        std::remove_if(m_itv_to_stop.begin(), m_itv_to_stop.end(), unreachable),
        m_itv_to_stop.end());
  }
}

void scenario::transport_impl(ossia::time_value date)
{
  const seek_scope scope{seek_scope::reached};
  if(seek_scope::sends(date, false) == seek_sends::latest)
    return transport_to(0_tv);
  const auto frame = seek_scope::at(date);
  if(seek_scope::collects())
    held_before(frame);

  const auto pass = position_at(date) - m_start_offset;
  const auto before = seek_scope::set_pass(
      pass.impl < frame.limit
          ? seek_scope::pass_start{pass.impl, {this, node->graph_order}}
          : seek_scope::pass_start{frame.limit, frame.pass});
  transport_to(position_at(date));
  seek_scope::set_pass(before);
}

void scenario::offset_impl(ossia::time_value date)
{
  const seek_scope scope;
  const auto frame = seek_scope::at(date);
  if(seek_scope::collects())
    held_before(frame);

  const auto pass = position_at(date) - m_start_offset;
  const auto before = seek_scope::set_pass(
      pass.impl < frame.limit
          ? seek_scope::pass_start{pass.impl, {this, node->graph_order}}
          : seek_scope::pass_start{frame.limit, frame.pass});
  offset_to(position_at(date));
  seek_scope::set_pass(before);
}

void scenario::transport_to(ossia::time_value offset)
{
  if(offset == 0_tv)
  {
    // Seeking back to the beginning is the same execution: the events of what
    // the seek stopped, and the run counts, are kept.
    const bool playing = !m_last_date.infinite();
    const bool running = m_running;
    m_seeking = true;
    stop();
    m_seeking = false;
    if(playing)
      m_last_date = 0_tv;
    start();
    m_running = running;
    return;
  }

  // reset internal offset list and state

  ossia::flat_set<ossia::time_event*> seen_events;
  seen_events.reserve(m_intervals.size() * 1.5);

  const auto previouslyRunning = m_runningIntervals;
  prepare_offset();

  // Precompute the default date of every timesync.
  ossia::ptr_map<time_sync*, ossia::time_value> time_map;
  process_timesync_dates(*m_nodes[0], time_map);

  // Set *every* time interval prior to this one to be rigid
  // note : this change the semantics of the score and should not be done like
  // this;
  // it's only a temporary (1 year later: haha) bugfix for
  // https://github.com/ossia/score/issues/253 .
  for(auto& elt : time_map)
  {
    if(elt.second < offset)
    {
      for(const EventPtr& ev : elt.first->get_time_events())
      {
        for(const IntervalPtr& cst_ptr : ev->previous_time_intervals())
        {
          time_interval& cst = *cst_ptr;
          auto dur = cst.get_nominal_duration();
          make_rigid(cst, dur, dur);
        }
      }
    }
    else
    {
      for(const EventPtr& ev_ptr : elt.first->get_time_events())
      {
        for(const IntervalPtr& cst_ptr : ev_ptr->previous_time_intervals())
        {
          time_interval& cst = *cst_ptr;
          auto& start_tn = cst.get_start_event().get_time_sync();
          auto start_date_it = time_map.find(&start_tn);
          if(start_date_it != time_map.end())
          {
            auto start_date = start_date_it->second;
            if(start_date < offset)
            {
              auto dur = cst.get_nominal_duration();
              auto dur_min = cst.get_min_duration();
              if(dur_min < dur)
                make_rigid(cst, offset - start_date, cst.get_max_duration());
            }
          }
        }
      }
    }
  }

  // propagate offset from the first TimeSync
  process_offset(*m_nodes[0], offset, seen_events);

  // offset all TimeIntervals
  for(const auto& timeInterval : m_intervals)
  {
    ossia::time_interval& cst = *timeInterval;

    const auto& sev = cst.get_start_event();
    const auto& stn = sev.get_time_sync();
    const auto start_date = sev.get_time_sync().get_date();
    const bool all_empty = ossia::all_of(stn.get_time_events(), [](const auto& ev) {
      return ev->previous_time_intervals().empty();
    });

    if(all_empty && &stn != m_nodes[0].get())
      continue;

    // offset TimeInterval's Clock
    const time_value intervalOffset = offset - start_date;

    if(intervalOffset >= Zero && intervalOffset <= cst.get_max_duration()
       && sev.get_status() == time_event::status::HAPPENED && !replaced_in_group(cst))
    {
      cst.enter_run();
      const seek_scope known{
          ends_at(cst, intervalOffset) ? seek_scope::known : seek_scope::keep};
      cst.transport(intervalOffset);
      m_runningIntervals.insert(&cst);
    }
    else
    {
      const seek_scope idle{seek_scope::ignore};
      cst.transport(Zero);
    }
  }

  stop_no_longer_running(previouslyRunning, m_runningIntervals);
  m_last_date = offset;
}

void scenario::offset_to(ossia::time_value offset)
{
  // The start is not waited for anymore when it has happened: play again from it
  if(offset == 0_tv)
    return transport_to(offset);

  // reset internal offset list and state

  ossia::flat_set<ossia::time_event*> seen_events;
  seen_events.reserve(m_intervals.size() * 1.5);

  const auto previouslyRunning = m_runningIntervals;
  prepare_offset();

  // Precompute the default date of every timesync.
  ossia::ptr_map<time_sync*, ossia::time_value> time_map;
  process_timesync_dates(*m_nodes[0], time_map);

  // Set *every* time interval prior to this one to be rigid
  // note : this change the semantics of the score and should not be done like
  // this;
  // it's only a temporary (1 year later: haha) bugfix for
  // https://github.com/ossia/score/issues/253 .
  for(auto& elt : time_map)
  {
    if(elt.second < offset)
    {
      for(const EventPtr& ev : elt.first->get_time_events())
      {
        for(const IntervalPtr& cst_ptr : ev->previous_time_intervals())
        {
          time_interval& cst = *cst_ptr;
          auto dur = cst.get_nominal_duration();
          make_rigid(cst, dur, dur);
        }
      }
    }
    else
    {
      for(const EventPtr& ev_ptr : elt.first->get_time_events())
      {
        for(const IntervalPtr& cst_ptr : ev_ptr->previous_time_intervals())
        {
          time_interval& cst = *cst_ptr;
          auto& start_tn = cst.get_start_event().get_time_sync();
          auto start_date_it = time_map.find(&start_tn);
          if(start_date_it != time_map.end())
          {
            auto start_date = start_date_it->second;
            if(start_date < offset)
            {
              auto dur = cst.get_nominal_duration();
              auto dur_min = cst.get_min_duration();
              if(dur_min < dur)
                make_rigid(cst, offset - start_date, cst.get_max_duration());
            }
          }
        }
      }
    }
  }

  // propagate offset from the first TimeSync
  process_offset(*m_nodes[0], offset, seen_events);

  // offset all TimeIntervals
  for(const auto& timeInterval : m_intervals)
  {

    ossia::time_interval& cst = *timeInterval;

    auto& sev = cst.get_start_event();
    auto& stn = sev.get_time_sync();
    auto start_date = sev.get_time_sync().get_date();
    auto end_date = start_date + cst.get_nominal_duration();
    bool all_empty = ossia::all_of(stn.get_time_events(), [](const auto& ev) {
      return ev->previous_time_intervals().empty();
    });

    if(all_empty && &stn != m_nodes[0].get())
      continue;

    // offset TimeInterval's Clock
    if(start_date <= offset && offset <= end_date)
    {
      // A currently playing interval
      if(sev.get_status() == time_event::status::HAPPENED && !replaced_in_group(cst))
      {
        cst.enter_run();
        const seek_scope known{
            ends_at(cst, offset - start_date) ? seek_scope::known : seek_scope::keep};
        cst.offset(offset - start_date);

        m_runningIntervals.insert(&cst);
      }
    }
  }

  stop_no_longer_running(previouslyRunning, m_runningIntervals);
  m_last_date = offset;
}

void scenario::prepare_offset()
{
  // The offset recomputes all of this from the new date: clear what the
  // execution or a previous offset left. A pending finish goes first, so
  // that the durations saved for the offset are the interval's own.
  while(!m_finishing.empty())
    restore_finished(*m_finishing.begin()->first);
  restore_durations();
  for(const auto& node : m_nodes)
    node->reset();

  // A seek that begins the execution begins its records as well.
  if(!m_looping && m_last_date.infinite())
  {
    m_events.clear();
    for(auto& itv : m_intervals)
      itv->reset_runs();
  }

  m_runningIntervals.clear();
  if(!m_looping)
  {
    m_itv_to_start.clear();
    for(const auto& q : m_itv_to_stop)
      abandon(q);
    m_itv_to_stop.clear();
  }
  m_pendingEvents.clear();
  m_maxReachedEvents.clear();
  m_overticks.clear();
  m_reached_at_end.clear();
  m_ready_overticks.clear();
  m_ready_cascaded.clear();
  m_itv_end_map.clear();
}

void scenario::make_rigid(time_interval& itv, time_value min, time_value max)
{
  m_offset_durations.insert(
      {&itv, saved_durations{itv.get_min_duration(), itv.get_max_duration()}});
  itv.set_min_duration(min);
  itv.set_max_duration(max);
}

void scenario::restore_durations()
{
  for(auto& [itv, durations] : m_offset_durations)
  {
    itv->set_min_duration(durations.min);
    itv->set_max_duration(durations.max);
  }
  m_offset_durations.clear();
}
}
