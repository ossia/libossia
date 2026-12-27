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
#include <utility>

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

int32_t scenario::sample_of(
    const time_event& event, ossia::time_value tick_offset,
    const ossia::token_request& tok) const noexcept
{
  if(tok.start_sample < 0 || tok.length_sample < 0)
    return -1;

  // The cut the interval before it was given.
  if(auto it = m_overticks.find(&event.get_time_sync()); it != m_overticks.end())
    if(it->second.offset == tick_offset && it->second.start_sample >= 0)
      return it->second.start_sample;

  const auto length = std::abs((tok.date - tok.prev_date).impl);
  const auto into = (tick_offset - tok.offset).impl;
  if(length <= 0 || into <= 0)
    return tok.start_sample;
  return tok.start_sample
         + int32_t(std::llround(
             tok.length_sample * std::min(1., double(into) / double(length))));
}

//! Whether a loop goes from the end of an interval to its start
static bool loops_back(const time_interval& itv) noexcept
{
  return itv.running() && itv.has_own_scenes()
         && ossia::any_of(
             itv.get_end_event().next_time_intervals(), [&](const auto& next) {
    return next->graphal
           && &next->get_end_event().get_time_sync()
                  == &itv.get_start_event().get_time_sync();
  });
}

void scenario::make_happen(
    time_event& event, interval_set& started, interval_set& stopped,
    ossia::time_value tick_offset, const ossia::token_request& tok)
{
  event.change_status(time_event::status::HAPPENED);

  auto into = tick_offset - tok.offset;
  // Reached exactly at the end of the tick
  const auto at_end = ossia::find_if(
      m_reached_at_end,
      [sync = &event.get_time_sync()](const auto& r) { return r.sync == sync; });
  const bool reached_at_end = at_end != m_reached_at_end.end()
                              && !m_overticks.contains(&event.get_time_sync());
  if(reached_at_end)
    into = at_end->into;
  // stop previous TimeIntervals
  bool through_graphal = false;
  for(const std::shared_ptr<ossia::time_interval>& timeInterval :
      event.previous_time_intervals())
  {
    // A graphal interval of no length never runs: it was gone through when
    // its start happened.
    if(timeInterval->graphal
       && (timeInterval->running()
           || (uint8_t(timeInterval->get_start_status())
               & ~uint8_t(time_event::status::FINISHED))
                  == uint8_t(time_event::status::HAPPENED)))
      through_graphal = true;
    if(timeInterval->running())
    {
      record(*timeInterval, scenario_execution_event::ended, into);
      if(auto n = static_cast<ossia::nodes::interval*>(timeInterval->node.get()))
        n->fade_run_ended(timeInterval->get_date());
      end_reached(*timeInterval, event, tick_offset, tok);
    }
    mark_end_discontinuous{}(*timeInterval);
    if(!loops_back(*timeInterval))
      timeInterval->stop();
    else if(
        timeInterval->stop_to_loop() && !ossia::contains(m_to_loop, timeInterval.get()))
      m_to_loop.push_back(timeInterval.get());
    stopped.erase(timeInterval.get());
    restore_finished(*timeInterval);
  }

  const int32_t sample = sample_of(event, tick_offset, tok);
  int32_t left = 0;
  if(sample >= 0 && reached_at_end)
    left = std::max(at_end->sample - sample, 0);
  if(event.sought_tick == m_tick_count) [[unlikely]]
    sent_by_seek(event);
  event.tick(0_tv, tick_offset, tok.speed, sample, left);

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
    // A loop carries the run on: so does its fade, unless it is over.
    auto itv_node = static_cast<ossia::nodes::interval*>(timeInterval->node.get());
    if(through_graphal && itv_node
       && (fading_out(*timeInterval) || itv_node->fade_goes_on()))
    {
      itv_node->hold_fade(true);
      timeInterval->start();
      itv_node->hold_fade(false);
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
      m_cascade_group_starts.push_back({timeInterval.get(), into});

    started.insert(timeInterval.get());
  }

  if(event.m_callback)
    (event.m_callback)(event.m_status);

  reinterpret_cast<uint8_t&>(event.m_status) |= uint8_t(time_event::status::FINISHED);
}

void scenario::end_reached(
    time_interval& itv, const time_event& event, ossia::time_value tick_offset,
    const ossia::token_request& tok)
{
  if(!m_finishing.contains(&itv))
    itv.end_reached(
        tick_offset, tok, sample_of(event, tick_offset, tok),
        std::max(itv.get_date(), itv.get_nominal_duration()));
}

