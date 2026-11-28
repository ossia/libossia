#include "midi_clock.hpp"

#include <algorithm>

namespace ossia::sync
{

std::array<uint8_t, 3> song_position_pointer(double quarters) noexcept
{
  const int s = std::clamp(int(std::floor(quarters * 4. + 1e-9)), 0, 16383);
  return {midi_song_position, uint8_t(s & 0x7F), uint8_t((s >> 7) & 0x7F)};
}

void midi_clock_decoder::tick(double seconds) noexcept
{
  if(m_last_tick >= 0.)
  {
    const double dt = seconds - m_last_tick;
    if(dt > 0. && dt < 1.)
    {
      const int n = std::clamp(window, 1, max_window);
      if(m_intervals == 0)
        m_window_size = 0;
      m_window[m_window_head] = dt;
      m_window_head = (m_window_head + 1) % max_window;
      m_window_size = std::min(m_window_size + 1, max_window);
      double sum = 0.;
      const int count = std::min(m_window_size, n);
      for(int i = 1; i <= count; i++)
        sum += m_window[(m_window_head - i + max_window) % max_window];
      const double instant = 60. / (sum / count * midi_clock_ppq);
      if(m_intervals == 0 && snap_first)
        m_tempo = instant;
      else
        m_tempo += smoothing * (instant - m_tempo);
      m_intervals++;
    }
    else
    {
      m_intervals = 0;
    }
  }
  m_last_tick = seconds;

  if(!m_playing)
    return;
  // The tick right after Start or Continue is the downbeat itself
  if(m_skip_first)
  {
    m_skip_first = false;
    return;
  }
  m_ticks++;
}

void midi_clock_decoder::start() noexcept
{
  m_quarters = 0.;
  m_ticks = 0;
  m_playing = true;
  m_skip_first = true;
}

void midi_clock_decoder::stop() noexcept
{
  m_playing = false;
}

void midi_clock_decoder::resume() noexcept
{
  m_playing = true;
  m_skip_first = true;
}

void midi_clock_decoder::song_position(double quarters) noexcept
{
  m_quarters = quarters;
  m_ticks = 0;
}

bool midi_clock_decoder::message(const uint8_t* b, int size, double seconds) noexcept
{
  if(size <= 0)
    return false;
  switch(b[0])
  {
    case midi_clock_tick:
      tick(seconds);
      return true;
    case midi_start:
      start();
      return true;
    case midi_continue:
      resume();
      return true;
    case midi_stop:
      stop();
      return true;
    case midi_song_position:
      if(size >= 3)
      {
        song_position(song_position_quarters(b[1], b[2]));
        return true;
      }
      return false;
    default:
      return false;
  }
}

}
