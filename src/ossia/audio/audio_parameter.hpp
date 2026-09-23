#pragma once

#include <ossia/audio/gain_ramp.hpp>
#include <ossia/dataflow/audio_port.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/pod_vector.hpp>
#include <span>
#include <ossia/network/base/parameter.hpp>
#include <ossia/network/value/value.hpp>

#include <atomic>
#include <vector>

namespace ossia::telemetry
{
struct meter_tap;
}

namespace ossia
{
class OSSIA_EXPORT audio_parameter : public ossia::net::parameter_base
{

public:
  static constexpr std::size_t inline_channels = 8;
  ossia::small_vector<std::span<float>, inline_channels> audio;

  //! A parameter whose gain also applies to this one: /in/main for the
  //! inputs.
  const audio_parameter* upstream{};

  const std::vector<audio_parameter*>* hardware_inputs{};

  //! Where gain() is applied, so that it is applied exactly once.
  enum class gain_stage : uint8_t
  {
    push,     //!< on what the graph writes (outputs, virtual ports)
    pull,     //!< on what the graph reads (inputs)
    external, //!< by whoever owns the buffers, after the sum (/out/main, /out/N)
  } stage{gain_stage::push};

  [[nodiscard]] virtual int hardware_channel(std::size_t chan) const noexcept;
  [[nodiscard]] double read_gain(std::size_t chan) const noexcept;

  explicit audio_parameter(ossia::net::node_base& n);

  //! Linear gain, readable from any thread.
  [[nodiscard]] float gain() const noexcept
  {
    return m_gain.load(std::memory_order_relaxed);
  }

  virtual ~audio_parameter();

  void clone_value(audio_vector& res) const;
  virtual void push_value(const audio_port& port);

  void pull_value() override;
  net::parameter_base& push_value(const ossia::value&) override;
  net::parameter_base& push_value(ossia::value&&) override;
  net::parameter_base& push_value() override;
  ossia::value value() const override;
  ossia::value set_value(const ossia::value&) override;
  ossia::value set_value(ossia::value&&) override;
  val_type get_value_type() const noexcept override;
  net::parameter_base& set_value_type(val_type) override;
  access_mode get_access() const noexcept override;
  net::parameter_base& set_access(access_mode) override;
  const domain& get_domain() const noexcept override;
  net::parameter_base& set_domain(const domain&) override;
  bounding_mode get_bounding() const noexcept override;
  net::parameter_base& set_bounding(bounding_mode) override;

protected:
  friend class audio_protocol;
  std::atomic<float> m_gain{1.f};
  //! What the outputs of the card get: for /out/N, with the gain of /out/main.
  //! Two ramps would let some sound through when a mute goes from one to the other.
  gain_ramp m_sent;
};

class OSSIA_EXPORT virtual_audio_parameter final : public audio_parameter
{
  // todo use a flat vector instead for perf
  std::vector<ossia::float_vector> m_audio_data;

public:
  virtual_audio_parameter(int num_channels, ossia::net::node_base& n);

  //! Buffers for another channel count, made off the audio thread.
  struct channels
  {
    std::vector<ossia::float_vector> data;
    ossia::small_vector<std::span<float>, inline_channels> spans;

    // The spans of a copy would be those of the original.
    channels() = default;
    channels(channels&&) noexcept = default;
    channels& operator=(channels&&) noexcept = default;
  };
  [[nodiscard]] channels make_channels(int num_channels) const;
  //! Takes buffers made by make_channels, between two ticks; `c` gets the
  //! previous ones, to be freed off the audio thread.
  void swap_channels(channels& c) noexcept
  {
    std::swap(m_audio_data, c.data);
    std::swap(audio, c.spans);
  }

  //! Changes the channel count; only while the audio callback does not run.
  void set_channels(int num_channels)
  {
    auto c = make_channels(num_channels);
    swap_channels(c);
  }

  //! The buffers are made for the longest tick: only a longer one allocates.
  void set_buffer_size(std::size_t bs)
  {
    for(std::size_t i = 0; i < m_audio_data.size(); i++)
    {
      auto& chan = m_audio_data[i];
      if(chan.size() < bs)
        chan.resize(bs);
      // What a longer buffer left there is not of this one.
      if(const auto had = audio[i].size(); had < bs)
        std::fill(chan.begin() + had, chan.begin() + bs, 0.f);
      audio[i] = {chan.data(), bs};
    }
  }

  void push_value(const audio_port& port) override;

  //! Meters what the graph writes here. Set by the interface thread; the
  //! telemetry arena owns the tap and keeps it alive until the audio thread
  //! can no longer be writing to it.
  std::atomic<ossia::telemetry::meter_tap*> meter{};

  virtual ~virtual_audio_parameter();
};

using audio_mapping = ossia::int_vector;
class OSSIA_EXPORT mapped_audio_parameter final : public audio_parameter
{
public:
  audio_mapping mapping;
  bool is_output{false};
  mapped_audio_parameter(bool output, audio_mapping m, ossia::net::node_base& n);

  [[nodiscard]] int hardware_channel(std::size_t chan) const noexcept override;

  virtual ~mapped_audio_parameter();
};
}