void scenario::make_dispose(
    time_event& event, interval_set& stopped, ossia::time_value tick_offset,
    const ossia::token_request& tok)
{
  if(event.m_status == time_event::status::HAPPENED)
  {
    ossia_do_throw(
        execution_error,
        "time_event::dispose: "
        "HAPPENED event cannot be disposed");
    return;
  }

  event.change_status(time_event::status::DISPOSED);

  // stop previous TimeIntervals
  for(auto& timeInterval : event.previous_time_intervals())
  {
    if(timeInterval->running())
    {
      record(*timeInterval, scenario_execution_event::stopped);
      end_reached(*timeInterval, event, tick_offset, tok);
    }
    mark_end_discontinuous{}(*timeInterval);
    timeInterval->stop();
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
      // An event disposed earlier is DISPOSED | FINISHED
      const auto status = uint8_t(previousTimeInterval->get_start_status());
      if((status & uint8_t(time_event::status::DISPOSED))
         != uint8_t(time_event::status::DISPOSED))
      {
        dispose = false;
        break;
      }
    }

    if(dispose && !nextTimeInterval->graphal)
      make_dispose(nextTimeInterval->get_end_event(), stopped, tick_offset, tok);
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
  return !sync.has_trigger();
}

// The only interval into a sync with no trigger or condition ends at its
// min, where the sync fires: cut there as at a max, so that what follows
// does not play along with the rest of its tick. With several such
// intervals, what follows starts at the next tick.
bool scenario::ends_at_min(const time_interval& interval) noexcept
{
  auto& sync = interval.get_end_event().get_time_sync();
  if(interval.graphal || !fires_by_itself(sync))
    return false;
  std::size_t before = 0;
  for(const auto& ev : sync.get_time_events())
    before += ev->previous_time_intervals().size();
  return before == 1;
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

  if(interval.get_min_duration() < cst_max_dur && ends_at_min(interval))
    cst_max_dur = interval.get_min_duration();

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

  // What follows gets what this dispatch did not use, and what the tick still
  // holds after it.
  const auto hand_on = [&](time_value unused, time_value used, int32_t cut) {
    const auto ot = unused + rest;
    const auto next_offset = offset + used;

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
        if(diff == 0. && tick != 0_tv && !interval.graphal
           && m_reached_at_end.size() < m_reached_at_end.capacity())
          m_reached_at_end.push_back({end_node, offset + tick - tk.offset, end_sample});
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

        hand_on(
            ossia::time_value{int64_t(diff / sf)},
            ossia::time_value{int64_t(max_tick.impl / sf)}, cut);
      }
    }
    else
    {
      // s < 0: interval has negative own speed (playing backwards locally)
      auto backward_disp = -interval.advance_for(tick, tk);
      // Asked to finish at a date: it goes back to it.
      const auto left = std::max<int64_t>((cst_old_date - cst_max_dur).impl, 0);
      if(m_finishing.contains(&interval) && left < backward_disp)
      {
        const int32_t cut = cut_at(left / -s);
        if(left > 0)
          interval.tick_offset_speed_precomputed(
              ossia::time_value{-left}, offset, tk, start_sample,
              has_span ? cut - start_sample : -1);
        hand_on(
            ossia::time_value{int64_t((backward_disp - left) / -s)},
            ossia::time_value{int64_t(left / -s)}, cut);
      }
      else if(backward_disp <= cst_old_date.impl)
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

void scenario::add_due(const quantized_interval& q, time_value into, bool stop)
{
  int phase = stop ? 1 : 0;
  for(const auto& d : m_due)
    if(d.request.interval == q.interval && d.into == into && d.request.seq < q.seq)
      phase = std::max(phase, d.phase + (d.stop == stop ? 0 : 1));
  m_due.push_back({q, into, phase, stop});
}

void scenario::sort_due(std::size_t from) noexcept
{
  insertion_sort(m_due.begin() + from, m_due.end(), [](const auto& a, const auto& b) {
    if(a.into != b.into)
      return a.into < b.into;
    if(a.phase != b.phase)
      return a.phase < b.phase;
    return a.request.seq < b.request.seq;
  });
}

std::optional<time_value> scenario::request_point(
    const quantized_interval& q, const ossia::token_request& tk,
    time_value tick_start) noexcept
{
  if(!q.date.infinite())
  {
    if(q.date >= tk.date)
      return std::nullopt;
    return q.date > tick_start ? q.date - tick_start : 0_tv;
  }
  if(auto date = tk.get_quantification_date(q.quantization_ratio))
    return *date - tick_start;
  return std::nullopt;
}

//! What a stop at the end of a loop goes by: the longest looping process, or
//! the interval itself.
static time_value loop_of(const time_interval& itv) noexcept
{
  time_value loop{};
  for(const auto& proc : itv.get_time_processes())
    if(proc->loops())
      loop = std::max(loop, proc->loop_duration());
  return loop > 0_tv ? loop : itv.get_nominal_duration();
}

time_value scenario::next_cut(const ossia::token_request& tk) const noexcept
{
  const time_value tick = tk.date - tk.prev_date;
  time_value first{Infinite}, last{}, end{Infinite};
  const auto point = [&](time_value at) {
    if(at >= tick)
      return;
    if(at > 0_tv)
      first = std::min(first, at);
    last = std::max(last, at);
  };
  // How long an interval plays from one of its dates, in this tick's time
  const auto left = [&](const time_interval& itv, time_value from) -> time_value {
    const double s = itv.local_time_factor(tk);
    if(s < 0.)
      return time_value{int64_t(from.impl / -s)};
    auto bound = itv.get_min_duration();
    if(from >= bound)
      bound = itv.get_max_duration();
    if(s == 0. || bound.infinite())
      return time_value{Infinite};
    return time_value{int64_t(std::max<int64_t>((bound - from).impl, 0) / s)};
  };
  const auto after = [](time_value a, time_value b) {
    return b.infinite() ? b : a + b;
  };
  // Intervals that end, then those that wait for it
  const auto ends = [&](const time_interval& itv, time_value at) {
    if(at >= tick)
      return;
    end = std::min(end, at);
    for(const auto& q : m_itv_to_start)
      if(q.after == &itv)
      {
        point(at);
        // Started at the beginning: what it brings in this tick comes after
        if(const auto over = left(*q.interval, q.from); at <= 0_tv && over < tick)
        {
          point(over);
          end = std::min(end, over);
        }
      }
  };

  // What follows an interval may take a group over there
  const bool groups = m_mode == scenario_execution_mode::exclusive_groups;
  bool member = false;
  time_value change{Infinite};
  const auto changes = [&](const time_interval& itv, time_value from, time_value at) {
    if(!groups)
      return;
    member |= itv.exclusive_group >= 0;
    if(const auto over = time_to_end(itv, from, tk);
       at < tick && !over.infinite() && at + over > 0_tv)
      change = std::min(change, at + over);
  };

  bool any = false;
  for(const auto& q : m_itv_to_start)
  {
    if(q.after)
    {
      any = true;
      continue;
    }
    if(const auto at = request_point(q, tk, tk.prev_date))
    {
      any = true;
      point(*at);
      ends(*q.interval, after(*at, left(*q.interval, q.from)));
      changes(*q.interval, q.from, *at);
      // Or from where the other one is, if it still plays then
      if(const auto* src = q.legato; src && src->running())
        if(const auto length = q.interval->get_nominal_duration(); length > 0_tv)
        {
          const double s = src->local_time_factor(tk);
          const auto date = src->get_date().impl + int64_t(at->impl * s);
          const time_value from{std::max<int64_t>(date, 0) % length.impl};
          ends(*q.interval, after(*at, left(*q.interval, from)));
          // It is not known yet for one that is launched again before
          for(const auto& other : m_itv_to_start)
            if(other.interval == src && !other.after
               && request_point(other, tk, tk.prev_date).value_or(*at) < *at)
              end = std::min(end, *at);
        }
    }
  }
  for(const auto& q : m_itv_to_stop)
  {
    if(q.mode == interval_stop_mode::loop_end)
    {
      const auto loop = loop_of(*q.interval);
      const auto date = q.interval->get_date();
      const double s = q.interval->local_time_factor(tk);
      if(loop > 0_tv && s > 0. && q.interval->running())
        ends(*q.interval, time_value{int64_t((loop.impl - date.impl % loop.impl) / s)});
      continue;
    }
    if(const auto at = request_point(q, tk, tk.prev_date))
    {
      any = true;
      point(*at);
      if(q.mode == interval_stop_mode::finish)
        ends(*q.interval, *at);
      if(q.fade > 0_tv)
        point(*at + q.fade);
    }
  }
  if(!any && !groups)
    return 0_tv;
  // Backwards, one is held once it is at its beginning
  for(const auto* itv : m_runningIntervals)
    if(itv->get_date() > 0_tv || itv->local_time_factor(tk) > 0.)
    {
      ends(*itv, left(*itv, itv->get_date()));
      changes(*itv, itv->get_date(), 0_tv);
    }
  for(auto* sync : m_rootNodes)
  {
    const bool triggered = sync->trigger_request || sync->is_being_triggered();
    if(!triggered
       && !(m_waitingNodes.contains(sync)
            && (m_last_date.infinite() || fires_by_itself(*sync))))
      continue;
    const auto date = triggered && sync->has_sync_rate()
                          ? tk.get_quantification_date(sync->get_sync_rate())
                          : tk.prev_date;
    if(!date)
      continue;
    const auto at = *date - tk.prev_date;
    point(at);
    for(const auto& ev : sync->get_time_events())
      for(const auto& itv : ev->next_time_intervals())
      {
        ends(*itv, after(at, left(*itv, 0_tv)));
        changes(*itv, 0_tv, at);
      }
  }

  auto cut = any && end <= last ? first : time_value{Infinite};
  if(member)
    cut = std::min(cut, change);
  return cut < tick ? cut : 0_tv;
}

time_value scenario::time_to_end(
    const time_interval& itv, time_value from, const ossia::token_request& tk) const noexcept
{
  const double s = itv.local_time_factor(tk);
  const auto& end = itv.get_end_event().get_time_sync();
  if(!(s > 0.) || ossia::all_of(end.get_time_events(), [](const auto& ev) {
       return ev->next_time_intervals().empty();
     }))
    return Infinite;

  auto bound = itv.get_max_duration();
  if(const auto it = m_itv_end_map.find(const_cast<time_interval*>(&itv));
     it != m_itv_end_map.end())
    bound = std::min(bound, it->second);
  if(const auto min = itv.get_min_duration();
     min < bound && ((itv.graphal && from < min) || ends_at_min(itv)))
    bound = min;
  if(bound.infinite())
    return bound;
  const auto left = (bound - from).impl;
  if(left <= 0)
    return 0_tv;

  // The first date where it is there, the way it advances
  time_value res{int64_t(std::ceil(left / s))};
  if(from == itv.get_date())
  {
    if(itv.advance_for(res, tk) < left)
      ++res.impl;
    else if(res > 1_tv && itv.advance_for(res - 1_tv, tk) >= left)
      --res.impl;
  }
  return res;
}

void scenario::quantify_ends(const ossia::token_request& tk) noexcept
{
  for(time_interval* interval : m_runningIntervals)
  {
    if(interval->get_date() < interval->get_min_duration())
      continue;
    auto& sync = interval->get_end_event().get_time_sync();
    if(sync.has_sync_rate())
      process_this_musical(sync, m_pendingEvents, m_maxReachedEvents, tk.offset, tk);
  }
}

namespace
{
//! Scenarios in each other share the parts of a buffer
constinit thread_local scenario* innermost{};
}

bool scenario::has_room_for_part() const noexcept
{
  int parts = 1 + m_cuts + m_inner_cuts;
  for(auto* s = m_outer; s; s = s->m_outer)
    parts += s->m_cuts;
  return parts < max_tick_parts;
}

void scenario::count_part() noexcept
{
  int cuts = ++m_cuts + m_inner_cuts;
  for(auto* s = m_outer; s; s = s->m_outer)
  {
    s->m_inner_cuts = std::max(s->m_inner_cuts, cuts);
    cuts = s->m_cuts + s->m_inner_cuts;
  }
}

void scenario::state_impl(const ossia::token_request& tk)
{
  m_outer = std::exchange(innermost, this);
  auto& buffer = this_buffer();
  struct guard
  {
    scenario* outer;
    played_buffer& buffer;
    bool later_part;
    ~guard()
    {
      innermost = outer;
      buffer.later_part = later_part;
    }
  } const played{m_outer, buffer, buffer.later_part};
  if(!m_outer)
    ++buffer.index;
  if(std::exchange(m_buffer, buffer.index) != buffer.index)
    m_cuts = m_inner_cuts = 0;

#if defined(OSSIA_SCENARIO_DATAFLOW)
  node->request(tk);
#endif
  if(m_record_events)
  {
    ++m_event_tick;
    if(m_retain_ticks > 0)
      std::erase_if(m_events, [this](const scenario_execution_event& e) {
        return e.tick + m_retain_ticks <= m_event_tick;
      });
  }

  if(!m_abandoned_fades.empty()) [[unlikely]]
    clear_abandoned_fades();
  ++m_tick_count;
  m_part_start = 0_tv;
  const bool requests = !m_itv_to_start.empty() || !m_itv_to_stop.empty();
  if(!requests && m_mode != scenario_execution_mode::exclusive_groups) [[likely]]
    return play_tick(tk);
  if(tk.date <= tk.prev_date
     || tk.prev_date != (m_last_date.infinite() ? 0_tv : m_last_date))
    return play_tick(tk);

  const time_value tick = tk.date - tk.prev_date;
  const auto part = [&](time_value from, time_value to) {
    ossia::token_request storage;
    auto res = musical_slice(tk, tk.offset + from, double((to - from).impl), storage);
    res.prev_date = tk.prev_date + from;
    res.date = tk.prev_date + to;
    res.offset = tk.offset + from;
    // A grid point where the tick is cut belongs to the part that begins there
    if(to < tick && tk.musical_end_position > tk.musical_start_position)
      res.musical_end_position -= 1e-9;
    if(tk.start_sample >= 0 && tk.length_sample >= 0)
    {
      const auto sample = [&](time_value at) {
        return int32_t(
            std::llround(tk.length_sample * (double(at.impl) / double(tick.impl))));
      };
      res.start_sample = tk.start_sample + sample(from);
      res.length_sample = sample(to) - sample(from);
    }
    if(from > 0_tv)
      res.start_discontinuous = false;
    if(to < tick)
      res.end_discontinuous = false;
    return res;
  };
  if(!requests)
    quantify_ends(tk);
  auto rest = tk;
  while(has_room_for_part())
  {
    const auto cut = next_cut(rest);
    if(cut <= 0_tv)
      break;
    count_part();
    play_tick(part(m_part_start, m_part_start + cut));
    buffer.later_part = true;
    m_part_start += cut;
    rest = part(m_part_start, tick);
  }
  play_tick(rest);
  m_part_start = 0_tv;
}

void scenario::play_tick(const ossia::token_request& tk)
{
  m_ticking = true;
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
      m_ticking = false;
      return;
    }

    m_overticks.clear();
    m_reached_at_end.clear();
    m_ready_overticks.clear();
    m_ready_cascaded.clear();
    m_endNodes.clear();
    m_retry_syncs.clear();
    m_stopped_between_loops.clear();

    m_endNodes.reserve(m_nodes.size());
    m_overticks.reserve(m_nodes.size());
    m_reached_at_end.reserve(m_intervals.size());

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
    auto& late_starts = m_late_starts;
    late_starts.clear();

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
    // Cut at the point it was played up to: it leaves no remainder to its end
    // sync, even if it had just reached it.
    const auto drop_remainder = [&](time_interval& itv) {
      auto& sync = itv.get_end_event().get_time_sync();
      for(auto& ev : sync.get_time_events())
        for(auto& prev : ev->previous_time_intervals())
          if(prev.get() != &itv)
            return;
      m_overticks.erase(&sync);
      m_endNodes.erase(&sync);
    };
    // How far an interval still has to advance to be at a point `into` the
    // tick, in its own time: it is where the tick starts, or where it was
    // launched in it; at the end of the tick once it is played.
    const auto advance_to = [&](time_interval& itv, ossia::time_value into) {
      const double s = itv.local_time_factor(tk);
      auto at = tick_played ? tick_ms : 0_tv;
      if(auto l = ossia::find_if(
             late_starts, [&](const late_start& l) { return l.interval == &itv; });
         l != late_starts.end())
        at = l->into;
      return time_value{int64_t((into - at).impl * s)};
    };
    // The running intervals of the syncs in `component`, or outside of it,
    // with those launched earlier in this tick. Valid until the next call.
    const auto running_in
        = [&](const sync_set& component, bool inside) -> const auto& {
      auto& res = m_running_in;
      res.clear();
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
    const auto when = [&](const quantized_interval& q) {
      return request_point(q, tk, tick_start);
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
      auto& late = m_group_members;
      late.clear();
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

      const auto& playing = running_in(component_of(*n), true);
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
      else
        n->end_trigger_request();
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
          for(auto& ev : n->get_time_events())
            for(auto& itv : ev->next_time_intervals())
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

    // One that ended at the end of the last tick loops at the start of this
    // one, unless `itv`, launched there, comes instead of it.
    const auto drop_loops_for = [&](const time_interval& itv) {
      const auto replaced = [&](const time_interval& next) {
        return &next == &itv
               || (m_mode == scenario_execution_mode::exclusive_groups
                   && itv.exclusive_group >= 0
                   && next.exclusive_group == itv.exclusive_group);
      };
      for(auto it = m_runningIntervals.begin(); it != m_runningIntervals.end();)
      {
        const auto& loop = **it;
        if(loop.graphal && loop.get_nominal_duration() == 0_tv
           && ossia::any_of(
               loop.get_end_event().next_time_intervals(),
               [&](const auto& next) { return replaced(*next); }))
          it = m_runningIntervals.erase(it);
        else
          ++it;
      }
    };

    // Starts a requested interval at `into` in this tick.
    const auto launch = [&](const quantized_interval& q, ossia::time_value into) {
      auto* itv = q.interval;
      auto from = q.from;
      if(into <= 0_tv)
        drop_loops_for(*itv);
      // Where the legato source is at the launch point, in this tick.
      if(auto src = q.legato; src && src->running())
      {
        const auto nominal = itv->get_nominal_duration().impl;
        const auto at = std::max<int64_t>((src->get_date() + advance_to(*src, into)).impl, 0);
        if(nominal > 0)
          from = time_value{at % nominal};
      }

      // Starting an interval of an exclusive scenario stops the other
      // components, at the same point.
      if(m_exclusive)
      {
        auto& start_sync = itv->get_start_event().get_time_sync();
        if(!tick_played)
          for(auto other : running_in(component_of(start_sync), false))
            play_until(*other, into);
        reset_all_components_except(start_sync, into);
      }
      stop_group_of(*itv, into);

      // After an offset, an interval can be running without start() having
      // been called.
      if(itv->running() || m_runningIntervals.contains(itv))
      {
        if(play_until(*itv, into))
          drop_remainder(*itv);
        mark_end_discontinuous{}(*itv);
        itv->stop();
        record(*itv, scenario_execution_event::stopped, into);
        m_runningIntervals.erase(itv);
        m_itv_end_map.erase(itv);
      }
      restore_finished(*itv);
      // Starting at or past the latest end would make start() stop the
      // interval at once.
      auto start_from = from;
      const auto& nominal = itv->get_nominal_duration();
      const auto& latest = itv->get_max_duration();
      if(start_from.impl < 0)
        start_from.impl = 0;
      else if(start_from >= nominal && start_from >= latest && nominal.impl > 0)
        start_from.impl = latest.impl - 1;
      itv->set_offset(start_from);
      itv->set_parent_speed(tk.speed);
      itv->start();
      // start() puts the processes at their beginning.
      if(start_from.impl > 0)
        itv->transport(start_from);
      // start() cleared any fade of an earlier run.
      if(auto n = static_cast<ossia::nodes::interval*>(itv->node.get()); n && q.fade > 0_tv)
      {
        const double s = std::abs(itv->local_time_factor(tk));
        n->set_fade(
            start_from, start_from + time_value{int64_t(q.fade.impl * s)}, 0., 1.);
      }
      record(*itv, scenario_execution_event::started, into);
      for(auto& stop : m_itv_to_stop)
        if(stop.of_launch == q.seq)
          stop.of_launch = 0;
      // The members started in this tick are sorted out once it is played.
      if(m_mode == scenario_execution_mode::exclusive_groups && itv->exclusive_group >= 0)
        m_cascade_group_starts.push_back({itv, into, true});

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

    // The next end of a loop of a running interval: of its looping processes,
    // or of the interval itself. It is asked to end there if this tick reaches
    // it. Returns whether the stop is carried out.
    const auto finish_at_loop_end = [&](const quantized_interval& q) {
      auto* itv = q.interval;
      const int64_t loop = loop_of(*itv).impl;
      const double s = itv->local_time_factor(tk);
      const int64_t d = itv->get_date().impl;
      const int64_t target = loop > 0 && s > 0. ? ((d / loop) + 1) * loop : d;
      if(s > 0. && target - d > advance_to(*itv, tick_ms).impl)
        return false;
      finish_at(*itv, time_value{target});
      return true;
    };
    const auto is_late = [&](time_interval* itv) {
      return ossia::any_of(
          late_starts, [itv](const late_start& l) { return l.interval == itv; });
    };
    const auto drop_late = [&](time_interval* itv) {
      late_starts.erase(
          std::remove_if(
              late_starts.begin(), late_starts.end(),
              [itv](const late_start& l) { return l.interval == itv; }),
          late_starts.end());
    };
    const auto is_running = [&](time_interval* itv) {
      return itv->running() || m_runningIntervals.contains(itv);
    };

    // Carries out the stop `seq` at `into`, or begins its fade out.
    const auto carry_out_stop = [&](uint64_t seq, ossia::time_value into) {
      const auto it = ossia::find_if(
          m_itv_to_stop, [seq](const quantized_interval& q) { return q.seq == seq; });
      // Gone with the run it was asked of.
      if(it == m_itv_to_stop.end())
        return;
      auto* const itv = it->interval;

      // The launch it ends is later on the grid, or waits for an interval:
      // stopped before it starts.
      if(it->of_launch != 0)
      {
        const auto launch = it->of_launch;
        it->of_launch = 0;
        m_itv_to_start.erase(
            std::remove_if(
                m_itv_to_start.begin(), m_itv_to_start.end(),
                [=](const quantized_interval& q) { return q.seq == launch; }),
            m_itv_to_start.end());
      }

      const bool running = is_running(itv);
      if(running && it->mode == interval_stop_mode::stop && it->fade > 0_tv)
      {
        // Fades out from that point, and stops once silent.
        const auto fade = it->fade;
        it->date = tick_start + into + fade;
        it->quantization_ratio = 0.;
        it->fade = time_value{};
        it->fading_out = true;
        if(it->date < tk.date)
          add_due(*it, into + fade, true);

        const double s = std::abs(itv->local_time_factor(tk));
        const auto before = itv->get_date();
        const auto from = before + advance_to(*itv, into);
        if(auto n = static_cast<ossia::nodes::interval*>(itv->node.get()))
        {
          // From where the fade in progress, if any, has brought the interval:
          // that one plays up to this point.
          const double g0 = n->fade_gain_at(from, std::abs((from - before).impl));
          const bool was_late = is_late(itv);
          const bool splits = n->fading() && into > 0_tv
                              && (was_late || m_runningIntervals.contains(itv));
          if(splits)
          {
            const auto ramp = n->played_fade();
            const bool ended = play_until(*itv, into);
            m_runningIntervals.erase(itv);
            if(ended)
            {
              // If it loops, the next run plays up to there.
              const auto cut = std::abs((from - before).impl);
              const auto played = std::abs((itv->get_date() - before).impl);
              n->fade_out_after(
                  cut - played, int64_t(fade.impl * s), ramp,
                  (ramp.begun ? ramp.pos : std::abs(before.impl - ramp.from)) + cut);
              return;
            }
            late_starts.push_back({itv, into});
          }
          n->set_fade(from, from + time_value{int64_t(fade.impl * s)}, g0, 0.);
        }
        return;
      }

      const auto mode = it->mode;
      // Off the list before the interval stops, which drops the stops asked of
      // its run.
      auto again = *it;
      m_itv_to_stop.erase(it);
      if(!running)
      {
        m_stopped_between_loops.emplace_back(itv, into);
        restore_finished(*itv);
        m_runningIntervals.erase(itv);
        drop_late(itv);
      }
      else if(mode != interval_stop_mode::stop)
      {
        // It ends at that point: its end sync fires and what follows plays.
        finish_at(*itv, std::max(itv->get_date() + advance_to(*itv, into), 0_tv));
        // One launched in this tick runs from its launch point already.
        if(!is_late(itv))
          m_runningIntervals.insert(itv);
      }
      else
      {
        // One that reaches its end before the stop ends there: its end sync
        // fires in this tick, and what follows plays.
        if(!play_until(*itv, into))
        {
          mark_end_discontinuous{}(*itv);
          itv->stop();
          record(*itv, scenario_execution_event::stopped, into);
          restore_finished(*itv);
          m_itv_end_map.erase(itv);
        }
        else
        {
          // Past the parts a tick can have: for the loop that carries it on
          again.date = tick_start + into;
          m_itv_to_stop.push_back(again);
        }
        m_runningIntervals.erase(itv);
        drop_late(itv);
      }
    };
    // The stops at the end of a loop, of the current run of `itv` or of all.
    const auto finish_loops = [&](time_interval* of) {
      for(auto it = m_itv_to_stop.begin(); it != m_itv_to_stop.end();)
      {
        auto* const itv = it->interval;
        if((of && itv != of) || it->mode != interval_stop_mode::loop_end
           || it->of_launch != 0 || !is_running(itv) || !finish_at_loop_end(*it))
        {
          ++it;
          continue;
        }
        if(!is_late(itv))
          m_runningIntervals.insert(itv);
        it = m_itv_to_stop.erase(it);
      }
    };

    // The launches and stops that fall in this tick, in the order they fall
    // in. Those that wait for another interval to end are started from the
    // cascade.
    m_due.clear();
    if(!m_itv_to_start.empty() || !m_itv_to_stop.empty()) [[unlikely]]
    {
      finish_loops(nullptr);
      for(const auto& q : m_itv_to_start)
        if(!q.after)
          if(const auto into = when(q))
            add_due(q, *into, false);
      for(const auto& q : m_itv_to_stop)
      {
        if(q.mode != interval_stop_mode::loop_end)
        {
          if(const auto into = when(q))
            add_due(q, *into, true);
        }
        else if(q.of_launch == 0 && !is_running(q.interval))
        {
          add_due(q, 0_tv, true);
        }
      }
      sort_due(0);
      for(std::size_t i = 0; i < m_due.size(); i++)
      {
        const auto due = m_due[i];
        auto* const itv = due.request.interval;
        if(!due.stop)
        {
          // Unless what happened before it in the tick took it back
          const auto it = ossia::find_if(m_itv_to_start, [&](const auto& q) {
            return q.seq == due.request.seq;
          });
          if(it == m_itv_to_start.end())
            continue;
          m_itv_to_start.erase(it);
          launch(due.request, due.into);
          finish_loops(itv);
          continue;
        }
        const auto count = m_due.size();
        carry_out_stop(due.request.seq, due.into);
        if(m_due.size() != count)
          sort_due(i + 1);
      }
    }

    // The first one in the order of decides() stops the others of its group
    const auto decide_groups = [&](bool before_playing) {
      if(m_cascade_group_starts.empty())
        return;
      insertion_sort(
          m_cascade_group_starts.begin(), m_cascade_group_starts.end(),
          [this](const group_start& a, const group_start& b) { return decides(a, b); });
      int decided = -1;
      for(std::size_t i = 0; i < m_cascade_group_starts.size(); i++)
      {
        const auto [start, into, launched] = m_cascade_group_starts[i];
        auto& itv = *start;
        // Its end may be in this tick as well. One that was stopped does not
        // count, nor does one of no length, which never plays.
        const bool ended = !before_playing
                           && (uint8_t(itv.get_end_event().get_status())
                               & uint8_t(time_event::status::HAPPENED));
        if(itv.exclusive_group == decided || itv.get_max_duration() == 0_tv
           || !(itv.running() || ended))
          continue;
        decided = itv.exclusive_group;
        stop_group_members(itv, into);
        if(!before_playing)
          continue;
        auto& late = m_group_members;
        late.clear();
        for(const auto& l : late_starts)
          if(l.interval != &itv && l.interval->exclusive_group == decided)
            late.push_back(l.interval);
        for(auto other : late)
        {
          stop_interval(*other, into);
          drop_late(other);
        }
      }
    };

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

    decide_groups(true);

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
    auto& consumed = m_consumed_overticks;
    // A cycle that takes no time never runs out of remaining tick: past this
    // many passes in a row that hand no sync a smaller remainder than it had,
    // the rest of the cascade waits for the next tick. A loop that takes
    // time, however short, comes back to its syncs with less each time.
    const int max_idle_passes = 16 + 4 * int(m_nodes.size());
    // Loops of a few flicks are not worth the passes they would take.
    const int max_passes = 1 << 16;
    int passes = 0;
    int idle_passes = 0;
    auto& handed = m_handed_ticks;
    handed.clear();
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

          for(const auto& interval : ev.next_time_intervals())
          {
            // Not one the sync left stopped, nor one of some length whose own
            // end happened earlier in this tick and ended it there. One of no
            // length (the graphal interval of a loop) is gone through each
            // pass: its end is marked happened from the first pass on.
            if(!interval->running()
               && (stopped_between_loops(*interval, tick_ms - remaining_tick)
                   || (interval->get_nominal_duration() > 0_tv
                       && (uint8_t(interval->get_end_event().get_status())
                           & uint8_t(time_event::status::HAPPENED)))))
              continue;
            run_interval(
                *interval, tk, tick_ms, remaining_tick, offset, cut, cut_end);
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
      if(!q.interval || !owns(*q.interval))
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
    // of the groups it started stop here. next_cut() put the end of the tick
    // there, as long as a buffer has parts for that.
    decide_groups(false);
    m_cascade_group_starts.clear();
  }
  for(auto itv : m_to_loop)
    if(itv->waits_for_loop())
      itv->stop();
  m_to_loop.clear();
  m_ticking = false;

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
    // Swapped, as the loop fills it again. Both keep their storage.
    m_startNodesToProcess.clear();
    std::swap(m_startNodes, m_startNodesToProcess);

    for(auto* sync_node : m_startNodesToProcess)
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
      const auto into = std::min(ot_it->second.offset - tk.offset, tick_amount);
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
            update_requests(*next_itv, scenario_execution_event::stopped, into);
            if(next_itv->running())
              tell(*next_itv, scenario_execution_event::stopped, into);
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
          // One of no length is gone through: it does not run. A stop asked
          // of it stays.
          if(prev_itv->running())
            tell(*prev_itv, scenario_execution_event::started, into);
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
