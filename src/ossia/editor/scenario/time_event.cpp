// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/editor/exceptions.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/editor/scenario/time_event.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
#include <ossia/editor/scenario/time_process.hpp>
#include <ossia/editor/scenario/time_sync.hpp>

#include <iterator>

namespace ossia
{
time_event::time_event(
    time_event::exec_callback callback, time_sync& aTimeSync,
    expression_ptr anExpression)
    : m_callback(callback)
    , m_timesync(&aTimeSync)
    , m_status(time_event::status::NONE)
    , m_expression(std::move(anExpression))
{
  m_previous_time_intervals.reserve(4);
  m_next_time_intervals.reserve(4);
  if(!m_expression)
    m_expression = ossia::expressions::make_expression_true();
}

time_event::~time_event() = default;

void time_event::set_callback(time_event::exec_callback callback)
{
  m_callback = callback;
}

void time_event::add_time_process(std::shared_ptr<time_process> timeProcess)
{
  if(!timeProcess)
    return;

  // store a TimeProcess if it is not already stored
  if(find(m_processes, timeProcess) == m_processes.end())
  {
    if(m_timesync->muted())
      timeProcess->mute_from_parent(true);
    m_processes.push_back(std::move(timeProcess));
  }
}

void time_event::remove_time_process(time_process* timeProcess)
{
  auto it = find_if(
      m_processes, [=](const auto& other) { return other.get() == timeProcess; });
  if(it != m_processes.end())
  {
    m_processes.erase(it);
  }
}

void time_event::tick(
    ossia::time_value date, ossia::time_value offset, double speed, int32_t sample,
    int32_t left)
{
  ossia::token_request tok{0_tv, date, 0_tv, offset, speed, {}, {}};
  if(sample >= 0)
  {
    tok.start_sample = sample;
    tok.length_sample = left;
  }
  for(auto& proc : m_processes)
  {
    proc->start();
    proc->state(tok);
    proc->stop();
    if(proc->node)
      proc->node->request_note_release();
  }
}
void time_event::set_time_sync(time_sync& ts)
{
  m_timesync = &ts;
}

const expression& time_event::get_expression() const
{
  return *m_expression;
}

time_event& time_event::set_expression(expression_ptr exp)
{
  assert(exp);

  m_expression = std::move(exp);

  return *this;
}

time_event::offset_behavior time_event::get_offset_behavior() const
{
  return m_offset;
}

time_event& time_event::set_offset_behavior(offset_behavior b)
{
  m_offset = b;
  return *this;
}

bool time_event::holds() const
{
  // update any Destination value into the expression
  expressions::update(*m_expression);
  return expressions::evaluate(*m_expression);
}

time_event::status time_event::get_offset_status() const
{
  switch(m_offset)
  {
    case offset_behavior::EXPRESSION_TRUE:
      return status::HAPPENED;
    case offset_behavior::EXPRESSION_FALSE:
      return status::DISPOSED;
    case offset_behavior::EXPRESSION:
      return expressions::evaluate(*m_expression) ? status::HAPPENED : status::DISPOSED;
    default:
      return status::NONE;
  }
}

void time_event::change_status(status status) noexcept
{
  m_status = status;
  for(const auto& itv : m_next_time_intervals)
    itv->m_start_status.reset();
}

void time_event::set_status(status status)
{
  change_status(status);
  if(m_callback)
    (m_callback)(m_status);
}

void time_event::reset()
{
  set_status(status::NONE);
}

time_event::storage::storage(std::size_t p, std::size_t intervals)
{
  processes.reserve(p);
  previous_time_intervals.reserve(intervals);
  next_time_intervals.reserve(intervals);
}

void time_event::exchange_storage(storage& other) noexcept
{
  const auto exchange = [](auto& own, auto& larger) {
    if(larger.capacity() <= own.capacity())
      return;
    // Moves only: swapping the inline storage of small vectors can allocate
    auto previous = std::move(own);
    larger.assign(
        std::make_move_iterator(previous.begin()),
        std::make_move_iterator(previous.end()));
    previous.clear();
    own = std::move(larger);
    larger = std::move(previous);
  };
  exchange(m_processes, other.processes);
  exchange(m_previous_time_intervals, other.previous_time_intervals);
  exchange(m_next_time_intervals, other.next_time_intervals);
}

void time_event::cleanup()
{
  set_callback({});
  m_previous_time_intervals.clear();
  m_next_time_intervals.clear();
}

void time_event::mute(bool m)
{
  for(auto& p : get_time_processes())
  {
    p->mute_from_parent(m);
  }
}
}
