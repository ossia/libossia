// Built a second time with -ffast-math, where a comparison may not be used to
// tell NaN or an infinity: the special values are written and checked as bits.
#define DR_WAV_IMPLEMENTATION
#include "include_catch.hpp"

#include <ossia/audio/drwav_handle.hpp>
#include <ossia/audio/drwav_write_handle.hpp>
#include <ossia/dataflow/float_to_sample.hpp>
#include <ossia/math/safe_math.hpp>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace
{
template <typename Sample, int Bits>
struct format
{
  using sample = Sample;
  static constexpr int bits = Bits;
};
using u8 = format<uint8_t, 8>;
using s16 = format<int16_t, 16>;
using s24 = format<int32_t, 24>;
using s32 = format<int32_t, 32>;

template <typename F>
constexpr int64_t highest = F::bits == 8 ? 255 : (int64_t(1) << (F::bits - 1)) - 1;
template <typename F>
constexpr int64_t lowest = F::bits == 8 ? 0 : -(int64_t(1) << (F::bits - 1));
template <typename F>
constexpr int64_t silence = F::bits == 8 ? 127 : 0;

template <typename F>
int64_t convert_one(float x)
{
  return ossia::float_to_sample<typename F::sample, F::bits>(x);
}

//! The conversion of a sample within [-1; 1]
template <typename F>
int64_t in_range(float x)
{
  if constexpr(F::bits == 8)
    return uint8_t((x + 1.f) * 127.5f);
  else if constexpr(F::bits == 16)
    return int16_t(x * (0x7FFF + .5f) - 0.5f);
  else if constexpr(F::bits == 24)
    return int32_t((x * (0x7FFFFF + 0.5f)) - 0.5f);
  else
    return int32_t((double(x) * (0x7FFFFFFF + 0.5)) - 0.5);
}

constexpr uint32_t one_bits = 0x3f800000u;
constexpr uint32_t infinity_bits = 0x7f800000u;
constexpr uint32_t sign_bit = 0x80000000u;

//! For the values which are not finite: with -ffast-math, clang may assume
//! anything of them where it knows them, even when they are only returned.
template <typename F>
int64_t convert_bits(uint32_t bits)
{
  volatile uint32_t hidden = bits;
  return convert_one<F>(std::bit_cast<float>(uint32_t(hidden)));
}

//! Whether it is the conversion of a sample within [-1; 1]. With -ffast-math the
//! operations can be fused, reordered or done in double: the result is truncated from
//! one side of an integer or from the other.
bool is_rounding_of(int64_t converted, int64_t expected) noexcept
{
#if __FINITE_MATH_ONLY__
  return std::abs(converted - expected) <= 1;
#else
  return converted == expected;
#endif
}

//! Samples with what each of them has to become.
template <typename F, typename T>
struct test_signal
{
  std::vector<T> in;
  std::vector<int64_t> expected;
  //! Full scale and silence are always exact
  std::vector<bool> exact;

  [[nodiscard]] bool matches(std::size_t i, int64_t converted) const
  {
    return exact[i] ? converted == expected[i] : is_rounding_of(converted, expected[i]);
  }

  explicit test_signal(int size, int seed = 0)
  {
    std::mt19937 gen(size * 100 + seed);
    std::uniform_real_distribution<float> dist(-1.f, 1.f);
    for(int i = 0; i < size; i++)
    {
      // What is expected is that of the sample, not of the computation that made it
      const volatile float drawn = dist(gen);
      const float x = drawn;
      switch((i + seed) % 11)
      {
        case 1:
          add_nan(false);
          break;
        case 2:
          add(T(1.5) + i, highest<F>);
          break;
        case 4:
          add(T(-1.5) - i, lowest<F>);
          break;
        case 5:
          add_inf(false);
          break;
        case 7:
          add_inf(true);
          break;
        case 8:
          add_nan(true);
          break;
        case 9:
          add(T(1), highest<F>);
          break;
        case 10:
          add(T(-1), lowest<F>);
          break;
        default:
          add(T(x), in_range<F>(x), false);
          break;
      }
    }
  }

  void add(T v, int64_t e, bool is_exact = true)
  {
    in.push_back(v);
    expected.push_back(e);
    exact.push_back(is_exact);
  }

  void add_nan(bool negative)
  {
    add(T(0), silence<F>);
    ossia::safe_set_nan(in.back(), negative);
  }

  void add_inf(bool negative)
  {
    add(T(0), negative ? lowest<F> : highest<F>);
    ossia::safe_set_inf(in.back(), negative);
  }
};

int32_t read_s24_le(const unsigned char* p)
{
  return int32_t(uint32_t(p[0]) << 8 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 24) >> 8;
}
}

