// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/editor/scenario/detail/continuity.hpp>
#include <ossia/dataflow/graph/graph_utils.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/editor/exceptions.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

namespace ossia
{

scenario::scenario()
// : m_sg{*this}
{
  // create the start TimeSync
#if defined(OSSIA_SCENARIO_DATAFLOW)
  node = std::make_shared<ossia::nodes::scenario>();
#if !defined(OSSIA_FREESTANDING)
  ((ossia::nodes::forward_node*)this->node.get())->audio_in.sources.reserve(1024);
#endif
#endif
  add_time_sync(std::make_shared<time_sync>());
  this->m_nodes.front()->set_start(true);

#if !defined(OSSIA_FREESTANDING)
  m_intervals.reserve(1024);
  m_nodes.reserve(1024);
  m_pendingEvents.reserve(m_nodes.capacity() * 2);
  m_maxReachedEvents.reserve(m_nodes.capacity() * 2);
  m_overticks.reserve(m_nodes.capacity());
  m_itv_end_map.reserve(m_intervals.capacity());
  m_endNodes.reserve(m_nodes.capacity());
  // Caches the tick fills: never grown on the audio thread
  m_ready_overticks.reserve(m_nodes.capacity());
  m_ready_cascaded.reserve(m_nodes.capacity());
  m_started.reserve(m_intervals.capacity());
  m_launched.reserve(m_intervals.capacity());
  // How many clips can be launched, stopped or finished in one tick without
  // allocating. Fixed: clips can be added on the audio thread.
  constexpr std::size_t clips = 256;
  m_itv_to_start.reserve(clips);
  m_itv_to_stop.reserve(clips);
  m_due_starts.reserve(clips);
  m_late_starts.reserve(clips);
  m_running_in.reserve(clips);
  m_group_members.reserve(clips);
  m_follows.reserve(clips);
  m_stopped_between_loops.reserve(clips);
  m_abandoned_fades.reserve(clips);
  m_cascade_group_starts.reserve(clips);
  m_finishing.reserve(clips);
  m_consumed_overticks.reserve(clips);
  m_handed_ticks.reserve(clips);
  m_retry_syncs.reserve(clips);
  m_backward_overticks.reserve(clips);
  m_startNodes.reserve(clips);
  m_startNodesToProcess.reserve(clips);
  m_events.reserve(2 * clips);
  // m_rootNodes.reserve(1024);

  m_runningIntervals.reserve(1024);
  m_waitingNodes.reserve(1024);
  m_component_visit_cache.reserve(1024);
  m_component_visit_stack.reserve(1024);
  m_other_syncs.reserve(1024);
#endif
}

scenario::~scenario()
{
  for(auto& timesync : m_nodes)
  {
    timesync->cleanup();
  }
}

void scenario::update_roots()
{
  // Kept storage: a loop starts the scenario again in the tick
  m_rootNodes.clear();
  for(const auto& node : m_nodes)
    if(node->is_start())
      m_rootNodes.push_back(node.get());
}

void scenario::start()
{
  m_running = true;
  m_launched.clear();
  m_runningIntervals.reserve(m_intervals.size());
  m_waitingNodes.reserve(m_nodes.size());
  m_pendingEvents.reserve(m_nodes.size() * 2);
  m_maxReachedEvents.reserve(m_nodes.size() * 2);
  m_overticks.reserve(m_nodes.size());
  m_itv_end_map.reserve(m_intervals.size());
  m_endNodes.reserve(m_nodes.size());
  m_component_visit_cache.reserve(m_nodes.size());
  m_component_visit_stack.reserve(m_nodes.size());
  m_other_syncs.reserve(m_nodes.size());
  // Caches the tick fills: never grown on the audio thread
  m_ready_overticks.reserve(m_nodes.capacity());
  m_ready_cascaded.reserve(m_nodes.capacity());
  m_started.reserve(m_intervals.capacity());
  m_launched.reserve(m_intervals.capacity());
  update_roots();
  // Not after a seek, which began the execution or goes on with it.
  if(!m_looping && m_last_date.infinite())
  {
    m_events.clear();
    for(auto& itv : m_intervals)
      itv->reset_runs();
  }

  for(auto node : m_rootNodes)
  {
    m_waitingNodes.insert(node);
  }

  for(auto& node : m_nodes)
  {
    node->reset();
  }

  // start each TimeInterval if possible
  for(const auto& timeInterval : m_intervals)
  {
    time_interval& cst = *timeInterval;
    time_event::status startStatus = cst.get_start_event().get_status();
    time_event::status endStatus = cst.get_end_event().get_status();

    // the interval is in the past
    if(startStatus == time_event::status::HAPPENED
       && endStatus == time_event::status::HAPPENED)
    {
    }
    // the start of the interval is pending
    else if(
        startStatus == time_event::status::PENDING
        && endStatus == time_event::status::NONE)
    {
    }
    // the interval is supposed to be running
    else if(
        startStatus == time_event::status::HAPPENED
        && endStatus == time_event::status::NONE)
    {
      m_runningIntervals.insert(&cst);
      cst.start();
      record(cst, scenario_execution_event::started);
    }
    // the interval starts in the void and ends on a timesync that did
    // execute
    else if(
        startStatus == time_event::status::NONE
        && endStatus == time_event::status::HAPPENED)
    {
    }
    // the end of the interval is pending
    else if(
        startStatus == time_event::status::HAPPENED
        && endStatus == time_event::status::PENDING)
    {
      m_runningIntervals.insert(&cst);
      cst.start();
      record(cst, scenario_execution_event::started);
    }
    // the interval is in the future
    else if(
        startStatus == time_event::status::NONE && endStatus == time_event::status::NONE)
    {
    }
    else if(
        startStatus == time_event::status::DISPOSED
        && endStatus == time_event::status::DISPOSED)
    {
      // the interval is started by a false condition
    }
    // error
    else
    {
      ossia::logger().error(
          "scenario_impl::start:  start: {} ; end: {}", (int)startStatus,
          (int)endStatus);

      ossia_do_throw(
          execution_error,
          "scenario_impl::start: "
          "TimeEvent's status configuration of the "
          "TimeInterval is not handled");
    }
  }
}

void scenario::stop()
{
  // stop each running TimeIntervals
  for(const std::shared_ptr<ossia::time_interval>& timeInterval : m_intervals)
  {
    time_interval& cst = *timeInterval;
    if(cst.running())
    {
      record(cst, scenario_execution_event::stopped);
      mark_end_discontinuous{}(cst);
    }
    // What did not play is not started again by a seek: it must not get a stop.
    if(!m_seeking)
      cst.stop();
    else if(cst.running())
      stop_on_seek(cst);
  }

  for(const std::shared_ptr<ossia::time_sync>& node : m_nodes)
  {
    // A latched request does not outlive the execution it was made in. A
    // wrap is the same execution: triggers are kept as the launches are, the
    // one of a root waiting for its grid point included.
    const bool waiting = m_looping && node->is_start() && node->is_being_triggered();
    node->reset();
    if(!m_looping)
      node->end_trigger_request();
    else if(waiting)
      node->start_trigger_request();
  }

  m_runningIntervals.clear();
  clear_abandoned_fades();
  // The events stay, the stops above included: whoever reads them does so
  // after the scenario stopped. The next start clears them.
  if(!m_looping)
  {
    m_itv_to_start.clear();
    m_itv_to_stop.clear();
  }
  m_follows.clear();
  m_stopped_between_loops.clear();
  while(!m_finishing.empty())
    restore_finished(*m_finishing.begin()->first);
  m_waitingNodes.clear();
  m_pendingEvents.clear();
  m_maxReachedEvents.clear();
  m_overticks.clear();
  m_ready_overticks.clear();
  m_ready_cascaded.clear();
  m_itv_end_map.clear();
  restore_durations();
  m_last_date = ossia::Infinite;
  // A wrap stops and starts within one execution.
  if(!m_looping)
    m_running = false;
}

void scenario::pause()
{
  // pause all running TimeIntervals
  for(const auto& timeInterval : m_intervals)
  {
    auto& cst = *timeInterval;
    cst.pause();
  }
}

void scenario::resume()
{
  // resume all running TimeIntervals
  for(const auto& timeInterval : m_intervals)
  {
    auto& cst = *timeInterval;
    cst.resume();
  }
}

void scenario::add_time_interval(std::shared_ptr<time_interval> itv)
{
  // store the TimeInterval if it is not already stored
  if(!contains(m_intervals, itv))
  {
    time_sync* end_root{};

    if(m_last_date != ossia::Infinite)
    {
      auto& t = itv->get_end_event().get_time_sync();
      if(t.is_start())
        end_root = &t;
    }
    // m_sg.add_edge(itv.get());
#if defined(OSSIA_SCENARIO_DATAFLOW)
    if(node->muted())
      itv->mute_from_parent(true);
#endif
    m_intervals.push_back(std::move(itv));

    if(end_root)
    {
      m_waitingNodes.erase(end_root);
      update_roots();
    }
  }
}

void scenario::remove_time_interval(const std::shared_ptr<time_interval>& itv)
{
  if(itv)
  {
    // m_sg.remove_edge(itv.get());

    if(m_last_date != ossia::Infinite)
    {
      auto& t = itv->get_end_event().get_time_sync();
      if(t.is_start())
      {
        m_waitingNodes.insert(&t);
      }
      update_roots();
    }
    if(auto it = ossia::find(m_runningIntervals, itv.get());
       it != m_runningIntervals.end())
      m_runningIntervals.erase(it);
    if(auto it = ossia::find(m_itv_to_start, itv.get()); it != m_itv_to_start.end())
      m_itv_to_start.erase(it);
    if(auto it = ossia::find(m_itv_to_stop, itv.get()); it != m_itv_to_stop.end())
      m_itv_to_stop.erase(it);

    m_abandoned_fades.erase(
        std::remove(m_abandoned_fades.begin(), m_abandoned_fades.end(), itv.get()),
        m_abandoned_fades.end());
    m_itv_end_map.erase(itv.get());
    m_offset_durations.erase(itv.get());
    m_launched.erase(itv.get());
    m_stopped_between_loops.erase(
        std::remove_if(
            m_stopped_between_loops.begin(), m_stopped_between_loops.end(),
            [&](const auto& s) { return s.first == itv.get(); }),
        m_stopped_between_loops.end());
    restore_finished(*itv);
    for(auto& q : m_itv_to_start)
      if(q.legato == itv.get())
        q.legato = nullptr;
    // What was to follow it never will.
    m_itv_to_start.erase(
        std::remove_if(
            m_itv_to_start.begin(), m_itv_to_start.end(),
            [&](const quantized_interval& q) { return q.after == itv.get(); }),
        m_itv_to_start.end());
    // Readers compare event intervals to the ones they know: a freed address
    // could be taken by a new interval.
    std::erase_if(m_events, [&](const scenario_execution_event& e) {
      return e.interval == itv.get();
    });

    remove_one(m_intervals, itv);
  }
}

void scenario::add_time_sync(std::shared_ptr<time_sync> timeSync)
{
  // store a TimeSync if it is not already stored
  if(!contains(m_nodes, timeSync))
  {
    auto& t = *timeSync;
    // m_sg.add_vertice(&t);
#if defined(OSSIA_SCENARIO_DATAFLOW)
    if(node->muted())
      t.mute(true);
#endif
    m_nodes.push_back(std::move(timeSync));

    if(m_last_date != ossia::Infinite)
    {
      if(t.is_start())
      {
        m_waitingNodes.insert(&t);
        update_roots();
      }
    }
  }
}

void scenario::remove_time_sync(const std::shared_ptr<time_sync>& timeSync)
{
  if(timeSync)
  {
    // m_sg.remove_vertice(timeSync.get());
    m_waitingNodes.erase(timeSync.get());
    auto it = ossia::find(m_rootNodes, timeSync.get());
    if(it != m_rootNodes.end())
      m_rootNodes.erase(it);
    m_overticks.erase(timeSync.get());
    m_ready_overticks.erase(timeSync.get());
    m_ready_cascaded.erase(timeSync.get());
    m_endNodes.erase(timeSync.get());
    m_retry_syncs.erase(timeSync.get());

    remove_one(m_nodes, timeSync);
  }
}

const std::shared_ptr<time_sync>& scenario::get_start_time_sync() const
{
  return m_nodes[0];
}

const ptr_container<time_sync>& scenario::get_time_syncs() const
{
  return m_nodes;
}

const ptr_container<time_interval>& scenario::get_time_intervals() const
{
  return m_intervals;
}
void scenario::reset_subgraph(
    const ptr_container<time_sync>& syncs, const ptr_container<time_interval>& itvs,
    time_sync& root)
{
  for(const std::shared_ptr<ossia::time_sync>& sync : syncs)
  {
    sync->reset();
  }

  for(const std::shared_ptr<ossia::time_interval>& itv : itvs)
  {
    if(itv->running())
      mark_end_discontinuous{}(*itv);
    itv->stop();
    m_runningIntervals.erase(itv.get());
    m_itv_end_map.erase(itv.get());
  }
}

void scenario::set_exclusive(bool excl) noexcept
{
  set_execution_mode(
      excl ? scenario_execution_mode::exclusive : scenario_execution_mode::parallel);
}

void scenario::set_execution_mode(scenario_execution_mode m) noexcept
{
  m_mode = m;
  m_exclusive = (m == scenario_execution_mode::exclusive);
}

void scenario::finish_at(time_interval& itv, time_value date)
{
  if(!m_finishing.contains(&itv))
    m_finishing.insert({&itv, {itv.get_min_duration(), itv.get_max_duration()}});
  itv.set_run_bounds(date, date);
}

void scenario::restore_finished(time_interval& itv)
{
  if(auto it = m_finishing.find(&itv); it != m_finishing.end())
  {
    itv.set_run_bounds(it->second.first, it->second.second);
    m_finishing.erase(it);
  }
}

void scenario::record(
    time_interval& itv, scenario_execution_event::kind_t kind, ossia::time_value into)
{
  update_requests(itv, kind, into);
  tell(itv, kind, into);
}

void scenario::update_requests(
    time_interval& itv, scenario_execution_event::kind_t kind, ossia::time_value into)
{
  // What follows an interval that reached its end is started at that point,
  // once the tick's cascade is over.
  if(kind == scenario_execution_event::ended)
  {
    for(auto it = m_itv_to_start.begin(); it != m_itv_to_start.end();)
    {
      if(it->after == &itv)
      {
        m_follows.emplace_back(*it, into);
        it = m_itv_to_start.erase(it);
      }
      else
        ++it;
    }
  }
  // Stopped before its end (by hand, a group, a seek or a wrap): what waited
  // for that end does not come.
  else if(kind == scenario_execution_event::stopped)
  {
    m_itv_to_start.erase(
        std::remove_if(
            m_itv_to_start.begin(), m_itv_to_start.end(),
            [&](const quantized_interval& q) { return q.after == &itv; }),
        m_itv_to_start.end());
  }
  // A stop is asked of the run that plays: it goes with a run that is cut,
  // and does not reach a run the interval's sync or a seek starts. A run that
  // reached its end keeps it, for the loop that may carry it on.
  if(kind == scenario_execution_event::stopped
     || kind == scenario_execution_event::started)
  {
    m_itv_to_stop.erase(
        std::remove_if(
            m_itv_to_stop.begin(), m_itv_to_stop.end(),
            [&](const quantized_interval& q) { return q.interval == &itv; }),
        m_itv_to_stop.end());
  }
}

void scenario::tell(
    time_interval& itv, scenario_execution_event::kind_t kind, ossia::time_value into)
{
  if(!m_record_events && !on_interval_event)
    return;
  const scenario_execution_event e{&itv, kind, into, itv.runs(), ++m_event_seq, m_event_tick};
  if(m_record_events)
    m_events.push_back(e);
  if(on_interval_event)
    on_interval_event(e);
}

bool scenario::exclusive(bool excl) const noexcept
{
  return m_exclusive;
}

void scenario::mute_impl(bool m)
{
  for(auto& itv : get_time_intervals())
  {
    itv->mute_from_parent(m);
  }
  for(auto& s : get_time_syncs())
  {
    s->mute(m);
  }
}

// The last request about an interval wins: a start replaces a pending stop
// and the other way round.
bool scenario::request_start_interval(
    time_interval& itv, double ratio, ossia::time_value from, time_interval* legato)
{
  if(!owns(itv))
    return false;
  cancel_interval_requests(itv);
  replace_group_starts(itv);
  if(legato && !owns(*legato))
    legato = nullptr;
  m_itv_to_start.emplace_back(
      quantized_interval{&itv, ratio, from, ossia::Infinite, {}, legato});
  return true;
}

void scenario::replace_group_starts(const time_interval& itv)
{
  if(m_mode != scenario_execution_mode::exclusive_groups || itv.exclusive_group < 0)
    return;
  m_itv_to_start.erase(
      std::remove_if(
          m_itv_to_start.begin(), m_itv_to_start.end(),
          [&](const quantized_interval& q) {
            return !q.after && q.date.infinite()
                   && q.interval->exclusive_group == itv.exclusive_group;
          }),
      m_itv_to_start.end());
}

bool scenario::request_stop_interval(
    time_interval& itv, double ratio, interval_stop_mode mode)
{
  if(!owns(itv))
    return false;
  const bool fading = replace_stop(itv);
  m_itv_to_stop.emplace_back(quantized_interval{&itv, ratio, {}, ossia::Infinite, mode});
  m_itv_to_stop.back().fading_out = fading;
  return true;
}

bool scenario::request_start_interval_at(
    time_interval& itv, ossia::time_value date, ossia::time_value from,
    time_interval* legato)
{
  if(!owns(itv))
    return false;
  cancel_interval_requests(itv);
  if(legato && !owns(*legato))
    legato = nullptr;
  m_itv_to_start.emplace_back(quantized_interval{&itv, 0., from, date, {}, legato});
  return true;
}

bool scenario::request_start_interval_after(
    time_interval& itv, time_interval& after, ossia::time_value from)
{
  if(!owns(itv) || !owns(after))
    return false;
  cancel_interval_requests(itv);
  quantized_interval q{&itv, 0., from};
  q.after = &after;
  m_itv_to_start.push_back(q);
  return true;
}

bool scenario::request_stop_interval_at(
    time_interval& itv, ossia::time_value date, interval_stop_mode mode)
{
  if(!owns(itv))
    return false;
  const bool fading = replace_stop(itv);
  m_itv_to_stop.emplace_back(quantized_interval{&itv, 0., {}, date, mode});
  m_itv_to_stop.back().fading_out = fading;
  return true;
}

void scenario::set_request_fade(time_interval& itv, ossia::time_value fade)
{
  for(auto& q : m_itv_to_start)
    if(q.interval == &itv)
      q.fade = fade;
  for(auto& q : m_itv_to_stop)
    if(q.interval == &itv)
      q.fade = fade;
}

void scenario::abandon(const quantized_interval& stop) noexcept
{
  if(stop.fading_out && stop.interval)
    if(auto n = static_cast<ossia::nodes::interval*>(stop.interval->node.get()))
      n->clear_fade();
}

void scenario::abandon_later(const quantized_interval& stop)
{
  if(stop.fading_out && stop.interval)
    m_abandoned_fades.push_back(stop.interval);
}

void scenario::clear_abandoned_fades() noexcept
{
  for(auto itv : m_abandoned_fades)
    if(auto n = static_cast<ossia::nodes::interval*>(itv->node.get()))
      n->clear_fade();
  m_abandoned_fades.clear();
}

bool scenario::replace_stop(time_interval& itv)
{
  auto is = [&](const quantized_interval& q) { return q.interval == &itv; };
  const bool fading = ossia::any_of(
      m_itv_to_stop, [&](const quantized_interval& q) { return is(q) && q.fading_out; });
  m_itv_to_start.erase(
      std::remove_if(m_itv_to_start.begin(), m_itv_to_start.end(), is),
      m_itv_to_start.end());
  m_itv_to_stop.erase(
      std::remove_if(m_itv_to_stop.begin(), m_itv_to_stop.end(), is),
      m_itv_to_stop.end());
  return fading;
}

bool scenario::fading_out(const time_interval& itv) const noexcept
{
  return ossia::any_of(m_itv_to_stop, [&](const quantized_interval& q) {
    return q.interval == &itv && q.fading_out;
  });
}

void scenario::cancel_requests()
{
  for(const auto& q : m_itv_to_stop)
    abandon_later(q);
  m_itv_to_start.clear();
  m_itv_to_stop.clear();
}

void scenario::cancel_interval_requests(time_interval& itv)
{
  auto is = [&](const quantized_interval& q) { return q.interval == &itv; };
  for(const auto& q : m_itv_to_stop)
    if(is(q))
      abandon_later(q);
  m_itv_to_start.erase(
      std::remove_if(m_itv_to_start.begin(), m_itv_to_start.end(), is),
      m_itv_to_start.end());
  m_itv_to_stop.erase(
      std::remove_if(m_itv_to_stop.begin(), m_itv_to_stop.end(), is),
      m_itv_to_stop.end());
}

bool scenario::owns(const time_interval& itv) const noexcept
{
  return ossia::any_of(
      m_intervals, [&](const std::shared_ptr<time_interval>& p) { return p.get() == &itv; });
}

bool scenario::start_pending(const time_interval& itv) const noexcept
{
  return ossia::any_of(
      m_itv_to_start, [&](const quantized_interval& q) { return q.interval == &itv; });
}

bool scenario::stop_pending(const time_interval& itv) const noexcept
{
  return ossia::any_of(
      m_itv_to_stop, [&](const quantized_interval& q) { return q.interval == &itv; });
}

void scenario::reset_all_components_except(ossia::time_sync& n, ossia::time_value into)
{
  // For all nodes not in the component of n:
  // If:
  // - It is executing
  // - It has a previous interval executing
  // - It has a next interval executing
  // Then:
  // reset_component(n)

  auto& nodes_to_process = m_other_syncs;
  nodes_to_process.clear();
  // 1. Compute the set of nodes to process
  {
    const auto& cache = component_of(n);
    for(auto& node : m_nodes)
      if(!cache.contains(node.get()))
        nodes_to_process.insert(node.get());

    // Now nodes_to_process contains all the nodes that are not in the component of n
  }

  // 2. Apply the algorithm mentioned above:
  for(auto& n : nodes_to_process)
  {
    if(n->is_being_triggered())
      goto disable_component;

    for(auto& ev : n->get_time_events())
    {
      for(auto& cst : ev->previous_time_intervals())
      {
        if(cst->running())
        {
          goto disable_component;
        }
      }
      for(auto& cst : ev->next_time_intervals())
      {
        if(cst->running())
        {
          goto disable_component;
        }
      }
    }

    continue;

  disable_component:
    reset_component(*n, into);
  }
}

const sync_set& scenario::component_of(ossia::time_sync& n)
{
  auto& stack = m_component_visit_stack;
  auto& cache = m_component_visit_cache;

  stack.clear();
  cache.clear();

  cache.insert(&n);
  stack.push_back(&n);

  while(!stack.empty())
  {
    auto n = stack.back();
    stack.pop_back();

    for(auto& ev : n->get_time_events())
    {
      for(auto& cst : ev->previous_time_intervals())
      {
        auto& pn = cst->get_start_event().get_time_sync();
        if(cache.find(&pn) == cache.end())
        {
          cache.insert(&pn);
          stack.push_back(&pn);
        }
      }

      for(auto& cst : ev->next_time_intervals())
      {
        auto& pn = cst->get_end_event().get_time_sync();
        if(cache.find(&pn) == cache.end())
        {
          cache.insert(&pn);
          stack.push_back(&pn);
        }
      }
    }
  }
  return cache;
}

void scenario::stop_group_members(time_interval& itv, ossia::time_value into)
{
  auto& own = itv.get_start_event().get_time_sync();
  // Collected first: stopping them changes the running set.
  auto& members = m_group_members;
  members.clear();
  for(auto running : m_runningIntervals)
    if(running != &itv && running->exclusive_group == itv.exclusive_group)
      members.push_back(running);

  for(auto other : members)
  {
    if(!other->running() && !m_runningIntervals.contains(other))
      continue;
    auto& start = other->get_start_event().get_time_sync();
    const auto& component = component_of(start);
    bool alone = !component.contains(&own);
    if(alone)
    {
      // Not only the running set: one launched earlier in this tick joins
      // it once the tick is played.
      for(auto sync : component)
        for(auto& ev : sync->get_time_events())
          for(auto& cst : ev->next_time_intervals())
            if(cst.get() != other && cst->running())
              alone = false;
    }
    if(alone)
      reset_component(start, into);
    else
      stop_interval(*other, into);
  }
}

void scenario::reset_component(ossia::time_sync& n, ossia::time_value into)
{
  auto& stack = m_component_visit_stack;
  auto& cache = m_component_visit_cache;

  stack.clear();
  cache.clear();

  cache.insert(&n);
  stack.push_back(&n);

  while(!stack.empty())
  {
    auto n = stack.back();
    stack.pop_back();

    // Disable the node
    n->reset();
    for(auto& ev : n->get_time_events())
    {
      for(auto& cst : ev->previous_time_intervals())
      {
        stop_interval(*cst, into);

        auto& pn = cst->get_start_event().get_time_sync();
        if(cache.find(&pn) == cache.end())
        {
          cache.insert(&pn);
          stack.push_back(&pn);
        }
      }

      for(auto& cst : ev->next_time_intervals())
      {
        stop_interval(*cst, into);

        auto& pn = cst->get_end_event().get_time_sync();
        if(cache.find(&pn) == cache.end())
        {
          cache.insert(&pn);
          stack.push_back(&pn);
        }
      }
    }
  }
}
/*
void scenario_graph::add_vertice(scenario_graph_vertex timeSync)
{
  vertices[timeSync] = boost::add_vertex(timeSync, graph);
  recompute_maps();
  dirty = true;
}

void scenario_graph::add_edge(scenario_graph_edge itv)
{
  edges[itv] = boost::add_edge(
                   vertices[&itv->get_start_event().get_time_sync()],
                   vertices[&itv->get_end_event().get_time_sync()], itv, graph)
                   .first;
  recompute_maps();
  dirty = true;
}

void scenario_graph::remove_vertice(scenario_graph_vertex timeSync)
{
  auto it = vertices.find(timeSync);
  if(it != vertices.end())
  {
    boost::clear_vertex(it->second, graph);
    remove_vertex(it->second, graph);
    recompute_maps();
    dirty = true;
  }
}

void scenario_graph::remove_edge(scenario_graph_edge itv)
{
  auto it = edges.find(itv);
  if(it != edges.end())
  {
    boost::remove_edge(it->second, graph);
    recompute_maps();
    dirty = true;
  }
}

void scenario_graph::recompute_maps()
{
  vertices.clear();
  edges.clear();
  {
    auto [vbegin, vend] = boost::vertices(graph);
    for(auto it = vbegin; it != vend; ++it)
    {
      auto k = *it;
      auto n = graph[k];
      assert(n);

      vertices.insert({n, k});
    }
  }
  {
    auto [ebegin, eend] = boost::edges(graph);
    for(auto it = ebegin; it != eend; ++it)
    {
      auto k = *it;
      auto n = graph[k];
      assert(n);

      edges.insert({n, k});
    }
  }
}
*/
}
