#pragma once
#include <ossia/audio/audio_bridge.hpp>
#include <ossia/audio/audio_parameter.hpp>


#include <memory>
#include <vector>

namespace ossia
{

//! Audio coming from another clock domain: the graph reads it like any
//! audio input. The device's protocol calls pre_tick at every engine tick.
class OSSIA_EXPORT bridged_audio_input_parameter final : public audio_parameter
{
public:
  bridged_audio_input_parameter(
      ossia::net::node_base& n, std::shared_ptr<audio_bridge> bridge, int max_block);
  ~bridged_audio_input_parameter() override;

  //! Engine thread: fills the parameter's buffers with frames from the bridge.
  void pre_tick(int frames);

  audio_bridge& bridge() const noexcept { return *m_bridge; }
  const std::shared_ptr<audio_bridge>& shared_bridge() const noexcept
  {
    return m_bridge;
  }

private:
  std::shared_ptr<audio_bridge> m_bridge;
  std::vector<ossia::float_vector> m_data;
  int m_max_block{};
};

//! Audio going to another clock domain: what the graph writes in a tick is
//! summed and pushed into the bridge. The device's protocol calls post_tick at
//! every engine tick.
class OSSIA_EXPORT bridged_audio_output_parameter final : public audio_parameter
{
public:
  bridged_audio_output_parameter(
      ossia::net::node_base& n, std::shared_ptr<audio_bridge> bridge, int max_block);
  ~bridged_audio_output_parameter() override;

  //! Engine thread: adds to what this tick sends.
  void push_value(const audio_port& port) override;

  //! Engine thread: sends this tick's frames, silence if nothing was written.
  void post_tick(int frames);

  audio_bridge& bridge() const noexcept { return *m_bridge; }
  const std::shared_ptr<audio_bridge>& shared_bridge() const noexcept
  {
    return m_bridge;
  }

private:
  std::shared_ptr<audio_bridge> m_bridge;
  std::vector<ossia::float_vector> m_mix;
  int m_max_block{};
  int m_written{};
};

}