TEMPLATE_TEST_CASE("Samples within full scale", "[sample_conversion]", u8, s16, s24, s32)
{
  int64_t different = 0;
  for(uint32_t bits = 0; bits <= one_bits; bits += 997)
    for(uint32_t sign : {0u, sign_bit})
    {
      const auto x = std::bit_cast<float>(bits | sign);
      different
          += !is_rounding_of(convert_one<TestType>(x), in_range<TestType>(x));
    }
  CHECK(different == 0);
  CHECK(convert_one<TestType>(1.f) == highest<TestType>);
  CHECK(convert_one<TestType>(-1.f) == lowest<TestType>);
  CHECK(convert_one<TestType>(0.f) == silence<TestType>);
}

TEMPLATE_TEST_CASE("Samples out of full scale", "[sample_conversion]", u8, s16, s24, s32)
{
  for(float x : {1.0000001f, 1.00001f, 1.5f, 2.f, 3.f, 100.f, 65536.f, 1e10f, 3e38f})
  {
    CAPTURE(x);
    CHECK(convert_one<TestType>(x) == highest<TestType>);
    CHECK(convert_one<TestType>(-x) == lowest<TestType>);
  }

  int64_t different = 0;
  for(uint32_t bits = one_bits; bits < infinity_bits; bits += 997)
  {
    different += convert_one<TestType>(std::bit_cast<float>(bits)) != highest<TestType>;
    different += convert_one<TestType>(std::bit_cast<float>(bits | sign_bit))
                 != lowest<TestType>;
  }
  for(uint32_t bits = infinity_bits + 1; bits < sign_bit; bits += 997)
  {
    different += convert_bits<TestType>(bits) != silence<TestType>;
    different += convert_bits<TestType>(bits | sign_bit) != silence<TestType>;
  }
  CHECK(different == 0);
}

TEMPLATE_TEST_CASE("Samples not finite", "[sample_conversion]", u8, s16, s24, s32)
{
  CHECK(convert_bits<TestType>(infinity_bits + 1) == silence<TestType>);
  CHECK(convert_bits<TestType>(0x7fc00000u) == silence<TestType>);
  CHECK(convert_bits<TestType>(0xffc00000u) == silence<TestType>);
  CHECK(convert_bits<TestType>(infinity_bits) == highest<TestType>);
  CHECK(convert_bits<TestType>(infinity_bits | sign_bit) == lowest<TestType>);
}

TEMPLATE_TEST_CASE(
    "Conversion in constant expressions", "[sample_conversion]", s16, s24, s32)
{
  using sample = typename TestType::sample;
  constexpr auto up = ossia::float_to_sample<sample, TestType::bits>(4.f);
  constexpr auto down = ossia::float_to_sample<sample, TestType::bits>(-4.f);
  CHECK(up == highest<TestType>);
  CHECK(down == lowest<TestType>);
}

TEMPLATE_TEST_CASE(
    "Every integer comes back from its float", "[sample_conversion]", s16, s24)
{
  // The middle of the values converted to it
  constexpr double scale = highest<TestType> + 0.5;
  int64_t different = 0;
  constexpr int step = TestType::bits == 16 ? 1 : 61;
  for(int64_t i = lowest<TestType> + 1; i < highest<TestType>; i += step)
  {
    const double middle = i > 0 ? i + 1. : i < 0 ? double(i) : 0.5;
    different += std::abs(convert_one<TestType>(float(middle / scale)) - i) > 1;
  }
  CHECK(different == 0);
}

TEMPLATE_TEST_CASE(
    "Interleaved and planar buffers", "[sample_conversion]", (std::pair<u8, float>),
    (std::pair<s16, float>), (std::pair<s24, float>), (std::pair<s32, float>),
    (std::pair<u8, double>), (std::pair<s16, double>), (std::pair<s24, double>),
    (std::pair<s32, double>))
{
  using F = typename TestType::first_type;
  using T = typename TestType::second_type;
  using sample = typename F::sample;

  for(int channels : {1, 2, 3, 8})
    for(int frames : {0, 1, 2, 3, 7, 16, 31, 64, 255, 512, 517})
    {
      CAPTURE(channels, frames);
      std::vector<test_signal<F, T>> signals;
      std::vector<const T*> in;
      for(int c = 0; c < channels; c++)
        signals.emplace_back(frames, c);
      for(auto& s : signals)
        in.push_back(s.in.data());

      const auto n = std::size_t(channels) * frames;
      const auto interleaved = std::make_unique<sample[]>(n);
      ossia::interleave<sample, F::bits, sizeof(sample)>(
          in.data(), interleaved.get(), channels, frames);
      const auto planar = std::make_unique<sample[]>(n);
      ossia::convert<sample, F::bits>(in.data(), planar.get(), channels, frames);

      int different = 0;
      for(int c = 0; c < channels; c++)
        for(int k = 0; k < frames; k++)
        {
          different += !signals[c].matches(k, interleaved[k * channels + c]);
          different += !signals[c].matches(k, planar[c * frames + k]);
        }
      CHECK(different == 0);
    }
}

