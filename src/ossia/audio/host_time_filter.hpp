#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace ossia
{

/**
 * Estimates the host time of a sample position from noisy readings of the
 * clock taken at callback time: a least-squares line through the last N
 * (sample, time) pairs. The callbacks' scheduling jitter averages out, the
 * slope follows the card's actual rate. Real-time safe.
 */
class host_time_filter
{
public:
  static constexpr int size = 512;

  void reset() noexcept { m_count = 0; m_index = 0; }

  //! Adds a reading and returns the filtered time for that sample position.
  int64_t sample(int64_t sample_position, int64_t host_ns) noexcept
  {
    if(m_count > 0)
    {
      const auto& last = m_points[(m_index + size - 1) % size];
      if(sample_position < last.x)
        reset();
    }
    if(m_count == 0)
    {
      m_x0 = sample_position;
      m_y0 = host_ns;
    }

    m_points[m_index] = {double(sample_position - m_x0), double(host_ns - m_y0)};
    m_index = (m_index + 1) % size;
    if(m_count < size)
      m_count++;

    if(m_count < 2)
      return host_ns;

    double mx = 0., my = 0.;
    for(int i = 0; i < m_count; i++)
    {
      mx += m_points[i].x;
      my += m_points[i].y;
    }
    mx /= m_count;
    my /= m_count;
    double sxx = 0., sxy = 0.;
    for(int i = 0; i < m_count; i++)
    {
      const double dx = m_points[i].x - mx;
      sxx += dx * dx;
      sxy += dx * (m_points[i].y - my);
    }
    if(sxx == 0.)
      return host_ns;
    const double slope = sxy / sxx;
    const double x = double(sample_position - m_x0);
    const int64_t estimate = m_y0 + int64_t(my + slope * (x - mx));

    const auto& prev = m_points[(m_index + size - 2) % size];
    const double buffer_ns = (x - prev.x) * slope;
    const double tolerance = std::max(20e6, buffer_ns);
    if(std::abs(double(estimate - host_ns)) > tolerance)
    {
      reset();
      return sample(sample_position, host_ns);
    }
    return estimate;
  }

private:
  struct point
  {
    double x{}, y{};
  };
  std::array<point, size> m_points{};
  int m_count{};
  int m_index{};
  int64_t m_x0{};
  int64_t m_y0{};
};

}
