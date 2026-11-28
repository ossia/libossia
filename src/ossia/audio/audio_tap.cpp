#include "audio_tap.hpp"

namespace ossia
{
audio_tap::~audio_tap() = default;

void audio_tap::input(std::span<const float* const>, int, double) noexcept { }

void audio_tap::output(std::span<float* const>, int) noexcept { }
}
