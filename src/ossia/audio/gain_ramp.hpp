#pragma once
#include <ossia/detail/config.hpp>

#include <algorithm>
#include <cstddef>

namespace ossia
{
//! On the audio thread: a gain that goes to its next value without a step, over
//! the frames of a buffer that is played in one or in several parts.
//! What changed before the buffer is reached at its end. What changes while the
//! buffer is played, in one of its parts, is reached at the end of that part.
struct gain_ramp
{
  float from{1.f};
  float to{1.f};
  //! Nothing was heard yet: the next value is there directly.
  bool jump{true};
  //! How many frames are left until `to`.
  std::size_t frames{};

  //! At the start of a buffer of `n` frames.
  void begin(float gain, std::size_t n) noexcept
  {
    if(n == 0)
      return;
    from = to;
    frames = 0;
    set(gain, n);
  }

  //! The gain for the next `n` frames. The one it already goes to is reached
  //! when it was to be.
  void set(float gain, std::size_t n) noexcept
  {
    if(n == 0)
      return;
    if(gain != to)
    {
      to = gain;
      frames = n;
    }
    if(jump)
      from = to;
  }

  [[nodiscard]] float after(std::size_t n) const noexcept
  {
    return n < frames ? from + (to - from) * float(n) / float(frames) : to;
  }

  void advance(std::size_t n) noexcept
  {
    if(n == 0)
      return;
    from = after(n);
    frames -= std::min(n, frames);
    jump = false;
  }
};
}
