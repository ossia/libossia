// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/editor/scenario/detail/continuity.hpp>
#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/flat_multimap.hpp>
#include <ossia/detail/hash_map.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/editor/exceptions.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>
#include <ossia/editor/state/detail/state_flatten_visitor.hpp>
#include <ossia/editor/state/flat_vec_state.hpp>

namespace ossia
{
using past_events_map = ossia::flat_multimap<time_value, time_event*>;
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

void process_offset(
    time_sync& timesync, ossia::time_value offset, past_events_map& pastEvents,
    ossia::flat_set<ossia::time_event*>& seen_events)
{
  time_value date = timesync.get_date();
  auto get_event_status = [](const time_event& event) {
    switch(event.get_offset_behavior())
    {
      case time_event::offset_behavior::EXPRESSION_TRUE:
        return time_event::status::HAPPENED;
      case time_event::offset_behavior::EXPRESSION_FALSE:
        return time_event::status::DISPOSED;
      case time_event::offset_behavior::EXPRESSION:
        return expressions::evaluate(event.get_expression())
                   ? time_event::status::HAPPENED
                   : time_event::status::DISPOSED;
      default:
        return time_event::status::NONE;
    }
  };

  for(const std::shared_ptr<ossia::time_event>& ev_ptr : timesync.get_time_events())
  {
    if(seen_events.insert(ev_ptr.get()).second == false)
      continue;

    auto& event = *ev_ptr;
    time_event::status eventStatus;

    // evaluate event status considering its time sync date
    if(date < offset)
    {
      eventStatus = get_event_status(event);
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
        eventStatus = get_event_status(event);
      }
    }

    // setup event status
    event.set_status(eventStatus);

    // add HAPPENED event to offset event list
    if(eventStatus == time_event::status::HAPPENED)
    {
      if(!ev_ptr->get_time_processes().empty())
      {
        pastEvents.insert(std::make_pair(date, ev_ptr.get()));
      }

      // propagate offset processing to setup all TimeEvents
      for(const auto& timeInterval : event.next_time_intervals())
      {
        process_offset(
            timeInterval->get_end_event().get_time_sync(), offset, pastEvents,
            seen_events);
      }
    }
  }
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

  const auto date = itv.get_start_event().get_time_sync().get_date();
  // Of those that start together, playing keeps the first.
  bool before = true;
  for(const auto& ptr : m_intervals)
  {
    const time_interval& other = *ptr;
    if(&other == &itv)
    {
      before = false;
      continue;
    }
    if(other.exclusive_group != itv.exclusive_group)
      continue;
    const auto& start = other.get_start_event();
    if((uint8_t(start.get_status()) & ~uint8_t(time_event::status::FINISHED))
       != uint8_t(time_event::status::HAPPENED))
      continue;
    const auto other_date = start.get_time_sync().get_date();
    if(other_date > date || (other_date == date && before))
      return true;
  }
  return false;
}

void scenario::loop_impl(ossia::time_value offset)
{
  m_looping = true;
  transport_impl(offset);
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

void scenario::transport_impl(ossia::time_value offset)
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

  // a temporary list to order all past events to build the
  // offset state
  past_events_map pastEvents;
  pastEvents.reserve(this->m_intervals.size() * 1.5);
  ossia::flat_set<ossia::time_event*> seen_events;
  seen_events.reserve(pastEvents.size());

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
  process_offset(*m_nodes[0], offset, pastEvents, seen_events);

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
      cst.transport(intervalOffset);
      m_runningIntervals.insert(&cst);
    }
    else
    {
      cst.transport(Zero);
    }
  }

  stop_no_longer_running(previouslyRunning, m_runningIntervals);
  m_last_date = offset;
}

void scenario::offset_impl(ossia::time_value offset)
{
  // The start is not waited for anymore when it has happened: play again from it
  if(offset == 0_tv)
    return transport_impl(offset);

  // reset internal offset list and state

  // a temporary list to order all past events to build the
  // offset state
  past_events_map pastEvents;
  pastEvents.reserve(this->m_intervals.size() * 1.5);
  ossia::flat_set<ossia::time_event*> seen_events;
  seen_events.reserve(pastEvents.size());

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
  process_offset(*m_nodes[0], offset, pastEvents, seen_events);

  // build offset state from all ordered past events
  if(unmuted())
  {
#if defined(OSSIA_SCENARIO_DATAFLOW) && defined(__cpp_rtti)
    ossia::state state;

    for(const auto& e : pastEvents)
    {
      for(const auto& proc : e.second->get_time_processes())
      {
        if(auto p = dynamic_cast<const ossia::nodes::state_writer*>(proc->node.get()))
        {
          merge_flatten_and_filter(state, p->data);
        }
      }

      // does not guarantee the order
      // e.second->tick(0_tv, 0., 0_tv);
    }
    state.launch();
#endif
  }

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
