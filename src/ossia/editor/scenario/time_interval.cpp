// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/nodes/forward_node.hpp>
#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/math/safe_math.hpp>

#include <boost/config.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csignal>
#include <utility>

namespace ossia
{
std::optional<ossia::time_signature> get_time_signature(const std::string_view& v)
{
  constexpr const auto is_valid_denom = [](int denom) {
    return denom == 1 || denom == 2 || denom == 4 || denom == 8 || denom == 16
           || denom == 32 || denom == 64;
  };
#if defined(__cpp_exceptions)
  try
#endif
  {
    if(v.size() >= 3)
    {
      auto it = v.find('/');
      if(it > 0 && it < (v.size() - 1))
      {
        std::string_view num{v.data(), it};
        std::string_view denom{v.data() + it + 1, v.size() - it};
        int num_n = std::stoi(std::string(num)); // OPTIMIZEME
        int denom_n = std::stoi(std::string(denom));

        if(num_n >= 1 && num_n <= 512 && is_valid_denom(denom_n))
          return ossia::time_signature{(uint16_t)num_n, (uint16_t)denom_n};
      }
    }
  }
#if defined(__cpp_exceptions)
  catch(...)
  {
  }
#endif
  return {};
}
double time_interval::get_speed(time_value date) const noexcept
{
  if(BOOST_LIKELY(!m_hasTempo))
  {
    return m_speed;
  }
  else
  {
    return m_speed * speed_override() * tempo(date) / ossia::root_tempo;
  }
}

void time_interval::set_speed(double g) noexcept
{
  constexpr double most = 1e6;
  constexpr double least = 1e-9;
  if(ossia::safe_isfinite(g))
    m_speed = std::abs(g) < least ? 0. : std::clamp(g, -most, most);
}

double time_interval::speed_override() const noexcept
{
  // The Speed inlet only exists once set_tempo_curve created the extra inlets,
  // which is also the only case in which the callers multiply by this: an
  // interval without a tempo curve never pays for the check.
#if defined(OSSIA_SCENARIO_DATAFLOW)
  const float s = static_cast<ossia::nodes::interval*>(node.get())->speed_override;
  if(BOOST_UNLIKELY(s != ossia::nodes::interval::no_speed))
    return s;
#endif
  return 1.;
}

tick_transport_info time_interval::current_transport_info() const noexcept
{
  tick_transport_info t;

  t.date = this->m_date;
  t.current_tempo = this->m_current_tempo;
  t.signature = this->m_current_signature;

  t.musical_start_last_signature = this->m_musical_start_last_signature;
  t.musical_start_last_bar = this->m_musical_start_last_bar;
  t.musical_start_position = this->m_musical_start_position;
  t.musical_end_last_bar = this->m_musical_end_last_bar;
  t.musical_end_position = this->m_musical_end_position;

  return t;
}

void time_interval::tick_impl(
    ossia::time_value old_date, ossia::time_value new_date, ossia::time_value offset,
    const ossia::token_request& parent_request)
{
  if(new_date.infinite())
    new_date = old_date;
  m_tick_offset = offset;
  m_date = new_date;

#if defined(OSSIA_EXECUTION_LOG)
  auto log = g_exec_log.interval_start_run_tick(name, old_date, new_date, offset);
#endif

  if(m_repeatLength > 0_tv && new_date < m_repeatBegin && new_date < old_date)
      [[unlikely]]
  {
    const int64_t passes
        = 1 + (m_repeatBegin - new_date).impl / m_repeatLength.impl;
    old_date.impl += passes * m_repeatLength.impl;
    new_date.impl += passes * m_repeatLength.impl;
    m_date = new_date;
  }

  // Clamp at zero: if speed is negative and we'd go below 0,
  // stay at 0 so we can resume instantly when speed becomes positive.
  // The tick then only stands for the part of its samples that maps to
  // t >= 0, so the carried span shrinks with the model dates.
  if(new_date < 0_tv)
  {
    if(m_tick_length_sample > 0)
    {
      if(old_date > 0_tv)
      {
        const double covered
            = double(old_date.impl) / double(old_date.impl - new_date.impl);
        m_tick_length_sample = int32_t(m_tick_length_sample * covered + 0.5);
      }
      else
      {
        m_tick_length_sample = 0;
      }
    }
    new_date = 0_tv;
    m_date = 0_tv;
  }
  if(old_date < 0_tv)
  {
    // Mirror case, running forward out of negative territory: only the tail
    // of the samples maps to t >= 0.
    if(m_tick_length_sample > 0)
    {
      if(new_date > 0_tv)
      {
        const double covered
            = double(new_date.impl) / double(new_date.impl - old_date.impl);
        const auto kept = int32_t(m_tick_length_sample * covered + 0.5);
        m_tick_start_sample += m_tick_length_sample - kept;
        m_tick_length_sample = kept;
      }
      else
      {
        m_tick_start_sample += m_tick_length_sample;
        m_tick_length_sample = 0;
      }
    }
    old_date = 0_tv;
  }

  m_current_signature = signature(old_date, parent_request);
  // The Speed inlet folds into the tempo handed to children, not only into the
  // rate the interval advances at: otherwise token_request::speed would carry
  // the override while token_request::tempo did not, and every process reading
  // musical time (bars, quarters) would disagree with the playhead.
  m_current_tempo = m_speed * speed_override() * tempo(old_date, parent_request);

  if(m_hasTempo)
  {
    m_globalSpeed = get_speed(old_date);
  }
  else
  {
    m_globalSpeed = m_parentSpeed * m_speed;
  }
  // A tempo-locked interval advances its own date at its own rate, so it must
  // derive its own musical positions even without a local signature map:
  // inheriting the parent's would leave musical time disagreeing with the
  // playhead, so that processes reading token_request::tempo (sound files)
  // follow the local tempo while those reading the musical grid (Patternist,
  // metronomes, quantified processes) follow the parent's.
  if(m_hasSignature || m_hasTempo)
  {
    const bool has_map = m_hasSignature && !m_timeSignature.empty();

    // Without a local map the grid starts at 0 in the parent's meter.
    const auto signature_at
        = [&](ossia::time_value d) -> std::pair<ossia::time_value, ossia::time_signature> {
      if(has_map)
      {
        if(auto it = ossia::last_before(m_timeSignature, d); it != m_timeSignature.end())
          return {it->first, it->second};
      }
      return {ossia::time_value{}, parent_request.signature};
    };

    // Compute the amount of bars for each signature change.
    // We need the exact amount of time that happens between two signature
    // changes.

    // At interval t = 1s, date = sampling frequency. (result of time()
    // function in score) This is the same referential that the time of the bar
    // changes.
    // -> date is already tempo-processed, we only need to care about the
    // measure.
    // -> FS samples is always 0.5 measure (4/4) at ossia::root_tempo

    {
      const double num_quarters = old_date.impl / m_quarter_duration;

      auto [time, sig] = signature_at(old_date);

      auto quarters_since_last_measure_change
          = (old_date - time).impl / m_quarter_duration;
      auto quarters_in_bar = (4. * (double(sig.upper) / sig.lower));
      auto bars_since_last_measure_change
          = std::floor(quarters_since_last_measure_change / quarters_in_bar)
            * quarters_in_bar;

      m_musical_start_last_signature = time.impl / m_quarter_duration;
      m_musical_start_last_bar
          = (time.impl / m_quarter_duration + bars_since_last_measure_change);
      m_musical_start_position = num_quarters;
    }

    if(new_date.impl != old_date.impl)
    {
      auto d = ossia::time_value{new_date.impl};
      const double num_quarters = d.impl / m_quarter_duration;

      auto [time, sig] = signature_at(d);

      auto quarters_since_last_measure_change = (d - time).impl / m_quarter_duration;
      auto quarters_in_bar = (4. * (double(sig.upper) / sig.lower));
      auto bars_since_last_measure_change
          = std::floor(quarters_since_last_measure_change / quarters_in_bar)
            * quarters_in_bar;

      m_musical_end_last_bar
          = (time.impl / m_quarter_duration + bars_since_last_measure_change);
      m_musical_end_position = num_quarters;
    }
    else
    {
      m_musical_end_last_bar = m_musical_start_last_bar;
      m_musical_end_position = m_musical_start_position;
    }
  }
  else
  {
    m_musical_start_last_signature = parent_request.musical_start_last_signature;
    m_musical_start_last_bar = parent_request.musical_start_last_bar;
    m_musical_start_position = parent_request.musical_start_position;
    m_musical_end_last_bar = parent_request.musical_end_last_bar;
    m_musical_end_position = parent_request.musical_end_position;
  }

  if(m_asked.pending && tick_with_transport(old_date, new_date, offset, parent_request))
      [[unlikely]]
    return;

  state(old_date, new_date);
  if(m_repeatLength > 0_tv && m_date >= m_repeatBegin + m_repeatLength) [[unlikely]]
  {
    m_date.impl = m_repeatBegin.impl
                  + (m_date - m_repeatBegin).impl % m_repeatLength.impl;
    new_date = m_date;
  }
  if(m_callback)
    (*m_callback)(true, new_date);
}

bool time_interval::tick_with_transport(
    ossia::time_value old_date, ossia::time_value new_date, ossia::time_value offset,
    const ossia::token_request& parent_request)
{
  if(new_date <= old_date)
    return false;
  ossia::token_request tok{old_date, new_date, m_nominal, offset, m_globalSpeed,
                           m_current_signature, m_current_tempo};
  tok.musical_start_last_signature = m_musical_start_last_signature;
  tok.musical_start_last_bar = m_musical_start_last_bar;
  tok.musical_start_position = m_musical_start_position;
  tok.musical_end_last_bar = m_musical_end_last_bar;
  tok.musical_end_position = m_musical_end_position;
  const auto at = tok.get_quantification_date(m_asked.rate);
  if(!at)
    return false;

  const auto to = std::exchange(m_asked, {}).date;
  const auto into = *at - old_date;
  const auto left = new_date - *at;
  const double part = double(into.impl) / double((new_date - old_date).impl);
  const int32_t start = m_tick_start_sample, length = m_tick_length_sample;
  const int32_t before
      = start >= 0 && length > 0 ? int32_t(std::llround(length * part)) : 0;
  const double whole = double((parent_request.date - parent_request.prev_date).impl);

  if(into > 0_tv)
  {
    if(length > 0)
      m_tick_length_sample = before;
    ossia::token_request slice;
    tick_impl(
        old_date, *at, offset,
        musical_slice(parent_request, parent_request.offset, whole * part, slice));
  }
  transport(to);
  if(start >= 0)
    m_tick_start_sample = start + before;
  m_tick_length_sample = length > 0 ? length - before : length;
  ossia::token_request slice;
  tick_impl(
      to, to + left, offset + into,
      musical_slice(
          parent_request, parent_request.offset + time_value{int64_t(whole * part)},
          whole * (1. - part), slice));
  return true;
}

void time_interval::request_transport(time_value date, double rate) noexcept
{
  m_asked = {.date = date, .rate = rate, .pending = true};
}

bool time_interval::transport_late(time_value date, double rate, double tolerance)
{
  if(!m_running || m_date <= 0_tv || !(rate > 0.) || !(tolerance > 0.)
     || !(m_current_tempo > 0.))
    return false;
  ossia::token_request tok{m_date, m_date, m_nominal, 0_tv, m_globalSpeed,
                           m_current_signature, m_current_tempo};
  tok.musical_start_last_signature = m_musical_start_last_signature;
  tok.musical_start_last_bar = m_musical_end_last_bar;
  tok.musical_start_position = m_musical_end_position;
  tok.musical_end_last_bar = m_musical_end_last_bar;
  tok.musical_end_position = m_musical_end_position;
  const auto late = scene_clock::late(tok, rate, tolerance, m_musical_end_position);
  if(!late)
    return false;
  if(m_scenes)
    m_scenes->move_late(*late);
  transport(date + time_value{std::llround(*late * m_quarter_duration)});
  return true;
}

void time_interval::tick_current(
    ossia::time_value offset, const ossia::token_request& parent_request)
{
  // A zero-length tick: it stands where the parent says, and for no samples.
  m_tick_start_sample = parent_request.start_sample;
  m_tick_length_sample = parent_request.length_sample >= 0 ? 0 : -1;
  tick_impl(m_date, m_date, offset, parent_request);
}

void time_interval::tick(
    time_value date, const ossia::token_request& parent_request, double ratio)
{
  // Driven directly (root of the tick tree): the whole of the parent's span.
  m_tick_start_sample = parent_request.start_sample;
  m_tick_length_sample = parent_request.length_sample;
  tick_impl(
      m_date, m_date + take_step(date.impl * get_speed(m_date) / ratio), m_tick_offset,
      parent_request);
}

double time_interval::local_time_factor(
    const ossia::token_request& parent_request) const noexcept
{
  if(BOOST_UNLIKELY(m_hasTempo && parent_request.speed != 0))
    return (m_speed * speed_override() * tempo(m_date) / ossia::root_tempo)
           / parent_request.speed;
  return m_speed;
}

//! The speeds of all that an interval is in can lead past all dates: it then stays
//! where it is.
static double within_dates(double step) noexcept
{
  return ossia::safe_isfinite(step) && std::abs(step) < double(time_value::infinite_min)
             ? step
             : 0.;
}

ossia::time_value
time_interval::to_local_offset(ossia::time_value offset, double factor) const noexcept
{
  if(offset.impl == 0)
    return offset;
  return ossia::time_value{int64_t(within_dates(offset.impl * std::abs(factor)))};
}

int64_t time_interval::take_step(double exact) noexcept
{
  const double want = within_dates(exact + m_date_residue);
  const double step = std::floor(want);
  m_date_residue = want - step;
  return int64_t(step);
}

int64_t time_interval::advance_for(
    ossia::time_value date, const ossia::token_request& parent_request) const noexcept
{
  return int64_t(std::floor(
      within_dates(date.impl * local_time_factor(parent_request) + m_date_residue)));
}

int64_t time_interval::take_backward_step(
    ossia::time_value date, const ossia::token_request& parent_request) noexcept
{
  double f = std::abs(local_time_factor(parent_request));
  if(f == 0.)
    f = 1.;
  return -take_step(-double(date.impl) * f);
}

const ossia::token_request& musical_slice(
    const ossia::token_request& parent, ossia::time_value offset, double length,
    ossia::token_request& storage) noexcept
{
  const double whole = double((parent.date - parent.prev_date).impl);
  const double span = parent.musical_end_position - parent.musical_start_position;
  if(whole <= 0. || span <= 0. || length < 0.)
    return parent;

  const double from = double((offset - parent.offset).impl);
  const double to = from + length;
  if(from <= 0. && to >= whole)
    return parent;

  storage = parent;
  const bool valid_sig = parent.signature.upper > 0 && parent.signature.lower > 0;
  const double quarters_in_bar
      = valid_sig ? 4. * parent.signature.upper / parent.signature.lower : 4.;
  const double base = parent.musical_start_last_signature;
  const auto last_bar = [&](double position) {
    return base + std::floor((position - base) / quarters_in_bar) * quarters_in_bar;
  };

  if(from > 0.)
  {
    // The dates are whole flicks, truncated: the position of a point the
    // slice starts on comes back a hair late. Lean early so that the point
    // belongs to this slice.
    storage.musical_start_position
        = parent.musical_start_position + span * (from / whole) - 1e-9;
    storage.musical_start_last_bar = std::max(
        parent.musical_start_last_bar, last_bar(storage.musical_start_position));
  }
  if(to < whole)
  {
    storage.musical_end_position = parent.musical_start_position + span * (to / whole);
    storage.musical_end_last_bar = last_bar(storage.musical_end_position);
  }
  return storage;
}

void time_interval::tick_offset(
    time_value date, ossia::time_value offset,
    const ossia::token_request& parent_request, int32_t start_sample,
    int32_t length_sample)
{
  m_tick_start_sample = start_sample;
  m_tick_length_sample = length_sample;
#if defined(OSSIA_SCENARIO_DATAFLOW)
  auto itv_node = static_cast<ossia::nodes::interval*>(node.get());
  int64_t seek_request = itv_node->seek;
  if(BOOST_UNLIKELY(seek_request >= 0))
  {
    itv_node->seek = std::numeric_limits<int64_t>::min();
    transport(time_value{seek_request});
  }
#endif

  if(BOOST_UNLIKELY(m_hasTempo && parent_request.speed != 0))
  {
    // TODO : use this formula to compute the exact date at which we must end
    // for this tick t = beat / (t0/2 + ta/2) we must find the equivalent
    // constant tempo that would make us end at the exact same date than a
    // proper linear interpolation
    // auto beat = date - m_date;
    auto t0 = tempo(m_date); // TODO check what it means if the tempo comes from outside
    // auto ta = tempo(date);

    // absolute tempo given : we negate the speed of the parent
    // todo : this should be done outside for the scenario
    double speed
        = (m_speed * speed_override() * t0 / ossia::root_tempo) / parent_request.speed;

    ossia::token_request slice;
    tick_impl(
        m_date, m_date + take_step(date.impl * speed), to_local_offset(offset, speed),
        musical_slice(parent_request, offset, double(date.impl), slice));
  }
  else
  {
    ossia::token_request slice;
    tick_impl(
        m_date, m_date + take_step(date.impl * m_speed),
        to_local_offset(offset, m_speed),
        musical_slice(parent_request, offset, double(date.impl), slice));
  }
}

void time_interval::tick_offset_speed_precomputed(
    time_value date, ossia::time_value offset,
    const ossia::token_request& parent_request, int32_t start_sample,
    int32_t length_sample)
{
  m_tick_start_sample = start_sample;
  m_tick_length_sample = length_sample;
  // date is in this interval's frame here, the slice in the parent's.
  const double f = local_time_factor(parent_request);
  ossia::token_request slice;
  tick_impl(
      m_date, m_date + date.impl, to_local_offset(offset, f),
      f > 0. ? musical_slice(parent_request, offset, double(date.impl) / f, slice)
             : parent_request);
}

time_signature time_interval::signature(
    time_value date, const ossia::token_request& parent_request) const noexcept
{
  if(m_hasSignature && !m_timeSignature.empty())
  {
    auto it = ossia::last_before(m_timeSignature, date);
    if(it != m_timeSignature.end())
    {
      return it->second;
    }
  }
  return parent_request.signature;
}

double time_interval::tempo(time_value date) const noexcept
{
#if defined(OSSIA_SCENARIO_DATAFLOW)
  float t = static_cast<ossia::nodes::interval*>(node.get())->tempo;
  if(t != ossia::nodes::interval::no_tempo)
    return t;
  return m_tempoCurve.value_at(date.impl);
#else
  return 120.;
#endif
}

double time_interval::tempo(
    time_value date, const ossia::token_request& parent_request) const noexcept
{
  // TODO tempo should be hierarchic
  if(m_hasTempo)
  {
    return tempo(date);
  }
  return parent_request.tempo;
}

uint64_t time_interval::next_creation_index() noexcept
{
  static std::atomic<uint64_t> counter{};
  return counter.fetch_add(1, std::memory_order_relaxed);
}

std::shared_ptr<time_interval> time_interval::create(
    time_interval::exec_callback callback, time_event& startEvent, time_event& endEvent,
    ossia::time_value nominal, ossia::time_value min, ossia::time_value max)
{
  auto timeInterval = std::make_shared<time_interval>(
      std::move(callback), startEvent, endEvent, nominal, min, max);

  startEvent.next_time_intervals().push_back(timeInterval);
  endEvent.previous_time_intervals().push_back(timeInterval);

  return timeInterval;
}

time_interval::time_interval(
    time_interval::exec_callback callback, time_event& startEvent, time_event& endEvent,
    ossia::time_value nominal, ossia::time_value min, ossia::time_value max)
    :
#if defined(OSSIA_SCENARIO_DATAFLOW)
    node{std::make_shared<ossia::nodes::interval>()}
    ,
#endif
    m_callback(std::move(callback))
    , m_creation_index{next_creation_index()}
    , m_start(&startEvent)
    , m_end(&endEvent)
    , m_nominal(nominal)
    , m_min(min)
    , m_max(max)
{
}

time_interval::~time_interval() = default;

void time_interval::start_and_tick()
{
  start();
  // tick_current(0_tv, {});
}

void time_interval::start()
{
  // launch the clock
  if(m_nominal <= m_offset && (m_offset <= 0_tv || m_max <= m_offset))
    return stop();

  m_runs++;
  // A fade belongs to one run.
  if(auto n = static_cast<ossia::nodes::interval*>(node.get()))
    n->clear_fade();
  const bool carried = std::exchange(m_carried, false);
  if(carried)
    m_scenes->loop();
  else if(m_scenes)
    m_scenes->start();

  // start all time processes
  for(const auto& timeProcess : get_time_processes())
  {
    if(timeProcess->enabled() && !(carried && timeProcess->follows_scenes()))
      timeProcess->start();
  }

  // set clock at a tick
  m_running = true;
  m_discontinuity = true;
  m_date = m_offset;
  m_date_residue = 0.;

  if(m_callback)
    (*m_callback)(true, m_date);
}

void time_interval::stop()
{
  m_carried = false;
  m_asked = {};
  end_run();
}

bool time_interval::stop_to_loop()
{
  m_carried = m_scenes && m_scenes->held();
  end_run();
  return m_carried;
}

void time_interval::end_run()
{
  if(m_scenes && !m_carried)
    m_scenes->stop();

  // stop all time processes
  for(const std::shared_ptr<ossia::time_process>& timeProcess : get_time_processes())
  {
    if(m_carried && timeProcess->follows_scenes())
      continue;
    if(m_parentScenes && timeProcess->follows_scenes())
      m_parentScenes->flush_deferred(*timeProcess);
    timeProcess->stop();
    if(timeProcess->node)
      timeProcess->node->request_note_release();
  }
#if defined(OSSIA_SCENARIO_DATAFLOW)
  // What they played went further through here
  if(node && !m_carried)
    node->request_note_release();
#endif

  forget_reached();
  m_offset = Zero;
  m_date = Zero;
  m_date_residue = 0.;
  m_running = false;
  if(m_callback)
    (*m_callback)(false, m_date);
}

void time_interval::enter_run()
{
  if(m_running)
    return;
  m_running = true;
  m_runs++;
#if defined(OSSIA_SCENARIO_DATAFLOW)
  // A fade belongs to one run.
  if(auto n = static_cast<ossia::nodes::interval*>(node.get()))
    n->clear_fade();
#endif
  if(m_scenes)
    m_scenes->start();
}

double time_interval::speed_in(double parent) const noexcept
{
  return m_hasTempo ? get_speed(m_date) : parent * m_speed;
}

double time_interval::moved_speed() const noexcept
{
  const double parent = seek_scope::speed();
  return speed_in(parent != 0. ? parent : m_parentSpeed);
}

void time_interval::offset(ossia::time_value date)
{
  m_asked = {};
  m_offset = date;
  m_date = date;
  m_date_residue = 0.;
  m_discontinuity = true;

  const seek_scope scope{seek_scope::keep, 0, moved_speed()};
  seek_scope::moves(*this);
  if(m_scenes)
  {
    m_scenes->seek();
    if(seek_scope::collects())
      seek_scope::add(*m_scenes, seek_scope::at(date));
  }

  const auto& processes = get_time_processes();
  const auto N = processes.size();
  if(N > 0)
  {
    // get the state of each TimeProcess at current clock position and date
    for(const auto& timeProcess : processes)
    {
      if(timeProcess->enabled())
      {
        timeProcess->offset(m_date, current_transport_info());
      }
    }
  }
  if(m_callback)
    (*m_callback)(m_running, m_date);
}

void time_interval::transport(time_value date)
{
  m_asked = {};
  m_offset = date;
  m_date = date;
  m_date_residue = 0.;
  m_discontinuity = true;

  const seek_scope scope{seek_scope::reached, 0, moved_speed()};
  seek_scope::moves(*this);
  if(m_scenes)
  {
    m_scenes->seek();
    if(seek_scope::collects())
      seek_scope::add(*m_scenes, seek_scope::at(date));
  }

  const auto& processes = get_time_processes();
  const auto N = processes.size();
  if(N > 0)
  {
    // get the state of each TimeProcess at current clock position and date
    for(const auto& timeProcess : processes)
    {
      if(timeProcess->enabled())
      {
        timeProcess->transport(m_date, current_transport_info());
      }
    }
  }
  if(m_callback)
    (*m_callback)(m_running, m_date);
}

void time_interval::loop_to(time_value date)
{
  m_offset = date;
  m_date = date;
  m_date_residue = 0.;
  m_discontinuity = true;

  const seek_scope scope{seek_scope::silent, 0, moved_speed()};
  const bool moved = m_scenes && !m_scenes->loop();
  // As the states of a scenario: the markers are of the pass that starts
  const bool marked = moved && m_scenes->has_markers();
  const auto pass = marked ? seek_scope::set_pass({0, {this, node->graph_order}})
                           : seek_scope::pass_start{};
  if(moved && seek_scope::collects())
    seek_scope::add(*m_scenes, seek_scope::at(date));

  for(const auto& timeProcess : get_time_processes())
  {
    // What it was asked before comes before
    if(m_parentScenes && timeProcess->follows_scenes())
      m_parentScenes->flush_deferred(*timeProcess);
    if(timeProcess->enabled())
      timeProcess->loop_to(date);
  }
  if(marked)
    seek_scope::set_pass(pass);
}

void time_interval::end_reached(
    ossia::time_value offset, const ossia::token_request& parent_request, int32_t sample,
    ossia::time_value end)
{
  ossia::token_request tok{
      m_date, m_date, m_nominal, offset, m_globalSpeed, m_current_signature,
      m_current_tempo};
  tok.start_sample = sample;
  tok.length_sample = sample >= 0 ? 0 : -1;
  for(const auto& p : get_time_processes())
    if(p->enabled())
      p->end_reached(tok, end);
}

void time_interval::held(const seek_frame& f)
{
  if(m_scenes)
    seek_scope::add(*m_scenes, f);
  for(const auto& p : get_time_processes())
    if(p->enabled() && p->unmuted() && !p->bypassed())
      p->held(f);
}

void time_interval::expect_tempo(
    time_value date, const ossia::token_request& parent_request) noexcept
{
  m_current_tempo = m_speed * speed_override() * tempo(date, parent_request);
}

void time_interval::set_reached(std::vector<seek_state>& states) noexcept
{
  forget_reached();
  m_reached.swap(states);
  m_reached_serial = seek_scope::serial();
}

void time_interval::send_reached(int32_t sample)
{
  if(m_reached.empty())
    return;
  // After another seek, the event which happens in this tick sends its values
  const bool last_seek = m_reached_serial == seek_scope::serial();
  ossia::state parts;
  for(const auto& reached : m_reached)
    if(const auto n = reached.state.lock())
      if(auto& writer = static_cast<nodes::state_writer&>(*n);
         last_seek || !writer.seek.sends_values)
        writer.send_reached(std::max(sample, 0), parts);
  if(!parts.empty())
    parts.launch();
  forget_reached();
}

void time_interval::forget_reached() noexcept
{
  for(const auto& reached : m_reached)
    if(const auto n = reached.state.lock())
      static_cast<nodes::state_writer&>(*n).forget_reached();
  m_reached.clear();
}

void time_interval::state(ossia::time_value from, ossia::time_value to)
{
  const auto& processes = get_time_processes();
  const auto N = processes.size();

  // We process this interval's node if we have processes,
  // but also if we have a tempo process that has been set
  // (as we need to get the input value), or something timed on it
  if(N > 0 || m_hasTempo || m_hasSignature || m_observers > 0 || m_sceneTick)
  {
    ossia::token_request tok{
        from,           to, m_nominal, m_tick_offset, m_globalSpeed, m_current_signature,
        m_current_tempo};
    tok.discontinuity = std::exchange(m_discontinuity, false);
    tok.start_sample = m_tick_start_sample;
    tok.length_sample = m_tick_length_sample;
    tok.musical_start_last_signature = this->m_musical_start_last_signature;
    tok.musical_start_last_bar = this->m_musical_start_last_bar;
    tok.musical_start_position = this->m_musical_start_position;
    tok.musical_end_last_bar = this->m_musical_end_last_bar;
    tok.musical_end_position = this->m_musical_end_position;

#if defined(OSSIA_SCENARIO_DATAFLOW)
    node->request(tok);
#endif
    if(tok.discontinuity) [[unlikely]]
      send_reached(tok.start_sample);

    if(m_sceneTick) [[unlikely]]
    {
      state_with_scenes(tok);
      return;
    }

    // get the state of each TimeProcess at current clock position and date
    for(const std::shared_ptr<ossia::time_process>& timeProcess : processes)
    {
      time_process& p = *timeProcess;
      if(p.enabled())
      {
#if defined(OSSIA_EXECUTION_LOG)
        auto log = g_exec_log.process_state(p.node->label());
        const auto mts = 48000. / ossia::flicks_per_second<double>;
        if(tok.physical_write_duration(mts) > 5000)
        {
          std::raise(SIGTRAP);
        }
#endif
        p.state(tok);
      }
    }
  }
}

void time_interval::state_with_scenes(const ossia::token_request& tok)
{
  if(m_scenes)
    m_scenes->begin_tick(tok);

  for(const std::shared_ptr<ossia::time_process>& p : m_processes)
    if(p->enabled() && !p->follows_scenes())
      p->state(tok);

  if(m_scenes)
    m_scenes->advance(tok);

  for(const std::shared_ptr<ossia::time_process>& p : m_processes)
  {
    if(!p->enabled() || !p->follows_scenes())
      continue;
    if(!m_scenes && m_parentScenes)
      m_parentScenes->defer(*p, tok);
    else
      p->state(tok);
  }

  if(m_scenes)
  {
    m_scenes->run_deferred();
    m_scenes->write_followers(tok);
    m_scenes->send_states(tok);
  }
}

void time_interval::set_scene_clock(std::shared_ptr<ossia::scene_clock> clock) noexcept
{
  m_scenes = std::move(clock);
  update_scene_tick();
}

void time_interval::update_scene_tick() noexcept
{
  m_sceneTick = m_scenes || ossia::any_of(m_processes, [](const auto& p) {
    return p->follows_scenes();
  });
}

void time_interval::pause()
{
  // pause all time processes
  for(const auto& timeProcess : get_time_processes())
  {
    timeProcess->pause();
  }
}

void time_interval::resume()
{
  // resume all time processes
  for(const auto& timeProcess : get_time_processes())
  {
    timeProcess->resume();
  }
}

void time_interval::set_callback(time_interval::exec_callback cb)
{
  if(cb)
    m_callback = std::move(*cb);
  else
    m_callback = {};
}

void time_interval::set_callback(smallfun::function<void(bool, time_value), 32> cb)
{
  m_callback = std::move(cb);
}

time_interval& time_interval::set_nominal_duration(ossia::time_value durationNominal)
{
  m_nominal = durationNominal;

  if(m_nominal < m_min)
    set_min_duration(m_nominal);

  if(m_nominal > m_max)
    set_max_duration(m_nominal);

  if(!m_max.infinite() && m_date > m_max)
    m_date = m_max;

  return *this;
}

time_interval& time_interval::set_min_duration(ossia::time_value durationMin)
{
  m_min = durationMin;

  if(m_min > m_nominal)
    set_nominal_duration(m_min);

  return *this;
}

time_interval& time_interval::set_max_duration(ossia::time_value durationMax)
{
  m_max = durationMax;

  if(durationMax < m_nominal)
    set_nominal_duration(m_max);

  return *this;
}

template <typename Intervals>
static void move_interval(const time_interval& itv, Intervals& from, Intervals& to)
{
  const auto it = ossia::find_if(from, [&](const auto& p) { return p.get() == &itv; });
  if(it != from.end())
  {
    // An interval which comes back is where it was
    const auto pos = ossia::find_if(
        to, [&](const auto& p) { return p->creation_index() > itv.creation_index(); });
    to.insert(pos, std::move(*it));
    from.erase(it);
  }
}

time_event::status time_interval::get_start_status() const noexcept
{
  return m_start_status.value_or(m_start->get_status());
}

void time_interval::set_start_event(time_event& ev)
{
  if(&ev == m_start)
    return;
  const auto status = get_start_status();
  move_interval(*this, m_start->next_time_intervals(), ev.next_time_intervals());
  m_start = &ev;
  m_start_status.reset();
  if(status != ev.get_status())
    m_start_status = status;
}

void time_interval::set_end_event(time_event& ev)
{
  if(&ev == m_end)
    return;
  move_interval(*this, m_end->previous_time_intervals(), ev.previous_time_intervals());
  m_end = &ev;
}

void time_interval::add_time_process(std::shared_ptr<time_process> timeProcess)
{
  if(!timeProcess)
    return;

  // todo what if the interval started
  if(m_running)
  {
    timeProcess->start();
    if(m_date != 0_tv)
    {
      timeProcess->transport(m_date, current_transport_info());
    }
  }

#if defined(OSSIA_SCENARIO_DATAFLOW)
  if(node->muted())
    timeProcess->mute_from_parent(true);
  if(node->bypassed())
    timeProcess->bypass_from_parent(true);
#endif

  // store a TimeProcess if it is not already stored
  if(find(m_processes, timeProcess) == m_processes.end())
  {
    m_sceneTick |= timeProcess->follows_scenes();
    m_processes.push_back(std::move(timeProcess));
  }
}

void time_interval::remove_time_process(time_process* timeProcess)
{
  auto it = find_if(
      m_processes, [=](const auto& other) { return other.get() == timeProcess; });
  if(it != m_processes.end())
  {
    if(m_parentScenes)
      m_parentScenes->flush_deferred(*timeProcess);
    m_processes.erase(it);
    update_scene_tick();
  }
}

void time_interval::reserve_processes(std::size_t sz)
{
  m_processes.reserve(sz);
}

void time_interval::cleanup()
{
  m_processes.clear();
  update_scene_tick();
}

void time_interval::mute(bool m)
{
  m_self_muted = m;
  const bool muted = m_self_muted || m_parent_muted;
#if defined(OSSIA_SCENARIO_DATAFLOW)
  node->set_mute(muted);
#endif
  for(auto& p : get_time_processes())
  {
    p->mute_from_parent(muted);
  }
}

void time_interval::mute_from_parent(bool m)
{
  m_parent_muted = m;
  mute(m_self_muted);
}

void time_interval::bypass_from_parent(bool b)
{
#if defined(OSSIA_SCENARIO_DATAFLOW)
  node->set_bypass(b);
  for(auto& p : get_time_processes())
    p->bypass_from_parent(b);
#endif
}

#if defined(OSSIA_SCENARIO_DATAFLOW)
void time_interval::set_tempo_curve(std::optional<tempo_curve> curve)
{
  m_hasTempo = bool(curve);
  if(m_hasTempo)
  {
    m_tempoCurve = *std::move(curve);
    auto n = static_cast<ossia::nodes::interval*>(node.get());
    n->add_clock_inlets();
  }
  else
  {
    m_tempoCurve.reset();
  }
}
#endif

void time_interval::set_time_signature_map(std::optional<time_signature_map> map)
{
  m_hasSignature = bool(map);
  if(map)
    m_timeSignature = *std::move(map);
}

void time_interval::set_quarter_duration(double tu)
{
  m_quarter_duration = tu;
}
}