TEST_CASE("Samples in long double", "[sample_conversion]")
{
  const long double samples[] = {0.25L, 2.L, -1.L, -2.L};
  const long double* const in[] = {samples};
  const std::vector<int32_t> expected{
      int32_t(in_range<s24>(0.25f)), highest<s24>, lowest<s24>, lowest<s24>};

  std::vector<int32_t> out(4);
  ossia::interleave<int32_t, 24, 4>(in, out.data(), 1, 4);
  CHECK(out == expected);
  std::fill(out.begin(), out.end(), 0);
  ossia::convert<int32_t, 24>(in, out.data(), 1, 4);
  CHECK(out == expected);

  std::vector<unsigned char> packed(12);
  ossia::interleave<int32_t, 24, 3>(
      in, reinterpret_cast<int32_t*>(packed.data()), 1, 4);
  for(int k = 0; k < 4; k++)
    CHECK(read_s24_le(packed.data() + 3 * k) == expected[k]);
}

TEMPLATE_TEST_CASE("Packed 24 bits", "[sample_conversion]", float, double)
{
  for(int channels : {1, 2, 3, 8})
    for(int frames : {1, 2, 3, 7, 16, 31, 64, 255, 512, 517})
    {
      CAPTURE(channels, frames);
      std::vector<test_signal<s24, TestType>> signals;
      std::vector<const TestType*> in;
      for(int c = 0; c < channels; c++)
        signals.emplace_back(frames, c);
      for(auto& s : signals)
        in.push_back(s.in.data());

      // Exactly the size of the samples: a fourth byte is out of the allocation
      const auto n = std::size_t(channels) * frames;
      const auto out = std::make_unique<unsigned char[]>(n * 3);
      ossia::interleave<int32_t, 24, 3>(
          in.data(), reinterpret_cast<int32_t*>(out.get()), channels, frames);

      int different = 0;
      for(int c = 0; c < channels; c++)
        for(int k = 0; k < frames; k++)
          different += !signals[c].matches(
              k, read_s24_le(out.get() + (k * channels + c) * 3));
      CHECK(different == 0);
    }
}

TEST_CASE("Packed 24 bits: nothing written after the last sample", "[sample_conversion]")
{
  const float samples[] = {-1.f, 0.5f, -1.f};
  const float* in[] = {samples};
  unsigned char out[12];
  std::memset(out, 0x55, sizeof(out));
  ossia::interleave<int32_t, 24, 3>(in, reinterpret_cast<int32_t*>(out), 1, 3);

  const unsigned char expected[12]
      = {0x00, 0x00, 0x80, 0xFF, 0xFF, 0x3F, 0x00, 0x00, 0x80, 0x55, 0x55, 0x55};
  CHECK(std::memcmp(out, expected, sizeof(out)) == 0);
}

TEMPLATE_TEST_CASE("WAV written above 0 dBFS", "[sample_conversion][wav]", s16, s24, s32)
{
  static constexpr int channels = 2;
  static constexpr int frames = 1000;
  const test_signal<TestType, double> signals[channels]{
      test_signal<TestType, double>(frames, 0), test_signal<TestType, double>(frames, 3)};
  const double* const in[channels]{signals[0].in.data(), signals[1].in.data()};

  const auto path
      = std::filesystem::temp_directory_path()
        / ("ossia-sample-conversion-" + std::to_string(std::random_device{}()) + ".wav");
  {
    ossia::drwav_write_handle file;
    file.open(path.string(), channels, 48000, TestType::bits);
    REQUIRE(file.is_open());
    file.write_pcm_frames(frames, in);
    CHECK(file.written_frames() == frames);
  }

  std::vector<char> bytes(std::filesystem::file_size(path));
  std::ifstream{path, std::ios::binary}.read(bytes.data(), bytes.size());
  std::filesystem::remove(path);

  ossia::drwav_handle wav{bytes.data(), bytes.size()};
  REQUIRE(wav);
  REQUIRE(wav.channels() == channels);
  REQUIRE(wav.bitsPerSample() == TestType::bits);
  REQUIRE(wav.totalPCMFrameCount() == frames);

  constexpr int size = TestType::bits / 8;
  std::vector<unsigned char> raw(channels * frames * size);
  REQUIRE(wav.read_pcm_frames(frames, raw.data()) == frames);

  int different = 0;
  for(int k = 0; k < frames; k++)
    for(int c = 0; c < channels; c++)
    {
      const auto* p = raw.data() + (k * channels + c) * size;
      int64_t value{};
      if constexpr(size == 3)
      {
        value = read_s24_le(p);
      }
      else
      {
        typename TestType::sample s;
        std::memcpy(&s, p, size);
        value = s;
      }
      different += !signals[c].matches(k, value);
    }
  CHECK(different == 0);
}
