#pragma once
#include <ossia/detail/config.hpp>

#include <span>

namespace ossia
{
/**
 * Reads what a device brings into the engine and adds to what it sends out,
 * on the engine's thread. Whoever sets a tap clears it before destroying it.
 */
class OSSIA_EXPORT audio_tap
{
public:
  virtual ~audio_tap();

  //! The inputs of this tick, as read from the device: the first frame came
  //! in `latency` seconds before this tick.
  virtual void
  input(std::span<const float* const> channels, int frames, double latency) noexcept;

  //! The outputs of this tick, before they are sent: adds to them.
  virtual void output(std::span<float* const> channels, int frames) noexcept;
};
}
