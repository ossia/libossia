#include "timecode_synchronizer.hpp"

#include <algorithm>
#include <cmath>

namespace ossia::sync
{

void timecode_synchronizer::prepare(double rate, int min_frames)
{
  const double ticks_per_window = 2.0 * rate / std::max(min_frames, 1);
  m_history.assign(std::size_t(std::ceil(ticks_per_window)) + 2, entry{});
  m_head = 0;
  m_size = 0;
}

void timecode_synchronizer::history_push(entry e) noexcept
{
  if(m_history.empty())
    return;
  if(m_size == m_history.size())
    history_pop_front();
  m_history[(m_head + m_size) % m_history.size()] = e;
  m_size++;
}

void timecode_synchronizer::history_pop_front() noexcept
{
  m_head = (m_head + 1) % m_history.size();
  m_size--;
}

auto timecode_synchronizer::update(double delta_time, const input& in) noexcept -> output
{
  output out;
  m_system_time += delta_time;

  if(!m_initialized)
  {
    initialize(in, out);
    out.speed = m_current_speed;
    out.timecode = m_current_position;
    out.estimated_speed = m_derived_speed;
    return out;
  }

  m_current_position += m_current_speed * delta_time;

  bool has_valid_input = false;
  switch(opts.mode)
  {
    case sync_mode::speed:
      has_valid_input = process_speed_only(in);
      break;
    case sync_mode::timecode:
      has_valid_input = process_timecode_only(in, out);
      break;
    case sync_mode::both:
      has_valid_input = process_timecode_and_speed(in, out);
      break;
  }

  if(!has_valid_input)
    process_invalid_input(delta_time);
  else if(in.exact_speed && in.speed_valid && opts.mode != sync_mode::timecode)
    m_current_speed += in.speed - m_base_speed;
  if(has_valid_input && in.speed_valid)
    m_base_speed = in.speed;

  m_current_speed
      = opts.smoothing * m_current_speed + (1.0 - opts.smoothing) * m_target_speed;

  out.speed = m_current_speed;
  out.estimated_speed = m_derived_speed;
  return out;
}

void timecode_synchronizer::reset() noexcept
{
  m_current_position = 0.0;
  m_current_speed = 0.0;
  m_target_speed = 0.0;
  m_base_speed = 0.0;
  m_derived_speed = 1.0;
  m_last_valid_input_time = 0.0;
  m_position_error = 0.0;
  m_initialized = false;
  m_in_dead_reckoning = false;
  m_system_time = 0.0;
  m_head = 0;
  m_size = 0;
  m_last_timecode_value = 0.0;
  m_last_timecode_time = 0.0;
  m_has_last_timecode = false;
}

void timecode_synchronizer::resync(double position) noexcept
{
  m_current_position = position;
  m_position_error = 0.0;
}

void timecode_synchronizer::initialize(const input& in, output&) noexcept
{
  if(!in.valid)
    return;

  m_current_position = in.timecode;
  switch(opts.mode)
  {
    case sync_mode::speed:
      m_current_speed = in.speed;
      m_target_speed = in.speed;
      break;
    case sync_mode::timecode:
      m_current_speed = 1.0;
      m_target_speed = 1.0;
      m_last_timecode_value = m_current_position;
      m_last_timecode_time = m_system_time;
      m_has_last_timecode = true;
      break;
    case sync_mode::both:
      m_current_speed = in.speed;
      m_target_speed = in.speed;
      break;
  }
  m_base_speed = in.speed;
  m_initialized = true;
}

bool timecode_synchronizer::process_speed_only(const input& in) noexcept
{
  if(!in.valid)
    return false;

  m_target_speed = in.speed;
  m_last_valid_input_time = 0.0;
  m_in_dead_reckoning = false;
  return true;
}

bool timecode_synchronizer::process_timecode_only(const input& in, output& out) noexcept
{
  if(!in.valid)
    return false;

  const double current_timecode = in.timecode;
  history_push({current_timecode, m_system_time});
  while(!history_empty()
        && (m_system_time - history_front().time) > opts.estimation_window)
    history_pop_front();

  if(m_size >= 2)
  {
    const double estimated = estimate_speed_from_history();
    m_derived_speed = opts.filter_strength * m_derived_speed
                      + (1.0 - opts.filter_strength) * estimated;

    const double position_error = current_timecode - m_current_position;
    if(std::abs(position_error) > opts.jump_threshold)
    {
      m_current_position = current_timecode;
      out.timecode = m_current_position;
      m_target_speed = m_derived_speed;
      m_position_error = 0.0;
    }
    else
    {
      const double base_speed = m_derived_speed;
      double correction = opts.jam_sync ? 0.0 : position_error / opts.correction_time_constant;
      const double max_correction = opts.max_speed_correction * std::abs(base_speed);
      correction = std::clamp(correction, -max_correction, max_correction);
      m_target_speed = base_speed + correction;
      m_position_error = position_error;
    }
  }
  else if(m_has_last_timecode)
  {
    const double time_diff = m_system_time - m_last_timecode_time;
    if(time_diff > 0.001)
    {
      const double timecode_diff = current_timecode - m_last_timecode_value;
      m_derived_speed = timecode_diff / time_diff;
      m_target_speed = m_derived_speed;
    }
  }

  m_last_timecode_value = current_timecode;
  m_last_timecode_time = m_system_time;
  m_has_last_timecode = true;
  m_last_valid_input_time = 0.0;
  m_in_dead_reckoning = false;
  return true;
}

bool timecode_synchronizer::process_timecode_and_speed(
    const input& in, output& out) noexcept
{
  if(!in.valid)
  {
    if(in.speed_valid)
    {
      m_target_speed = in.speed;
      m_last_valid_input_time = 0.0;
      return true;
    }
    return false;
  }

  const double new_error = in.timecode - m_current_position;
  const bool stopped = m_target_speed == 0. && std::abs(m_current_speed) < 1e-3;
  if(opts.immediate_transport && (in.speed == 0. || (stopped && !opts.jam_sync)))
  {
    if(in.speed != 0. || std::abs(new_error) > opts.jump_threshold)
    {
      m_current_position = in.timecode;
      out.timecode = m_current_position;
    }
    m_target_speed = in.speed;
    m_current_speed = in.speed;
    m_base_speed = in.speed;
    m_position_error = 0.0;
  }
  else if(std::abs(new_error) > opts.jump_threshold)
  {
    m_current_position = in.timecode;
    out.timecode = m_current_position;
    m_target_speed = in.speed;
    m_position_error = 0.0;
  }
  else
  {
    const double base_speed = in.speed;
    double correction = opts.jam_sync ? 0.0 : new_error / opts.correction_time_constant;
    if(base_speed >= 0)
      correction = std::clamp(
          correction, -opts.max_speed_correction * base_speed,
          opts.max_speed_correction * base_speed);
    else
      correction = std::clamp(
          correction, opts.max_speed_correction * base_speed,
          -opts.max_speed_correction * base_speed);
    m_target_speed = base_speed + correction;
    m_position_error = new_error;
  }

  m_last_valid_input_time = 0.0;
  m_in_dead_reckoning = false;
  return true;
}

void timecode_synchronizer::process_invalid_input(double delta_time) noexcept
{
  m_last_valid_input_time += delta_time;

  switch(opts.if_no_sync)
  {
    case no_sync::zero:
      m_target_speed = 0.0;
      if(opts.immediate_transport)
        m_current_speed = 0.0;
      m_in_dead_reckoning = true;
      break;
    case no_sync::stall:
      if(m_last_valid_input_time > opts.dead_reckoning_timeout)
      {
        m_target_speed = 0.0;
        if(opts.immediate_transport)
          m_current_speed = 0.0;
        m_in_dead_reckoning = true;
      }
      break;
    case no_sync::keep_speed:
      m_in_dead_reckoning = true;
      break;
  }
}

double timecode_synchronizer::estimate_speed_from_history() const noexcept
{
  if(m_size < 2)
    return 1.0;

  double sum_t = 0.0, sum_tc = 0.0, sum_t2 = 0.0, sum_ttc = 0.0;
  const double t0 = history_front().time;
  for(std::size_t i = 0; i < m_size; i++)
  {
    const auto& e = m_history[(m_head + i) % m_history.size()];
    const double t = e.time - t0;
    const double tc = e.timecode;
    sum_t += t;
    sum_tc += tc;
    sum_t2 += t * t;
    sum_ttc += t * tc;
  }

  const double n = double(m_size);
  const double denominator = n * sum_t2 - sum_t * sum_t;
  if(std::abs(denominator) < 1e-9)
    return m_derived_speed;

  const double speed = (n * sum_ttc - sum_t * sum_tc) / denominator;
  return std::clamp(speed, -10.0, 10.0);
}

}
