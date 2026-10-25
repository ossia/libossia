// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/flat_map.hpp>
#include <ossia/detail/flat_set.hpp>
#include <ossia/detail/hash_map.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/editor/exceptions.hpp>
#include <ossia/editor/scenario/detail/continuity.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include <algorithm>
#include <cmath>

#include <boost/graph/breadth_first_search.hpp>
#include <boost/graph/connected_components.hpp>
#include <boost/graph/labeled_graph.hpp>
#include <boost/graph/topological_sort.hpp>

namespace
{
//! A stable sort that does not allocate, for the few elements a tick sorts
//! (std::stable_sort takes a buffer from the heap)
template <typename It, typename Less>
void insertion_sort(It begin, It end, Less less)
{
  for(It i = begin; i != end; ++i)
    for(It j = i; j != begin && less(*j, *(j - 1)); --j)
      std::iter_swap(j, j - 1);
}
}

namespace ossia
{
small_sync_vec scenario::get_roots() const noexcept
{
  small_sync_vec res;
  res.reserve(4);

  for(auto& tn : get_time_syncs())
  {
    if(tn->is_start())
    {
      res.push_back(tn.get());
    }
  }

  return res;
}

void scenario::make_happen(
    time_event& event, interval_set& started, interval_set& stopped,
    ossia::time_value tick_offset, const ossia::token_request& tok)
{
  event.m_status = time_event::status::HAPPENED;

  const auto into = tick_offset - tok.offset;
  // stop previous TimeIntervals
  bool through_graphal = false;
  for(const std::shared_ptr<ossia::time_interval>& timeInterval :
      event.previous_time_intervals())
  {
    // A graphal interval of no length never runs: it was gone through when
    // its start happened.
    if(timeInterval->graphal
       && (timeInterval->running()
           || (uint8_t(timeInterval->get_start_event().get_status())
               & ~uint8_t(time_event::status::FINISHED))
                  == uint8_t(time_event::status::HAPPENED)))
      through_graphal = true;
    if(timeInterval->running())
    {
      record(*timeInterval, scenario_execution_event::ended, into);
      if(fading_out(*timeInterval))
        static_cast<ossia::nodes::interval*>(timeInterval->node.get())
            ->fade_run_ended(timeInterval->get_date());
    }
    timeInterval->stop();
    mark_end_discontinuous{}(*timeInterval);
    stopped.erase(timeInterval.get());
    restore_finished(*timeInterval);
  }

  event.tick(0_tv, tick_offset, tok.speed);

  // setup next TimeIntervals
  for(const std::shared_ptr<ossia::time_interval>& timeInterval :
      event.next_time_intervals())
  {
    // Stopped at this very point, between two of its loops: it stays stopped.
    if(through_graphal && stopped_between_loops(*timeInterval, into))
      continue;
    // Launched by hand and playing: the end of the one before it ends nothing
    // of it, once. Forgotten here whatever it does: once it has stopped, the
    // next end starts it as any other. A loop starts again what it goes back
    // to.
    if(!through_graphal && m_launched.erase(timeInterval.get()) > 0
       && timeInterval->running())
      continue;
    timeInterval->set_parent_speed(tok.speed);
    // A loop carries the run on: so does the fade out of a stop asked of it.
    auto itv_node = static_cast<ossia::nodes::interval*>(timeInterval->node.get());
    if(through_graphal && fading_out(*timeInterval))
    {
      const auto fade = itv_node->fade();
      timeInterval->start();
      itv_node->restore_fade(fade);
    }
    else
    {
      timeInterval->start();
    }
    mark_start_discontinuous{}(*timeInterval);
    record(
        *timeInterval,
        through_graphal ? scenario_execution_event::looped
                        : scenario_execution_event::started,
        into);
    if(m_mode == scenario_execution_mode::exclusive_groups
       && timeInterval->exclusive_group >= 0)
      m_cascade_group_starts.emplace_back(timeInterval.get(), into);

    started.insert(timeInterval.get());
  }

  if(event.m_callback)
    (event.m_callback)(event.m_status);

  reinterpret_cast<uint8_t&>(event.m_status) |= uint8_t(time_event::status::FINISHED);
}

void scenario::make_dispose(time_event& event, interval_set& stopped)
{
  if(event.m_status == time_event::status::HAPPENED)
  {
    ossia_do_throw(
        execution_error,
        "time_event::dispose: "
        "HAPPENED event cannot be disposed");
    return;
  }

  event.m_status = time_event::status::DISPOSED;

  // stop previous TimeIntervals
  for(auto& timeInterval : event.previous_time_intervals())
  {
    if(timeInterval->running())
      record(*timeInterval, scenario_execution_event::stopped);
    timeInterval->stop();
    mark_end_discontinuous{}(*timeInterval);
    stopped.erase(timeInterval.get());
    restore_finished(*timeInterval);
  }

  // dispose next TimeIntervals end event if everything is disposed before
  for(auto& nextTimeInterval : event.next_time_intervals())
  {
    bool dispose = true;

    for(auto& previousTimeInterval :
        nextTimeInterval->get_end_event().previous_time_intervals())
    {
      if(previousTimeInterval->get_start_event().get_status()
         != time_event::status::DISPOSED)
      {
        dispose = false;
        break;
      }
    }

    if(dispose && !nextTimeInterval->graphal)
      make_dispose(nextTimeInterval->get_end_event(), stopped);
  }

  if(event.m_callback)
    (event.m_callback)(event.m_status);

  reinterpret_cast<uint8_t&>(event.m_status) |= uint8_t(time_event::status::FINISHED);
}
enum progress_mode
{
  PROGRESS_MIN,
  PROGRESS_MAX
};

static const constexpr progress_mode mode{PROGRESS_MAX};

bool scenario::fires_by_itself(time_sync& sync) noexcept
{
  return !sync.m_expression || is_expression_true(*sync.m_expression);
}

void scenario::run_interval(
    ossia::time_interval& interval, const ossia::token_request& tk,
    const time_value& tick_ms, ossia::time_value tick, ossia::time_value offset,
    int32_t start_sample, int32_t end_sample, ossia::time_value rest)
{
  const auto& cst_old_date = interval.get_date();
  const ossia::time_value date_before = interval.get_date();
  auto cst_max_dur = interval.get_max_duration();
  const auto end_node = &interval.get_end_event().get_time_sync();

  auto it = m_itv_end_map.find(&interval);
  if(it != m_itv_end_map.end() && it->second < cst_max_dur)
  {
    cst_max_dur = it->second;
  }

  // The only interval into a sync with no trigger or condition ends at its
  // min, where the sync fires: cut there as at a max, so that what follows
  // does not play along with the rest of its tick. With several such
  // intervals, what follows starts at the next tick.
  if(!interval.graphal && fires_by_itself(*end_node)
     && interval.get_min_duration() < cst_max_dur)
  {
    std::size_t before = 0;
    for(const auto& ev : end_node->get_time_events())
      before += ev->previous_time_intervals().size();
    if(before == 1)
      cst_max_dur = interval.get_min_duration();
  }

  interval.set_parent_speed(tk.speed);

  // [start_sample; end_sample[ is the window of the audio buffer this
  // dispatch stands for. When the interval ends inside it, the cut is decided
  // here, in samples: the interval takes the samples up to the cut and the
  // overtick hands the rest to whatever the sync starts. Deciding the cut in
  // model time and dividing back by the speed - what used to happen - loses
  // the sub-flick remainders and leaves buffer tails written by nobody.
  const bool has_span = start_sample >= 0 && end_sample >= start_sample;
  const int32_t window = has_span ? end_sample - start_sample : -1;
  const auto cut_at = [&](double parent_time) -> int32_t {
    if(!has_span)
      return -1;
    if(tick.impl <= 0 || parent_time <= 0.)
      return start_sample;
    if(parent_time >= double(tick.impl))
      return end_sample;
    const auto c
        = start_sample
          + int32_t(std::llround(window * (parent_time / double(tick.impl))));
    return c < start_sample ? start_sample : (c > end_sample ? end_sample : c);
  };

  // Where in this tick a graphal interval passed its min (at once if it
  // already had): its end sync can fire from there, the point being known to
  // the sample. With several intervals before a sync, the latest point
  // counts. A sync fired by a trigger or a condition, which come from outside
  // on buffer boundaries, starts what follows at the next buffer; one with
  // neither is cut at the min of its interval, below.
  const auto record_ready = [&](ossia::time_value old_date) {
    if(!interval.graphal)
      return;
    const auto& min = interval.get_min_duration();
    if(interval.get_date() < min)
      return;
    const double s = interval.local_time_factor(tk);
    if(s <= 0.)
      return;
    const auto to_min
        = old_date >= min ? int64_t(0) : int64_t((min - old_date).impl / s);
    const auto remaining = ossia::time_value{tick.impl - to_min};
    if(remaining <= 0_tv)
      return;
    const overtick ot{
        remaining, remaining, offset + ossia::time_value{to_min},
        cut_at(double(to_min))};
    auto it = m_ready_overticks.find(end_node);
    if(it == m_ready_overticks.end())
      m_ready_overticks.insert({end_node, ot});
    else if(remaining < it->second.max)
      it->second = ot;
  };

  // Tick without going over the max
  // so that the state is not 1.01*automation for instance.
  if(!cst_max_dur.infinite())
  {
    if(auto s = interval.local_time_factor(tk); BOOST_LIKELY(s >= 0.))
    {
      auto max_tick = time_value{cst_max_dur - cst_old_date};
      double diff = interval.advance_for(tick, tk) - max_tick.impl;
      if(diff <= 0.)
      {
        if(tick != 0_tv)
          interval.tick_offset(tick, offset, tk, start_sample, window);
        record_ready(date_before);
      }
      else
      {
        // diff and max_tick are in the interval's frame, the cascade in ours.
        const double sf = (s > 0.) ? s : 1.;
        const int32_t cut = cut_at(max_tick.impl / sf);

        if(max_tick != 0_tv)
        {
          interval.tick_offset_speed_precomputed(
              max_tick, offset, tk, start_sample, has_span ? cut - start_sample : -1);
        }
        else if(cst_max_dur == 0_tv)
        {
          interval.tick_offset_speed_precomputed(
              max_tick, offset, tk, start_sample, has_span ? cut - start_sample : -1);
        }

        // What follows gets what this dispatch did not use, and what the
        // tick still holds after it.
        const auto ot = ossia::time_value{int64_t(diff / sf)} + rest;
        const auto next_offset = offset + ossia::time_value{int64_t(max_tick.impl / sf)};

        const auto node_it = m_overticks.lower_bound(end_node);
        if(node_it != m_overticks.end() && (end_node == node_it->first))
        {
          auto& cur = const_cast<overtick&>(node_it->second);

          if(ot < cur.min)
            cur.min = ot;
          if(ot > cur.max)
          {
            cur.max = ot;
            cur.offset = next_offset;
            cur.start_sample = cut;
          }
        }
        else
        {
          m_overticks.insert(node_it, {end_node, overtick{ot, ot, next_offset, cut}});
        }
      }
    }
    else
    {
      // s < 0: interval has negative own speed (playing backwards locally)
      auto backward_disp = -interval.advance_for(tick, tk);
      if(backward_disp <= cst_old_date.impl)
      {
        if(tick != 0_tv)
          interval.tick_offset(tick, offset, tk, start_sample, window);
      }
      else
      {
        // Clamp at zero: only the samples that map to t >= 0 are covered.
        if(cst_old_date != 0_tv)
        {
          const int32_t cut = cut_at(cst_old_date.impl / ((-s > 0.) ? -s : 1.));
          interval.tick_offset_speed_precomputed(
              ossia::time_value{-cst_old_date.impl}, offset, tk, start_sample,
              has_span ? cut - start_sample : -1);
        }
      }
    }
  }
  else
  {
    interval.tick_offset(tick, offset, tk, start_sample, window);
    record_ready(date_before);
  }
  if(interval.get_date() >= interval.get_min_duration())
  {
    m_endNodes.insert(end_node);

    // Graph intervals always enable what's after them by definition
    if(interval.graphal)
    {
      for(const std::shared_ptr<ossia::time_event>& ev : end_node->get_time_events())
      {
        ev->set_status(ossia::time_event::status::PENDING);
      }
    }
  }
}

void scenario::stop_interval(time_interval& itv, ossia::time_value into)
{
  if(itv.running())
  {
    record(itv, scenario_execution_event::stopped, into);
    mark_end_discontinuous{}(itv);
  }
  itv.stop();
  restore_finished(itv);

  m_runningIntervals.erase(&itv);
  m_itv_end_map.erase(&itv);
}

void scenario::state_impl(const ossia::token_request& tk)
{
#if defined(OSSIA_SCENARIO_DATAFLOW)
  node->request(tk);
#endif
  clear_abandoned_fades();
  if(m_record_events)
  {
    ++m_event_tick;
    if(m_retain_ticks > 0)
      std::erase_if(m_events, [this](const scenario_execution_event& e) {
        return e.tick + m_retain_ticks <= m_event_tick;
      });
  }
  // ossia::logger().info("scenario::state starts");
  // if (date != m_lastDate)
  {
    auto prev_last_date = m_last_date;
    m_last_date = tk.date;

    // Duration of this tick.
    time_value tick_ms
        = (prev_last_date == Infinite) ? tk.date : (tk.date - prev_last_date);
    // Where the tick that runs starts: points `into` it are counted from
    // there. It is tk.prev_date unless the scenario was not where tk starts.
    const time_value tick_start = tk.date - tick_ms;

    // Backward playback: simplified path with no interactivity
    if(tick_ms < 0_tv)
    {
      state_impl_backward(tk, time_value{-tick_ms.impl});

      // Clamp so that going below time=0 doesn't cause a time jump
      // when switching back to forward
      if(m_last_date < 0_tv)
        m_last_date = 0_tv;
      return;
    }

    m_overticks.clear();
    m_ready_overticks.clear();
    m_ready_cascaded.clear();
    m_endNodes.clear();
    m_retry_syncs.clear();
    m_stopped_between_loops.clear();

    m_retry_syncs.reserve(8);
    m_endNodes.reserve(m_nodes.size());
    m_overticks.reserve(m_nodes.size());

    for(auto it = m_runningIntervals.begin(); it != m_runningIntervals.end();)
    {
      if((*it)->get_end_event().get_status() == time_event::status::HAPPENED)
        it = m_runningIntervals.erase(it);
      else
        ++it;
    }
    // First we should find, for each running interval, the actual maximum
    // tick length
    // that they can be ticked. If it is < tick_us, then they won't execute.

    // Three categories of intervals:
    // * the ones currently we're starting from
    // * intermediary ones (e.g. fitting entirely in one tick) : we take their
    // state at 0.5
    // * the ones we're finishing in : we take their state where we finish

    m_pendingEvents.clear();
    m_maxReachedEvents.clear();

    // The window of the audio buffer this tick stands for, when known.
    int32_t span_begin = -1, span_end = -1;
    if(tk.start_sample >= 0 && tk.length_sample >= 0)
    {
      span_begin = tk.start_sample;
      span_end = tk.start_sample + tk.length_sample;
    }
    // Where in the buffer a point `into` the tick falls. The first tick of a
    // scenario that starts past its beginning runs from 0 while its buffer
    // only stands for [tk.prev_date; tk.date[: what comes before is at the
    // start of the buffer.
    const time_value buffer_start = tk.prev_date > tick_start ? tk.prev_date - tick_start : 0_tv;
    const time_value buffer_length = tick_ms - buffer_start;
    const auto in_buffer = [&](ossia::time_value into) -> ossia::time_value {
      return into > buffer_start ? into - buffer_start : 0_tv;
    };
    // The sample at which a point `into` the tick falls.
    const auto sample_at = [&](ossia::time_value into) -> int32_t {
      if(span_begin < 0)
        return -1;
      const auto at = in_buffer(into);
      if(buffer_length.impl <= 0 || at.impl <= 0)
        return span_begin;
      if(at >= buffer_length)
        return span_end;
      return span_begin
             + int32_t(std::llround(
                 (span_end - span_begin)
                 * (double(at.impl) / double(buffer_length.impl))));
    };
    // Intervals launched inside the tick, run from their launch point once the
    // others have been run.
    struct late_start
    {
      time_interval* interval{};
      ossia::time_value into{};
    };
    ossia::small_vector<late_start, 2> late_starts;

    // An interval stopped at a point inside the tick plays up to that point:
    // from the start of the tick, or from where it was launched in it. Once
    // every running interval has played the whole tick, there is nothing left
    // to play up to a stop.
    // Returns whether the interval reached its end before that point: its
    // end sync then has the rest of the tick from there.
    bool tick_played = false;
    const auto play_until = [&](time_interval& itv, ossia::time_value into) -> bool {
      if(tick_played)
        return false;
      const auto rest = tick_ms > into ? tick_ms - into : 0_tv;
      if(m_runningIntervals.contains(&itv))
      {
        if(into > 0_tv)
          run_interval(
              itv, tk, tick_ms, into, tk.offset, span_begin, sample_at(into), rest);
      }
      else if(auto l = ossia::find_if(
                  late_starts, [&](const late_start& l) { return l.interval == &itv; });
              l != late_starts.end())
      {
        const auto from = l->into;
        late_starts.erase(l);
        if(into > from)
          run_interval(
              itv, tk, tick_ms, into - from, tk.offset + in_buffer(from),
              sample_at(from), sample_at(into), rest);
      }
      else
      {
        return false;
      }
      const auto& max = itv.get_max_duration();
      return into > 0_tv && !max.infinite() && max > 0_tv && itv.get_date() >= max
             && m_overticks.contains(&itv.get_end_event().get_time_sync());
    };
    // The running intervals of the syncs in `component`, or outside of it,
    // with those launched earlier in this tick.
    const auto running_in = [&](const sync_set& component, bool inside) {
      ossia::small_vector<time_interval*, 4> res;
      for(auto running : m_runningIntervals)
        if(component.contains(&running->get_start_event().get_time_sync()) == inside)
          res.push_back(running);
      for(const auto& l : late_starts)
        if(component.contains(&l.interval->get_start_event().get_time_sync()) == inside)
          res.push_back(l.interval);
      return res;
    };

    // When in this tick a request falls: a date of the scenario, else the next
    // point of its musical grid (the start of the tick for a ratio of 0).
    const auto when = [&](const quantized_interval& q) -> std::optional<time_value> {
      if(!q.date.infinite())
      {
        if(q.date >= tk.date)
          return std::nullopt;
        return q.date > tick_start ? q.date - tick_start : 0_tv;
      }
      if(auto date = tk.get_quantification_date(q.quantization_ratio))
        return *date - tick_start;
      return std::nullopt;
    };

    // In exclusive groups, what starts `itv` stops the other running members
    // of its group, at the same point.
    const auto stop_group_of = [&](time_interval& itv, ossia::time_value into) {
      if(m_mode != scenario_execution_mode::exclusive_groups || itv.exclusive_group < 0)
        return;
      for(auto running : m_runningIntervals)
        if(running != &itv && running->exclusive_group == itv.exclusive_group)
          play_until(*running, into);
      // Members launched earlier in this tick play up to here.
      ossia::small_vector<time_interval*, 2> late;
      for(const auto& l : late_starts)
        if(l.interval != &itv && l.interval->exclusive_group == itv.exclusive_group)
          late.push_back(l.interval);
      for(auto other : late)
      {
        play_until(*other, into);
        stop_interval(*other, into);
      }
      stop_group_members(itv, into);
    };
    // The intervals a sync starts when it fires.
    const auto next_of = [](time_sync& sync) {
      ossia::small_vector<time_interval*, 4> res;
      for(auto& ev : sync.get_time_events())
        for(auto& itv : ev->next_time_intervals())
          res.push_back(itv.get());
      return res;
    };

    for(auto& n : m_rootNodes)
    {
      if(!n->is_observing_expression())
      {
        n->observe_expression(true, [n](bool b) {
          if(b)
          {
            n->start_trigger_request();
          }
        });
      }

      // Manual request (user clicked on the trigger)
      if(!n->trigger_request)
        continue;
      // Already waiting: the request is for it, even after a reset of its
      // component (by an exclusive group) put it back to not evaluating.
      // One a launch started (its events happened) is handled as any other
      // root below: started again, or stopped while it plays.
      if(m_waitingNodes.find(n) != m_waitingNodes.end()
         && ossia::none_of(n->get_time_events(), [](const auto& e) {
              return (uint8_t(e->get_status())
                      & ~uint8_t(ossia::time_event::status::FINISHED))
                     == uint8_t(ossia::time_event::status::HAPPENED);
            }))
      {
        n->m_evaluating = true;
        continue;
      }

      const auto playing = running_in(component_of(*n), true);
      if(playing.empty())
      {
        // Nothing of it plays: the request starts it.
        reset_component(*n);
        n->m_evaluating = true;
        m_waitingNodes.insert(n);
        continue;
      }

      // It plays: the request stops it and puts the sync back to waiting.
      // With auto-trigger the request then fires it again. Without, the
      // sync's expression decides: one that holds restarts it, while a
      // request made by hand has only stopped it. A quantized sync does so
      // at its next grid point, the request waits until the tick that holds
      // it.
      ossia::time_value into{};
      if(n->has_sync_rate())
      {
        const auto date = tk.get_quantification_date(n->get_sync_rate());
        if(!date)
          continue;
        into = *date - tick_start;
        for(auto itv : playing)
          play_until(*itv, into);
      }
      reset_component(*n, into);
      if(n->is_autotrigger())
        n->m_evaluating = true;
      m_waitingNodes.insert(n);
    }

    for(auto it = m_waitingNodes.begin(); it != m_waitingNodes.end();)
    {
      auto n = *it;
      // What the sync starts: run from its date in this tick, or from the
      // start of the tick when it fires at once.
      auto& started = m_started;
      started.clear();
      sync_status res = process_this(
          *n, m_pendingEvents, m_maxReachedEvents, started, m_runningIntervals,
          tk.offset, tk);

      ossia::time_value into{};
      if(res == sync_status::RETRY && n->has_trigger_date())
      {
        // A quantized sync whose grid point is in this tick fires there.
        into = n->get_trigger_date() - tick_start;
        if(into >= 0_tv && into < tick_ms)
        {
          if(m_exclusive)
            for(auto other : running_in(component_of(*n), false))
              play_until(*other, into);
          for(auto itv : next_of(*n))
            stop_group_of(*itv, into);
          m_pendingEvents.clear();
          res = process_this(
              *n, m_pendingEvents, m_maxReachedEvents, started, m_runningIntervals,
              tk.offset + in_buffer(into), tk);
        }
      }

      if(res == sync_status::DONE && into <= 0_tv)
        for(auto itv : started)
          stop_group_of(*itv, 0_tv);
      for(auto itv : started)
      {
        if(res == sync_status::DONE && into > 0_tv)
          late_starts.push_back({itv, into});
        else
          m_runningIntervals.insert(itv);
      }

      switch(res)
      {
        case sync_status::NOT_READY:
          ++it;
          break;
        case sync_status::RETRY:
          ++it;
          break;
        case sync_status::DONE:
          it = m_waitingNodes.erase(it);
          break;
      }
      m_pendingEvents.clear();
    }

    m_pendingEvents.clear();

    // Starts a requested interval at `into` in this tick.
    const auto launch = [&](const quantized_interval& q, ossia::time_value into) {
      auto* itv = q.interval;
      auto from = q.from;
      // Where the legato source is at the launch point, in this tick.
      if(auto src = q.legato; src && src->running())
      {
        const auto nominal = itv->get_nominal_duration().impl;
        const double s = std::max(src->local_time_factor(tk), 0.);
        const auto at = src->get_date().impl + int64_t(into.impl * s);
        if(nominal > 0)
          from = time_value{at % nominal};
      }

      // Starting an interval of an exclusive scenario stops the other
      // components, at the same point.
      if(m_exclusive)
      {
        auto& start_sync = itv->get_start_event().get_time_sync();
        for(auto other : running_in(component_of(start_sync), false))
          play_until(*other, into);
        reset_all_components_except(start_sync, into);
      }
      stop_group_of(*itv, into);

      // After an offset, an interval can be running without start() having
      // been called.
      if(itv->running() || m_runningIntervals.contains(itv))
      {
        play_until(*itv, into);
        mark_end_discontinuous{}(*itv);
        itv->stop();
        record(*itv, scenario_execution_event::stopped, into);
        m_runningIntervals.erase(itv);
        m_itv_end_map.erase(itv);
      }
      restore_finished(*itv);
      // Starting at or past the nominal end would make start() stop the
      // interval at once.
      auto start_from = from;
      const auto& nominal = itv->get_nominal_duration();
      if(start_from.impl < 0)
        start_from.impl = 0;
      else if(start_from >= nominal && nominal.impl > 0)
        start_from.impl = nominal.impl - 1;
      itv->set_offset(start_from);
      itv->set_parent_speed(tk.speed);
      itv->start();
      // start() puts the processes at their beginning.
      if(start_from.impl > 0)
        itv->transport(start_from);
      // start() cleared any fade of an earlier run.
      if(auto n = static_cast<ossia::nodes::interval*>(itv->node.get()); n && q.fade > 0_tv)
      {
        const double s = std::max(itv->local_time_factor(tk), 0.);
        n->set_fade(
            start_from, start_from + time_value{int64_t(q.fade.impl * s)}, 0., 1.);
      }
      record(*itv, scenario_execution_event::started, into);
      // The members started in this tick are sorted out once it is played.
      if(m_mode == scenario_execution_mode::exclusive_groups && itv->exclusive_group >= 0)
        m_cascade_group_starts.emplace_back(itv, into);

      if(into > 0_tv)
        late_starts.push_back({itv, into});
      else
        m_runningIntervals.insert(itv);
      auto& start_ev = itv->get_start_event();
      start_ev.set_status(ossia::time_event::status::HAPPENED);
      // An event that ends intervals happens again when they reach it: the
      // interval before a launched one is not held at its end.
      if(!start_ev.previous_time_intervals().empty())
      {
        reinterpret_cast<uint8_t&>(start_ev.m_status)
            |= uint8_t(time_event::status::FINISHED);
        // and that end does not start it again
        m_launched.insert(itv);
      }
      auto& end_ev = itv->get_end_event();
      end_ev.set_status(ossia::time_event::status::NONE);
    };

    // Check intervals that have been quantized through manual interaction
    // (the little play / stop buttons). Those that wait for another one to
    // end are started from the cascade.
    // The launches that fall in this tick, in the order they fall in.
    ossia::small_vector<std::pair<quantized_interval, ossia::time_value>, 4> due;
    for(auto it = m_itv_to_start.begin(); it != m_itv_to_start.end();)
    {
      if(it->after)
      {
        ++it;
        continue;
      }
      if(auto when_into = when(*it))
      {
        due.emplace_back(*it, *when_into);
        it = m_itv_to_start.erase(it);
      }
      else
      {
        ++it;
      }
    }
    insertion_sort(due.begin(), due.end(), [](const auto& a, const auto& b) {
      return a.second < b.second;
    });
    for(const auto& [q, into] : due)
      launch(q, into);
    for(auto it = m_itv_to_stop.begin(); it != m_itv_to_stop.end();)
    {
      auto* itv = it->interval;
      const bool running = itv->running() || m_runningIntervals.contains(itv);
      std::optional<time_value> into;
      // The end of the loop, in the interval's own time.
      std::optional<time_value> loop_target;
      if(it->mode == interval_stop_mode::loop_end)
      {
        // The next end of a loop of the interval: of its looping processes, or
        // of the interval itself.
        int64_t loop = 0;
        for(auto& proc : itv->get_time_processes())
          if(proc->loops() && proc->loop_duration().impl > loop)
            loop = proc->loop_duration().impl;
        if(loop <= 0)
          loop = itv->get_nominal_duration().impl;
        const double s = itv->local_time_factor(tk);
        if(!running || loop <= 0 || s <= 0.)
          into = 0_tv;
        else
        {
          const int64_t d = itv->get_date().impl;
          const int64_t target = ((d / loop) + 1) * loop;
          const auto to_target = int64_t((target - d) / s);
          if(to_target < tick_ms.impl)
          {
            into = time_value{to_target};
            loop_target = time_value{target};
          }
        }
      }
      else
      {
        into = when(*it);
      }

      if(!into)
      {
        ++it;
        continue;
      }

      if(running && it->mode == interval_stop_mode::stop && it->fade > 0_tv)
      {
        // Fades out from that point, and stops once silent.
        const double s = std::max(itv->local_time_factor(tk), 0.);
        const auto from = itv->get_date() + time_value{int64_t(into->impl * s)};
        if(auto n = static_cast<ossia::nodes::interval*>(itv->node.get()))
        {
          // From where a fade out it replaces has brought the interval.
          const double g0
              = it->fading_out ? n->fade_gain(int64_t(into->impl * s)) : 1.;
          n->set_fade(from, from + time_value{int64_t(it->fade.impl * s)}, g0, 0.);
        }
        it->date = tick_start + *into + it->fade;
        it->quantization_ratio = 0.;
        it->fade = time_value{};
        it->fading_out = true;
        ++it;
        continue;
      }
      if(running && it->mode != interval_stop_mode::stop)
      {
        // It ends at that point: its end sync fires and what follows plays.
        const double s = std::max(itv->local_time_factor(tk), 0.);
        if(it->mode == interval_stop_mode::loop_end && loop_target)
          finish_at(*itv, *loop_target);
        else
          finish_at(*itv, itv->get_date() + time_value{int64_t(into->impl * s)});
        // One launched in this tick runs from its launch point already.
        const bool late = ossia::any_of(
            late_starts, [itv](const late_start& l) { return l.interval == itv; });
        if(!late && !m_runningIntervals.contains(itv))
          m_runningIntervals.insert(itv);
      }
      else
      {
        // Carried out: off the list before the interval stops, which drops
        // the stops asked of its run.
        const auto at = *into;
        it = m_itv_to_stop.erase(it);
        if(running)
        {
          // One that reaches its end before the stop ends there: its end
          // sync fires in this tick, and what follows plays.
          if(!play_until(*itv, at))
          {
            mark_end_discontinuous{}(*itv);
            itv->stop();
            record(*itv, scenario_execution_event::stopped, at);
            restore_finished(*itv);
            m_itv_end_map.erase(itv);
          }
        }
        else
        {
          m_stopped_between_loops.emplace_back(itv, at);
          restore_finished(*itv);
        }

        if(auto running_it = m_runningIntervals.find(itv);
           running_it != m_runningIntervals.end())
          m_runningIntervals.erase(running_it);
        late_starts.erase(
            std::remove_if(
                late_starts.begin(), late_starts.end(),
                [itv](const late_start& l) { return l.interval == itv; }),
            late_starts.end());
        continue;
      }

      it = m_itv_to_stop.erase(it);
    }

    // First check timesyncs already past their min
    // for any that may have a quantization setting

    for(time_interval* interval : m_runningIntervals)
    {
      if(interval->get_date() >= interval->get_min_duration())
      {
        const auto end_node = &interval->get_end_event().get_time_sync();
        if(end_node->has_sync_rate())
        {
          m_endNodes.insert(end_node);
          process_this_musical(
              *end_node, m_pendingEvents, m_maxReachedEvents, tk.offset, tk);
        }
      }
    }

    for(time_interval* interval : m_runningIntervals)
    {
      run_interval(*interval, tk, tick_ms, tick_ms, tk.offset, span_begin, span_end);
    }

    for(const auto& [itv, into] : late_starts)
    {
      // A later launch of an exclusive scenario may have stopped it.
      if(!itv->running())
        continue;
      run_interval(
          *itv, tk, tick_ms, tick_ms - into, tk.offset + in_buffer(into),
          sample_at(into), span_end);
      m_runningIntervals.insert(itv);
    }

    // Handle time syncs / events... if they are not finished, intervals in
    // running_interval are in cur_cst
    // else, add the next intervals

    // A sync's remaining tick is handed on once: a loop that comes back to the
    // sync within the tick brings a new, smaller remainder.
    ossia::small_vector<std::pair<time_sync*, overtick>, 4> consumed;
    // A cycle that takes no time never runs out of remaining tick: past this
    // many passes in a row that hand no sync a smaller remainder than it had,
    // the rest of the cascade waits for the next tick. A loop that takes
    // time, however short, comes back to its syncs with less each time.
    const int max_idle_passes = 16 + 4 * int(m_nodes.size());
    // Loops of a few flicks are not worth the passes they would take.
    const int max_passes = 1 << 16;
    int passes = 0;
    int idle_passes = 0;
    ossia::small_vector<std::pair<time_sync*, ossia::time_value>, 4> handed;
    do
    {
      if(++passes > max_passes || idle_passes > max_idle_passes)
        break;
      ++idle_passes;
      consumed.clear();
      for(const auto& timeEvent : m_maxReachedEvents)
      {
        time_event& ev = *timeEvent;
        auto& tn = ev.get_time_sync();
        // Propagate the remaining tick to the next intervals
        overtick* ot{};
        if(auto c = ossia::find_if(consumed, [&](const auto& p) { return p.first == &tn; });
           c != consumed.end())
        {
          ot = &c->second;
        }
        else if(auto it = m_overticks.find(&tn); it != m_overticks.end())
        {
          consumed.emplace_back(&tn, it->second);
          m_overticks.erase(it);
          ot = &consumed.back().second;

          const auto left = (mode == PROGRESS_MAX) ? ot->max : ot->min;
          if(auto h = ossia::find_if(handed, [&](const auto& p) { return p.first == &tn; });
             h == handed.end())
          {
            handed.emplace_back(&tn, left);
            idle_passes = 0;
          }
          else if(left < h->second)
          {
            h->second = left;
            idle_passes = 0;
          }
        }

        if(!ot)
        {
          continue;
        }
        else
        {
          const time_value remaining_tick = (mode == PROGRESS_MAX) ? ot->max : ot->min;

          const auto offset = tk.offset + tick_ms - remaining_tick;
          ot->offset = offset;

          // What follows the sync starts writing at the sample the cut was
          // taken at, and runs to the end of the parent's window.
          const int32_t cut = ot->start_sample;
          const int32_t cut_end = cut >= 0 ? span_end : -1;

          // It starts part of the way through the tick in the music too:
          // handed the tick's whole musical span, it would place a bar line
          // it starts on somewhere after its first sample.
          ossia::token_request from_cut = tk;
          if(tick_ms.impl > 0 && remaining_tick.impl >= 0
             && remaining_tick.impl < tick_ms.impl)
          {
            const double done
                = double(tick_ms.impl - remaining_tick.impl) / double(tick_ms.impl);
            from_cut.musical_start_position
                = tk.musical_start_position
                  + done * (tk.musical_end_position - tk.musical_start_position);
            // A sync quantized to a bar is triggered a flick before its line:
            // it is on it
            constexpr double a_flick = 1e-6;
            if(from_cut.musical_start_position + a_flick >= tk.musical_end_last_bar
               && tk.musical_end_last_bar > tk.musical_start_last_bar)
            {
              from_cut.musical_start_last_bar = tk.musical_end_last_bar;
              if(from_cut.musical_start_position < tk.musical_end_last_bar)
                from_cut.musical_start_position = tk.musical_end_last_bar;
            }
          }
          for(const auto& interval : ev.next_time_intervals())
          {
            // Not one the sync left stopped.
            if(!interval->running()
               && stopped_between_loops(*interval, tick_ms - remaining_tick))
              continue;
            run_interval(
                *interval, from_cut, tick_ms, remaining_tick, offset, cut, cut_end);
          }
        }
      }

      m_maxReachedEvents.clear();

      for(auto node : m_endNodes)
      {
        auto it = m_overticks.find(node);
        sync_status status{};
        if(it != m_overticks.end())
        {
          status = process_this(
              *node, m_pendingEvents, m_maxReachedEvents, m_runningIntervals,
              m_runningIntervals, it->second.offset, tk);
        }
        else
        {
          status = process_this(
              *node, m_pendingEvents, m_maxReachedEvents, m_runningIntervals,
              m_runningIntervals, tk.offset, tk);
        }

        switch(status)
        {
          case sync_status::DONE: {
            node->set_is_being_triggered(false);
            m_retry_syncs.erase(node);
            break;
          }
          case sync_status::NOT_READY:
            break;
          case sync_status::RETRY:
            m_retry_syncs.insert(node);
            break;
        }
      }

      m_endNodes.tree().get_sequence_ref().assign(
          m_retry_syncs.tree().get_sequence_cref().begin(),
          m_retry_syncs.tree().get_sequence_cref().end());
      m_retry_syncs.clear();

    } while(!m_maxReachedEvents.empty() || !m_endNodes.empty());

    // What follows an interval that ended in this tick, from that point.
    tick_played = true;
    for(std::size_t i = 0; i < m_follows.size(); i++)
    {
      const auto [q, into] = m_follows[i];
      if(!owns(*q.interval))
        continue;
      launch(q, into);
      if(!q.interval->running())
        continue;
      late_starts.erase(
          std::remove_if(
              late_starts.begin(), late_starts.end(),
              [&](const late_start& l) { return l.interval == q.interval; }),
          late_starts.end());
      m_runningIntervals.erase(q.interval);
      if(into < tick_ms)
        run_interval(
            *q.interval, tk, tick_ms, tick_ms - into, tk.offset + in_buffer(into),
            sample_at(into), span_end);
      m_runningIntervals.insert(q.interval);
    }
    m_follows.clear();

    // Not inside the cascade, which walks the running intervals: the members
    // of the groups it started stop here, having played this tick.
    // The one started last stops the others: once it has, they no longer run
    // and stop nothing.
    insertion_sort(
        m_cascade_group_starts.begin(), m_cascade_group_starts.end(),
        [](const auto& a, const auto& b) { return a.second > b.second; });
    for(std::size_t i = 0; i < m_cascade_group_starts.size(); i++)
    {
      auto [itv, into] = m_cascade_group_starts[i];
      if(itv->running())
        stop_group_members(*itv, into);
    }
    m_cascade_group_starts.clear();
  }

  // ossia::logger().info("scenario::state ends");
}
/*
scenario_graph::scenario_graph(scenario& sc)
    : scenar{sc}
{
  graph.m_vertices.reserve(1024);

}

void scenario_graph::update_components_cache() const
{
  if(dirty)
  {
    m_components_cache.resize(boost::num_vertices(graph));
    boost::connected_components(graph, m_components_cache.data());
    dirty = false;
  }
}

void scenario_graph::reset_component(time_sync& sync) const
{
  update_components_cache();

  std::vector<std::shared_ptr<ossia::time_sync>> to_disable_sync;
  std::vector<std::shared_ptr<ossia::time_interval>> to_disable_itv;
  auto comp = m_components_cache[vertices.at(&sync)];
  for(auto s : scenar.get_time_syncs())
  {
    auto this_comp = m_components_cache[vertices.at(s.get())];
    if(this_comp == comp)
    {
      to_disable_sync.push_back(s);
      for(auto& ev : s->get_time_events())
      {
        for(auto& cst : ev->previous_time_intervals())
        {
          to_disable_itv.push_back(cst);
        }
        for(auto& cst : ev->next_time_intervals())
        {
          to_disable_itv.push_back(cst);
        }
      }
    }
  }

  scenar.reset_subgraph(to_disable_sync, to_disable_itv, sync);
}*/

void scenario::run_interval_backward(
    ossia::time_interval& interval, const ossia::token_request& tk,
    const time_value& tick_ms, ossia::time_value tick, ossia::time_value offset,
    int32_t start_sample, int32_t end_sample)
{
  const auto cst_old_date = interval.get_date();

  interval.set_parent_speed(tk.speed);

  auto s = std::abs(interval.local_time_factor(tk));
  if(s == 0.)
    s = 1.0;

  // The same inversion as forward: [start_sample; end_sample[ is the window
  // of the audio buffer, and a cascade through an interval's start decides
  // its cut in samples.
  const bool has_span = start_sample >= 0 && end_sample >= start_sample;
  const int32_t window = has_span ? end_sample - start_sample : -1;

  // How far backward do we move (positive amount)
  auto displacement = interval.take_backward_step(tick, tk);

  if(displacement < cst_old_date.impl)
  {
    // Normal backward tick - stays within bounds, date stays > 0
    if(tick != 0_tv)
    {
      interval.tick_offset_speed_precomputed(
          ossia::time_value{-displacement}, offset, tk, start_sample, window);
    }
  }
  else
  {
    // Would go past 0 - clamp at 0. The interval only stands for the part of
    // the window it covers before reaching its start; the cascade continues
    // from that sample.
    int32_t cut = start_sample;
    if(has_span && tick.impl > 0)
    {
      const double parent_time = cst_old_date.impl / s;
      const auto c
          = start_sample
            + int32_t(std::llround(window * (parent_time / double(tick.impl))));
      cut = c < start_sample ? start_sample : (c > end_sample ? end_sample : c);
    }
    else if(!has_span)
    {
      cut = -1;
    }

    if(cst_old_date != 0_tv)
    {
      interval.tick_offset_speed_precomputed(
          ossia::time_value{-cst_old_date.impl}, offset, tk, start_sample,
          has_span ? cut - start_sample : -1);
    }

    // Compute backward overtick (including start syncs, so the cascade
    // can reset the scenario to its initial state when rewinding to 0)
    const auto start_node = &interval.get_start_event().get_time_sync();
    {
      const auto ot = ossia::time_value{int64_t((displacement - cst_old_date.impl) / s)};

      const auto ot_offset = offset + ossia::time_value{int64_t(cst_old_date.impl / s)};

      const auto node_it = m_backward_overticks.lower_bound(start_node);
      if(node_it != m_backward_overticks.end() && (start_node == node_it->first))
      {
        auto& cur = const_cast<overtick&>(node_it->second);
        if(ot < cur.min)
          cur.min = ot;
        if(ot > cur.max)
        {
          cur.max = ot;
          cur.offset = ot_offset;
          cur.start_sample = cut;
        }
      }
      else
      {
        m_backward_overticks.insert(
            node_it, {start_node, overtick{ot, ot, ot_offset, cut}});
      }

      m_startNodes.insert(start_node);
    }
  }
}

void scenario::state_impl_backward(
    const ossia::token_request& tk, time_value tick_amount)
{
  // tick_amount is positive (the magnitude of backward movement)
  m_backward_overticks.clear();
  m_startNodes.clear();

  m_backward_overticks.reserve(m_nodes.size());

  // The window of the audio buffer this tick stands for, when known.
  int32_t span_begin = -1, span_end = -1;
  if(tk.start_sample >= 0 && tk.length_sample >= 0)
  {
    span_begin = tk.start_sample;
    span_end = tk.start_sample + tk.length_sample;
  }

  // Tick all running intervals backward
  for(time_interval* interval : m_runningIntervals)
  {
    run_interval_backward(
        *interval, tk, tick_amount, tick_amount, tk.offset, span_begin, span_end);
  }

  // Backward cascade: when intervals reach date=0, transition to previous intervals
  while(!m_startNodes.empty())
  {
    // Copy and clear to allow re-population during iteration
    auto nodes_to_process = std::move(m_startNodes);
    m_startNodes.clear();

    for(auto* sync_node : nodes_to_process)
    {
      // Reset this sync's events to NONE (undoing the forward play state)
      // so that forward replay can re-trigger them
      sync_node->reset();

      // If this is a start sync, re-add it to the waiting nodes
      // so the forward path will re-evaluate and trigger it
      if(sync_node->is_start())
        m_waitingNodes.insert(sync_node);

      auto ot_it = m_backward_overticks.find(sync_node);
      if(ot_it == m_backward_overticks.end())
        continue;

      const time_value remaining_tick
          = (mode == PROGRESS_MAX) ? ot_it->second.max : ot_it->second.min;
      const auto ot_offset = ot_it->second.offset;
      const int32_t cut = ot_it->second.start_sample;
      const int32_t cut_end = cut >= 0 ? span_end : -1;

      for(const auto& ev : sync_node->get_time_events())
      {
        // Stop next intervals that reached 0 (remove from running set)
        for(const auto& next_itv : ev->next_time_intervals())
        {
          auto running_it = m_runningIntervals.find(next_itv.get());
          if(running_it != m_runningIntervals.end())
          {
            record(*next_itv, scenario_execution_event::stopped);
            next_itv->stop();
            mark_end_discontinuous{}(*next_itv);
            m_runningIntervals.erase(running_it);
          }
        }

        // Start previous intervals at their nominal duration (playing backward)
        for(const auto& prev_itv : ev->previous_time_intervals())
        {
          if(prev_itv->graphal)
            continue;

          // Don't re-start an already running interval
          if(m_runningIntervals.find(prev_itv.get()) != m_runningIntervals.end())
            continue;

          prev_itv->set_offset(0_tv);
          prev_itv->set_parent_speed(tk.speed);
          prev_itv->start();
          prev_itv->transport(prev_itv->get_nominal_duration());

          // Reset end event so the interval doesn't get cleaned up by
          // the forward path's cleanup logic
          prev_itv->get_end_event().set_status(time_event::status::NONE);

          mark_start_discontinuous{}(*prev_itv);
          m_runningIntervals.insert(prev_itv.get());

          // Tick the newly started interval with the remaining backward time
          run_interval_backward(
              *prev_itv, tk, tick_amount, remaining_tick, ot_offset, cut, cut_end);
        }
      }
    }
  }
}

}
