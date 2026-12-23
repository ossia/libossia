#include "smpte.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>

namespace ossia::sync
{
namespace
{
constexpr int64_t frames_per_day(frame_rate r) noexcept
{
  const int64_t nominal = nominal_fps(r);
  const int64_t d = dropped_frames(r);
  return 24 * (6 * (10 * 60 * nominal - 9 * d));
}
}

int64_t to_frame_count(const smpte_time& t) noexcept
{
  const int64_t nominal = nominal_fps(t.rate);
  const int64_t d = dropped_frames(t.rate);
  const int64_t total_minutes = 60 * int64_t(t.hours) + t.minutes;
  return ((int64_t(t.hours) * 3600 + int64_t(t.minutes) * 60 + t.seconds) * nominal
          + t.frames)
         - d * (total_minutes - total_minutes / 10);
}

smpte_time from_frame_count(int64_t n, frame_rate r) noexcept
{
  const int64_t nominal = nominal_fps(r);
  const int64_t d = dropped_frames(r);
  const int64_t day = frames_per_day(r);
  n %= day;
  if(n < 0)
    n += day;

  if(d > 0)
  {
    const int64_t per_10min = 10 * 60 * nominal - 9 * d;
    const int64_t per_min = 60 * nominal - d;
    const int64_t tens = n / per_10min;
    const int64_t rem = n % per_10min;
    n += 9 * d * tens;
    if(rem > d)
      n += d * ((rem - d) / per_min);
  }

  smpte_time t;
  t.rate = r;
  t.frames = int(n % nominal);
  n /= nominal;
  t.seconds = int(n % 60);
  n /= 60;
  t.minutes = int(n % 60);
  t.hours = int(n / 60);
  return t;
}

double to_seconds(const smpte_time& t) noexcept
{
  return (double(to_frame_count(t)) + t.subframes / 100.) / exact_fps(t.rate);
}

smpte_time from_seconds(double seconds, frame_rate r) noexcept
{
  const double frames = seconds * exact_fps(r);
  const double whole = std::floor(frames + 1e-9);
  auto t = from_frame_count(int64_t(whole), r);
  t.subframes = std::clamp(int((frames - whole) * 100.), 0, 99);
  return t;
}

smpte_time normalized(smpte_time t) noexcept
{
  const int d = dropped_frames(t.rate);
  if(d > 0 && t.seconds == 0 && t.frames < d && t.minutes % 10 != 0)
    t.frames = d;
  return t;
}

int to_chars(const smpte_time& t, char (&buf)[32]) noexcept
{
  const int n = std::snprintf(
      buf, sizeof(buf), "%02d:%02d:%02d%c%02d", t.hours, t.minutes, t.seconds,
      is_drop_frame(t.rate) ? ';' : ':', t.frames);
  return std::clamp(n, 0, int(sizeof(buf)) - 1);
}

std::string to_string(const smpte_time& t)
{
  char buf[32];
  return std::string(buf, to_chars(t, buf));
}

std::optional<smpte_time> parse_smpte(std::string_view str, frame_rate r)
{
  int v[4]{};
  int idx = 0;
  const char* p = str.data();
  const char* end = str.data() + str.size();
  while(idx < 4)
  {
    auto res = std::from_chars(p, end, v[idx]);
    if(res.ec != std::errc{})
      return std::nullopt;
    p = res.ptr;
    idx++;
    if(idx < 4)
    {
      if(p == end || (*p != ':' && *p != ';' && *p != '.'))
        return std::nullopt;
      p++;
    }
  }
  if(p != end)
    return std::nullopt;
  if(v[0] < 0 || v[0] > 23 || v[1] < 0 || v[1] > 59 || v[2] < 0 || v[2] > 59
     || v[3] < 0 || v[3] >= nominal_fps(r))
    return std::nullopt;
  return smpte_time{v[0], v[1], v[2], v[3], 0, r};
}

std::optional<int> mtc_rate_code(frame_rate r) noexcept
{
  switch(r)
  {
    case frame_rate::fps_24:
      return 0;
    case frame_rate::fps_25:
      return 1;
    case frame_rate::fps_29_97df:
      return 2;
    case frame_rate::fps_30:
      return 3;
    default:
      return std::nullopt;
  }
}

frame_rate rate_from_mtc_code(int code) noexcept
{
  switch(code & 3)
  {
    case 0:
      return frame_rate::fps_24;
    case 1:
      return frame_rate::fps_25;
    case 2:
      return frame_rate::fps_29_97df;
    default:
      return frame_rate::fps_30;
  }
}


smpte12m_words to_smpte12m(const smpte_time& t) noexcept
{
  const bool pairs = nominal_fps(t.rate) > 30;
  const uint32_t f = uint32_t(std::clamp(pairs ? t.frames / 2 : t.frames, 0, 39));
  const uint32_t s = uint32_t(std::clamp(t.seconds, 0, 59));
  const uint32_t m = uint32_t(std::clamp(t.minutes, 0, 59));
  const uint32_t h = uint32_t(std::clamp(t.hours, 0, 23));
  smpte12m_words w;
  w.lo = (f % 10) | ((f / 10) << 8) | ((s % 10) << 16) | ((s / 10) << 24);
  if(is_drop_frame(t.rate))
    w.lo |= 1u << 10;
  w.hi = (m % 10) | ((m / 10) << 8) | ((h % 10) << 16) | ((h / 10) << 24);
  return w;
}

smpte_time from_smpte12m(smpte12m_words w, frame_rate video) noexcept
{
  smpte_time t;
  t.frames = int((w.lo & 0xF) + 10 * ((w.lo >> 8) & 0x3));
  t.seconds = int(((w.lo >> 16) & 0xF) + 10 * ((w.lo >> 24) & 0x7));
  t.minutes = int((w.hi & 0xF) + 10 * ((w.hi >> 8) & 0x7));
  t.hours = int(((w.hi >> 16) & 0xF) + 10 * ((w.hi >> 24) & 0x3));
  t.rate = video;
  const bool df = (w.lo >> 10) & 1;
  switch(nominal_fps(video))
  {
    case 30:
      t.rate = df ? frame_rate::fps_29_97df
                  : (video == frame_rate::fps_29_97df ? frame_rate::fps_29_97 : video);
      break;
    case 60:
      t.rate = df ? frame_rate::fps_59_94df
                  : (video == frame_rate::fps_59_94df ? frame_rate::fps_59_94 : video);
      break;
    default:
      break;
  }
  if(nominal_fps(t.rate) > 30)
    t.frames *= 2;
  return t;
}

frame_rate nearest_frame_rate(double fps) noexcept
{
  constexpr frame_rate rates[]{
      frame_rate::fps_23_976, frame_rate::fps_24, frame_rate::fps_25,
      frame_rate::fps_29_97,  frame_rate::fps_30, frame_rate::fps_48,
      frame_rate::fps_50,     frame_rate::fps_59_94, frame_rate::fps_60};
  auto best = rates[0];
  for(auto r : rates)
    if(std::abs(exact_fps(r) - fps) < std::abs(exact_fps(best) - fps))
      best = r;
  return best;
}

std::string_view rate_name(frame_rate r) noexcept
{
  switch(r)
  {
    case frame_rate::fps_23_976:
      return "23.976";
    case frame_rate::fps_24:
      return "24";
    case frame_rate::fps_25:
      return "25";
    case frame_rate::fps_29_97:
      return "29.97";
    case frame_rate::fps_29_97df:
      return "29.97df";
    case frame_rate::fps_30:
      return "30";
    case frame_rate::fps_48:
      return "48";
    case frame_rate::fps_50:
      return "50";
    case frame_rate::fps_59_94:
      return "59.94";
    case frame_rate::fps_59_94df:
      return "59.94df";
    case frame_rate::fps_60:
      return "60";
  }
  return "";
}
}
