// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include <csignal>
#include <utility>

namespace ossia
{

time_sync_callback::~time_sync_callback() = default;
void time_sync_callback::triggered() { }
void time_sync_callback::entered_evaluation() { }
void time_sync_callback::entered_triggering() { }
void time_sync_callback::trigger_date_fixed(ossia::time_value) { }
void time_sync_callback::left_evaluation() { }
void time_sync_callback::finished_evaluation(bool) { }

played_buffer& this_buffer() noexcept
{
  static constinit thread_local played_buffer buffer;
  return buffer;
}

uint64_t time_sync::next_creation_index() noexcept
{
  static std::atomic<uint64_t> counter{};
  return counter.fetch_add(1, std::memory_order_relaxed);
}

time_sync::time_sync()
    : m_expression(expressions::make_expression_true())
    , m_status{status::NOT_DONE}
    , m_start{}
    , m_observe{}
    , m_evaluating{}
    , m_muted{}
    , m_autotrigger{}
    , m_is_being_triggered{}
    , m_latch{}
{
  m_timeEvents.reserve(4);
}

time_sync::~time_sync()
{
  callbacks.clear();
}

time_value time_sync::get_date() const noexcept
{
  // compute the date from each first previous time interval
  // ignoring zero duration time interval
  if(!get_time_events().empty())
  {
    for(auto& timeEvent : get_time_events())
    {
      auto& prev = timeEvent->previous_time_intervals();
      if(!prev.empty())
      {
        auto& prev_itv = *prev[0];
        if(!prev_itv.graphal)
          return prev_itv.get_nominal_duration()
                 + prev_itv.get_start_event().get_time_sync().get_date();
      }
    }
  }

  return Zero;
}

const expression& time_sync::get_expression() const noexcept
{
  return *m_expression;
}

time_sync& time_sync::set_expression(expression_ptr exp) noexcept
{
  assert(exp);
  if(m_callback)
  {
    expressions::remove_callback(*m_expression, *m_callback);
    m_callback = std::nullopt;
  }
  m_observe = false;
  m_expression = std::move(exp);
  return *this;
}

time_sync::iterator
time_sync::insert(time_sync::const_iterator pos, std::shared_ptr<time_event> ev)
{
  if(m_muted)
    ev->mute(true);
  return m_timeEvents.insert(pos, std::move(ev));
}

void time_sync::remove(const std::shared_ptr<time_event>& e)
{
  remove_one(m_timeEvents, e);
}

time_sync::iterator time_sync::emplace(
    const_iterator pos, time_event::exec_callback callback, ossia::expression_ptr exp)
{
  return insert(pos, std::make_shared<time_event>(callback, *this, std::move(exp)));
}

bool time_sync::is_evaluating() const noexcept
{
  return m_evaluating;
}

bool time_sync::has_trigger() const noexcept
{
  return m_expression && !is_expression_true(*m_expression);
}

void time_sync::enter_evaluation() noexcept
{
  if(m_evaluating)
    return;
  m_evaluating = true;
  if(!m_latch)
    end_trigger_request();
  callbacks.entered_evaluation();
}

void time_sync::leave_evaluation() noexcept
{
  if(!m_evaluating)
    return;
  m_evaluating = false;
  if(!m_latch)
    end_trigger_request();
  callbacks.left_evaluation();
}

bool time_sync::is_asked()
{
  if(!has_trigger_date() && !is_being_triggered())
  {
    const auto [buffer, later_part] = this_buffer();
    if(std::exchange(m_evaluated_in, buffer) == buffer && later_part)
      return false;

    // update the expression one time, then observe and evaluate it
    if(!is_observing_expression())
      expressions::update(*m_expression);

    observe_expression(true);

    if(trigger_request)
      end_trigger_request();
    else if(!expressions::evaluate(*m_expression))
      return false;
  }

  // at this point we can assume we are going to trigger.
  set_is_being_triggered(true);
  return true;
}

void time_sync::finish_evaluation(bool maximal_duration_reached)
{
  // stop expression observation now the TimeSync has been processed
  observe_expression(false);

  // notify observers
  callbacks.triggered();

  m_evaluating = false;
  callbacks.finished_evaluation(maximal_duration_reached);
  m_status = maximal_duration_reached ? status::DONE_MAX_REACHED : status::DONE_TRIGGERED;
}

void time_sync::start_trigger_request() noexcept
{
  if(!trigger_request)
  {
    trigger_request = true;
  }
}

void time_sync::end_trigger_request() noexcept
{
  trigger_request = false;
}

bool time_sync::is_autotrigger() const noexcept
{
  return m_autotrigger;
}

void time_sync::set_autotrigger(bool a) noexcept
{
  m_autotrigger = a;
}

bool time_sync::is_start() const noexcept
{
  return m_start;
}

void time_sync::set_start(bool a) noexcept
{
  m_start = a;
}

bool time_sync::is_observing_expression() const noexcept
{
  return m_observe;
}

void time_sync::observe_expression(bool observe)
{
  // start expression observation; dummy callback used.
  // Do not remove it : else the expressions will stop listening.
  return observe_expression(observe, [](bool) { });
}

void time_sync::observe_expression_impl(
    bool observe, ossia::expressions::expression_result_callback cb)
{
  if(observe != m_observe)
  {
    bool wasObserving = m_observe;
    m_observe = observe;

    if(m_observe)
    {
      if(m_callback)
      {
        ossia::logger().error("Warning: time_sync can only have one callback\n");
        expressions::remove_callback(*m_expression, *m_callback);
      }
      m_callback = expressions::add_callback(*m_expression, std::move(cb));
    }
    else
    {
      // stop expression observation
      if(wasObserving && m_callback)
      {
        expressions::remove_callback(*m_expression, *m_callback);
        m_callback = std::nullopt;
      }
    }
  }
}

void time_sync::reset()
{
  if(m_expression)
  {
    if(m_callback)
    {
      expressions::remove_callback(*m_expression, *m_callback);
      m_callback = std::nullopt;
    }
    expressions::reset(*m_expression);
  }

  for(auto& timeEvent : m_timeEvents)
  {
    timeEvent->reset();
  }

  m_trigger_date = Infinite;
  m_status = status::NOT_DONE;
  m_observe = false;
  m_evaluating = false;
  m_is_being_triggered = false;
}

void time_sync::cleanup()
{
  for(auto& timeevent : m_timeEvents)
    timeevent->cleanup();

  m_timeEvents.clear();
  callbacks.clear();
}

void time_sync::mute(bool m)
{
  if(m != m_muted)
  {
    m_muted = m;
    for(const auto& e : get_time_events())
      e->mute(m);
  }
}

void time_sync::set_is_being_triggered(bool v) noexcept
{
  if(m_is_being_triggered != v)
  {
    m_is_being_triggered = v;
    if(v)
    {
      callbacks.entered_triggering();
    }
  }
  if(!v)
  {
    m_trigger_date = Infinite;
    trigger_request = false;
  }
}
}
