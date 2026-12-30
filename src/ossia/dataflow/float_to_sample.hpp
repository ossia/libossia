#pragma once

#include <ossia/dataflow/nodes/media.hpp>
#include <ossia/detail/math.hpp>

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <type_traits>

namespace ossia
{
/** Generic versions found on KVR
static inline
int quantize(double x, int w)
{
  const double range = exp2((double) w);

  return (int) clamp(floor(x * range * 0.5), - range * 0.5, range * 0.5 - 1.0);
}

static inline
double dequantize(int n, int w)
{
  const double range = exp2((double) w);

  return ((2.0 * (double) n + range) / (range - 1.0)) - 1.0;
}
*/

namespace detail
{
template <std::floating_point T>
using sample_bits = std::conditional_t<sizeof(T) == 4, int32_t, int64_t>;

//! Limits a sample to [-1; 1], NaN giving 0. Done on the bits as integers: it
//! holds for NaN and infinities under -ffast-math, and it vectorizes.
template <std::floating_point T>
constexpr ossia::audio_sample limit_sample(sample_bits<T> bits) noexcept
{
  using I = sample_bits<T>;
  constexpr I magnitude_mask = std::numeric_limits<I>::max();
  constexpr I infinity = sizeof(T) == 4 ? I(0x7f800000) : I(0x7ff0000000000000);
  constexpr I one = std::bit_cast<I>(T(1));

  const I magnitude = bits & magnitude_mask;
  // Limiting the magnitude, then giving it its sign back, is miscompiled by
  // clang 23 on x86 once vectorized. The mask rather than a second choice lets
  // gcc vectorize.
  const I limited = magnitude > one ? I(one | (bits & ~magnitude_mask)) : bits;
  const I number = -I(magnitude <= infinity);
  return static_cast<ossia::audio_sample>(std::bit_cast<T>(I(limited & number)));
}

//! `x` has to be within [-1; 1]
template <typename SampleFormat, int N>
constexpr SampleFormat quantize_sample(ossia::audio_sample x) noexcept
{
  static_assert(N == 8 || N == 16 || N == 24 || N == 32);
  static_assert(std::is_unsigned_v<SampleFormat> == (N == 8));
  static_assert(sizeof(SampleFormat) * 8 >= N);

  using T = ossia::audio_sample;
  if constexpr(N == 8)
  {
    // 0 -> 255 to -1 -> 1
    return static_cast<SampleFormat>((x + T(1)) * T(127.5));
  }
  else if constexpr(N == 32)
  {
    // In double even when the samples are float: 0x7FFFFFFF + 0.5 is not
    // representable as a float and rounds to 2^31, which +1.0 then converts out
    // of int32_t's range.
    return static_cast<SampleFormat>((double(x) * (0x7FFFFFFF + 0.5)) - 0.5);
  }
  else
  {
    // 24 bits as in ALSA S24_LE: https://stackoverflow.com/a/40301874/1495627
    constexpr int max = (1 << (N - 1)) - 1;
    return static_cast<SampleFormat>(x * (max + T(0.5)) - T(0.5));
  }
}

//! Under -ffast-math, the compiler takes what it knows to be the result of a
//! computation to be finite: hides that the samples of a buffer may be one.
template <typename T>
inline const T* opaque_samples(const T* samples) noexcept
{
#if __FINITE_MATH_ONLY__ && !defined(_MSC_VER) && !defined(__EMSCRIPTEN__)
  asm("" : "+r"(samples) : : "memory");
#endif
  return samples;
}
}

//! To integers, samples out of [-1; 1] give full scale and NaN gives silence.
//! For a whole buffer, interleave and convert are faster under -ffast-math.
template <typename SampleFormat, int N>
constexpr SampleFormat float_to_sample(ossia::audio_sample sample) noexcept
{
  auto bits = std::bit_cast<detail::sample_bits<ossia::audio_sample>>(sample);
#if __FINITE_MATH_ONLY__ && !defined(_MSC_VER) && !defined(__EMSCRIPTEN__)
  // Not ossia::safe_isnan: it converts to double, and clang takes the result to
  // be finite.
  if(!std::is_constant_evaluated())
    asm("" : "+r"(bits));
#endif
  return detail::quantize_sample<SampleFormat, N>(
      detail::limit_sample<ossia::audio_sample>(bits));
}

template <>
constexpr float float_to_sample<float, 32>(float sample) noexcept
{
  return sample;
}

namespace detail
{
//! float_to_sample for a sample of a buffer given by opaque_samples
template <typename SampleFormat, int N, typename InputFormat>
inline SampleFormat convert_sample(const InputFormat& sample) noexcept
{
  if constexpr(
      std::is_integral_v<SampleFormat>
      && (std::is_same_v<InputFormat, float> || std::is_same_v<InputFormat, double>))
  {
    sample_bits<InputFormat> bits;
    std::memcpy(&bits, &sample, sizeof(bits));
    return quantize_sample<SampleFormat, N>(limit_sample<InputFormat>(bits));
  }
  else
  {
    return float_to_sample<SampleFormat, N>(static_cast<ossia::audio_sample>(sample));
  }
}
}

#if defined(_MSC_VER)
#define OSSIA_RESTRICT __restrict
#else
#define OSSIA_RESTRICT __restrict__
#endif

template <typename SampleFormat, int N, int ByteIncrement, typename InputFormat>
  requires(sizeof(SampleFormat) == ByteIncrement)
inline void interleave(
    const InputFormat* const* OSSIA_RESTRICT in, SampleFormat* OSSIA_RESTRICT out,
    int channels, int bs)
{
  for(int c = 0; c < channels; c++)
  {
    auto* in_channel = detail::opaque_samples(in[c]);
    for(int k = 0; k < bs; k++)
    {
      out[k * channels + c] = detail::convert_sample<SampleFormat, N>(in_channel[k]);
    }
  }
}

//! Packed samples, for instance 24 bits in 3 bytes: little-endian on every
//! platform, as in WAV files and S24_3LE.
template <typename SampleFormat, int N, int ByteIncrement, typename InputFormat>
  requires(std::is_integral_v<SampleFormat> && sizeof(SampleFormat) > ByteIncrement)
inline void interleave(
    const InputFormat* const* OSSIA_RESTRICT in, SampleFormat* out, int channels, int bs)
{
  auto* OSSIA_RESTRICT bytes = reinterpret_cast<unsigned char*>(out);
  for(int c = 0; c < channels; c++)
  {
    auto* in_channel = detail::opaque_samples(in[c]);
    for(int k = 0; k < bs; k++)
    {
      const auto sample = static_cast<std::make_unsigned_t<SampleFormat>>(
          detail::convert_sample<SampleFormat, N>(in_channel[k]));
      auto* packed = bytes + std::ptrdiff_t(k * channels + c) * ByteIncrement;
      for(int b = 0; b < ByteIncrement; b++)
        packed[b] = static_cast<unsigned char>(sample >> (8 * b));
    }
  }
}

template <typename SampleFormat, int N, typename InputFormat>
inline void convert(
    const InputFormat* const* OSSIA_RESTRICT in, SampleFormat* OSSIA_RESTRICT out,
    int channels, int bs)
{
  for(int c = 0; c < channels; c++)
  {
    auto* in_channel = detail::opaque_samples(in[c]);
    auto* out_channel = out + c * bs;
    for(int k = 0; k < bs; k++)
    {
      out_channel[k] = detail::convert_sample<SampleFormat, N>(in_channel[k]);
    }
  }
}
}
