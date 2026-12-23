#include "follower.hpp"

#include <ossia/detail/flicks.hpp>
#include <ossia/editor/scenario/time_interval.hpp>

#include <cmath>

namespace ossia::sync
{
double own_tempo(const ossia::time_interval& itv) noexcept
{
  if(itv.has_tempo_curve())
    return itv.tempo_at(itv.get_date());
  const double rate = itv.get_internal_speed() * itv.drive_speed();
  const double t = itv.current_transport_info().current_tempo;
  if(rate == 0. || t <= 0.)
    return ossia::root_tempo;
  return t / rate;
}

void follower::attach(ossia::time_interval& itv) noexcept
{
  itv.set_driven(true);
  itv.set_drive_speed(0.);
  m_sync.reset();
  m_relocations = itv.relocations();
  m_speed = 0.;
}

void follower::detach(ossia::time_interval& itv) noexcept
{
  itv.set_driven(false);
}

double follower::local_position(
    const ossia::time_interval& itv, bool musical, double tempo) const noexcept
{
  if(musical)
    return itv.quarters() * 60. / tempo;
  return itv.physical_seconds(itv.get_date());
}

void follower::locate(
    ossia::time_interval& itv, bool musical, double tempo, double position) noexcept
{
  if(musical)
  {
    const double target = position * tempo / 60. * itv.quarter_duration();
    itv.transport(ossia::time_value{int64_t(std::max(target, 0.))});
  }
  else
  {
    itv.transport(itv.date_at_physical(position));
  }
  m_relocations = itv.relocations();
  if(const double here = local_position(itv, musical, tempo); std::abs(here - position) > 1e-6)
    m_sync.resync(here);
}

void follower::apply_rate(ossia::time_interval& itv, double rate) noexcept
{
  m_speed = rate;
  double base = itv.get_internal_speed();
  if(!itv.has_tempo_curve())
    base *= itv.get_parent_speed();
  itv.set_drive_speed(base != 0. ? rate / base : 0.);
}

chase_state follower::update_locked(
    ossia::time_interval& itv, const source_sample& src, const tick_info& tick) noexcept
{
  m_relocations = itv.relocations();
  const bool fresh
      = src.valid && double(tick.host_ns - src.host_ns) * 1e-9 < options.stale_after;
  if(!fresh)
  {
    apply_rate(itv, 0.);
    return chase_state::waiting;
  }
  const double pos = src.position_at(tick.host_ns) + options.offset;
  const double sample = tick.rate > 0. ? 1. / tick.rate : 1e-6;
  if(std::abs(pos - local_position(itv, false, 1.)) > sample)
    locate(itv, false, 1., pos);
  apply_rate(itv, src.running ? 1. : 0.);
  return src.running ? chase_state::locked : chase_state::stopped;
}

follower::follower()
{
  m_sync.prepare(96000., 32);
}

chase_state follower::update(
    ossia::time_interval& itv, const source_sample& src, const tick_info& tick) noexcept
{
  if(tick.rate > 0. && tick.rate != m_prepared_rate)
  {
    m_sync.reset();
    m_prepared_rate = tick.rate;
  }
  m_sync.opts = options.sync;
  m_sync.opts.immediate_transport = true;

  const bool musical = src.domain == time_domain::quarters;
  const double tempo = musical ? own_tempo(itv) : 1.;

  if(itv.relocations() != m_relocations)
  {
    m_relocations = itv.relocations();
    if(m_sync.initialized())
      m_sync.resync(local_position(itv, musical, tempo));
  }

  if(src.engine_locked && !musical)
    return update_locked(itv, src, tick);

  const bool phase_only = src.wrap > 0.;
  const bool recent
      = src.valid && double(tick.host_ns - src.host_ns) * 1e-9 < options.stale_after;
  if(phase_only && recent && !src.running)
  {
    apply_rate(itv, 0.);
    return chase_state::stopped;
  }
  const bool fresh = recent && (src.running || !phase_only);

  timecode_synchronizer::input in;
  if(fresh)
  {
    double pos = src.position_at(tick.host_ns) + options.offset;
    if(musical && phase_only)
    {
      const double reference = m_sync.initialized()
                                   ? m_sync.position() * tempo / 60.
                                   : itv.quarters();
      pos = reference + std::remainder(pos - reference, src.wrap);
      if(!m_sync.initialized() && pos < 0.)
      {
        apply_rate(itv, 0.);
        return chase_state::waiting;
      }
    }
    in.timecode = musical ? pos * 60. / tempo : pos;
    in.speed = !src.running ? 0. : musical ? src.tempo / tempo : src.speed;
    in.valid = true;
    in.speed_valid = true;
    in.exact_speed = src.exact_speed;
  }

  const double dt = tick.rate > 0. ? tick.frames / tick.rate : 0.;
  const auto out = m_sync.update(dt, in);

  if(!m_sync.initialized())
  {
    apply_rate(itv, 0.);
    return chase_state::waiting;
  }

  if(out.timecode)
  {
    locate(itv, musical, tempo, *out.timecode);
  }
  else if(fresh && !src.running)
  {
    const double here = local_position(itv, musical, tempo);
    if(std::abs(in.timecode - here) > 1e-6)
    {
      locate(itv, musical, tempo, in.timecode);
      m_sync.resync(in.timecode);
    }
  }

  const bool still = !fresh && std::abs(out.speed) <= 1e-3;
  apply_rate(itv, still ? 0. : out.speed);

  if(fresh)
    return src.running ? chase_state::locked : chase_state::stopped;
  return still ? chase_state::stopped : chase_state::freewheel;
}

}
