#pragma once
#include <ossia/detail/config.hpp>

#include <ossia/dataflow/nodes/timestretch/stretcher_spare.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

#if defined(_MSC_VER)
#include <malloc.h>
#elif __has_include(<alloca.h>)
#include <alloca.h>
#endif

namespace ossia
{
//! A part of a sound that is read again and again. It need not last a whole
//! number of frames: a pass starts on the frame nearest to its date, so that the
//! period stays right however long it lasts.
struct sound_repeat
{
  //! Where the material it repeats is
  int64_t begin{};
  //! Of a pass; none when it does not repeat
  double frames{};
  //! Where a pass starts, in the positions that are read
  double origin{};

  //! Not llround(): halves go the same way on both sides of zero.
  [[nodiscard]] static int64_t nearest(double position) noexcept
  {
    return int64_t(std::floor(position + 0.5));
  }
  [[nodiscard]] int64_t pass_start(int64_t pass) const noexcept
  {
    return nearest(origin + double(pass) * frames);
  }
  [[nodiscard]] int64_t pass_at(int64_t position) const noexcept
  {
    auto pass = int64_t(std::floor((double(position) - origin) / frames));
    while(pass_start(pass) > position)
      pass--;
    while(pass_start(pass + 1) <= position)
      pass++;
    return pass;
  }

  //! The passes before this position are forgotten. Returns by how much the
  //! positions go back.
  int64_t rebase(int64_t position) noexcept
  {
    const int64_t pass = pass_at(position);
    const double start = origin + double(pass) * frames;
    const int64_t shift = nearest(double(pass) * frames);
    origin = start - double(shift);
    return shift;
  }
};

template <typename T>
struct repeat_fetcher_base
{
};
template <typename T>
  requires requires { T::reads_anywhere; }
struct repeat_fetcher_base<T>
{
  static constexpr bool reads_anywhere = T::reads_anywhere;
};

/**
 * What a stretcher reads of a sound that repeats: a period is read from the
 * sound, the others are copies of it.
 */
template <typename T>
struct repeat_fetcher : repeat_fetcher_base<T>
{
  T& source;
  const sound_repeat& repeat;
  std::size_t channels{};

  repeat_fetcher(T& source, const sound_repeat& repeat, std::size_t channels) noexcept
      : source{source}
      , repeat{repeat}
      , channels{channels}
  {
  }

  [[nodiscard]] stretcher_content start_content() const noexcept
  {
    auto c = source.start_content();
    c.repeat_begin = repeat.begin;
    c.repeat_frames = repeat.frames;
    return c;
  }

  template <typename Sample>
  void fetch_audio(int64_t start, int64_t count, Sample** out) noexcept
  {
    read<false>(start, count, out);
  }
  template <typename Sample>
  void fetch_audio_backward(int64_t start, int64_t count, Sample** out) noexcept
  {
    read<true>(start, count, out);
  }

private:
  template <bool Backward, typename Sample>
  void read(int64_t start, int64_t count, Sample** out) noexcept
  {
    if(count <= 0 || channels == 0)
      return;
    auto dst = (Sample**)alloca(sizeof(Sample*) * channels);

    // The longest part of a pass read so far: from `first`, at `at` in out.
    int64_t at = 0, first = 0, held = 0;
    int64_t pass = repeat.pass_at(start);
    int64_t pass_begin = repeat.pass_start(pass);
    int64_t inside = start - pass_begin;
    for(int64_t done = 0; done < count;)
    {
      const int64_t next = repeat.pass_start(pass + 1);
      const int64_t left = Backward ? inside + 1 : next - pass_begin - inside;
      const int64_t n = std::min(left, count - done);
      const int64_t skip = Backward ? first - inside : inside - first;
      if(skip >= 0 && skip + n <= held)
      {
        for(std::size_t c = 0; c < channels; c++)
          std::copy_n(out[c] + at + skip, n, out[c] + done);
      }
      else
      {
        for(std::size_t c = 0; c < channels; c++)
          dst[c] = out[c] + done;
        if constexpr(Backward)
          source.fetch_audio_backward(repeat.begin + inside, n, dst);
        else
          source.fetch_audio(repeat.begin + inside, n, dst);
        if(n > held)
        {
          at = done;
          first = inside;
          held = n;
        }
      }
      done += n;
      if constexpr(Backward)
      {
        pass--;
        inside = pass_begin;
        pass_begin = repeat.pass_start(pass);
        inside -= pass_begin + 1;
      }
      else
      {
        pass++;
        pass_begin = next;
        inside = 0;
      }
    }
  }
};
}
