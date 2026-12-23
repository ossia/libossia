#pragma once

#include <ossia/audio/audio_tick.hpp>
#include <ossia/audio/gain_ramp.hpp>
#include <ossia/dataflow/audio_port.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/audio_spin_mutex.hpp>
#include <ossia/detail/pod_vector.hpp>
#include <ossia/network/base/parameter.hpp>
#include <ossia/network/value/value.hpp>

#include <atomic>
#include <span>
#include <vector>

namespace ossia::telemetry
{
struct meter_tap;
}

namespace ossia
{
class audio_protocol;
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
    push,     //!< on what the graph writes
    pull,     //!< on what the graph reads (inputs)
    external, //!< by whoever owns the buffers, after the sum (/out/main, /out/N, buses)
  } stage{gain_stage::push};

  [[nodiscard]] virtual int hardware_channel(std::size_t chan) const noexcept;
  //! The gain of what the graph reads on a channel, from any thread.
  [[nodiscard]] double read_gain(std::size_t chan) const noexcept;

  //! A gain over the frames a node reads: `from + step * i`.
  struct sample_gain
  {
    double from{1.};
    double step{};
    [[nodiscard]] double operator()(std::size_t i) const noexcept
    {
      return from + step * double(i);
    }
  };
  //! The same on the audio thread, over the frames of the tick.
  [[nodiscard]] sample_gain read_ramp(std::size_t chan) const noexcept;

  explicit audio_parameter(ossia::net::node_base& n);

  //! Linear gain, readable from any thread.
  [[nodiscard]] float gain() const noexcept
  {
    return m_gain.load(std::memory_order_relaxed);
  }

  virtual ~audio_parameter();

  //! Adds to `res` what a node that runs now would read.
  virtual void clone_value(audio_vector& res) const;
  virtual void push_value(const audio_port& port);

  //! Adds to `res` what a node reads during a tick. `written` is what the
  //! graph wrote to the parameter so far in the tick and has not pushed yet,
  //! if any. With `feedback`, the reader runs before a node that writes to
  //! what it reads: it gets what that node wrote one engine buffer ago.
  virtual void
  read_tick(audio_vector& res, const audio_port* written, bool feedback) const;
  //! What a node that runs after one of its own readers writes.
  virtual void push_feedback(const audio_port& port);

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
  friend class virtual_audio_parameter;

  [[nodiscard]] static sample_gain
  over(const gain_ramp& r, std::size_t frames) noexcept
  {
    const double from = r.from;
    const double to = r.after(frames);
    if(from == to || frames == 0)
      return {to, 0.};
    const double step = (to - from) / double(frames);
    return {from + step, step};
  }

  std::atomic<float> m_gain{1.f};
  //! Moved forward by the protocol: the gain that the graph reads with, known at
  //! the start of a tick, and the one that the card gets, known at its end.
  //! For /in/N and /out/N, with the gain of /in/main and /out/main: two ramps would
  //! let some sound through when a mute goes from one to the other.
  gain_ramp m_read;
  gain_ramp m_sent;
  bool m_in_buffer{};
  //! How many frames the graph reads, from the current one on.
  std::size_t m_read_frames{};
};

using audio_mapping = ossia::int_vector;

//! A bus: what the graph writes to it is summed, and what reads it gets the
//! sum. It may also start each tick from channels of the sound card, and be
//! added to some of the card's outputs. It is summed without its gain, that
//! those who read it and the outputs apply.
class OSSIA_EXPORT virtual_audio_parameter final : public audio_parameter
{
  struct card_input
  {
    const float* samples{};
    const audio_parameter* trim{};
  };
  // What the graph wrote during the tick. A part of the tick that is done holds
  // what went out: with the inputs of the card, after the gain.
  std::vector<ossia::float_vector> m_audio_data;
  // Where each channel starts from, for the tick.
  std::vector<card_input> m_inputs;
  // Rings of two times m_max_frames: a loop through the bus is delayed by
  // m_max_frames, whatever the size of the ticks.
  std::vector<ossia::float_vector> m_feedback;
  std::size_t m_feedback_pos{};
  std::size_t m_max_frames{};
  std::size_t m_tick_frames{};
  //! How far into the tick the graph is, when it runs it in several parts.
  std::size_t m_offset{};
  //! How many frames of m_audio_data may not be zero, from the start.
  std::size_t m_data_frames{};
  //! For how many frames the rings are still to be cleared.
  std::size_t m_feedback_frames{};
  friend class audio_protocol;

  void clear_data() noexcept;
  void clear_feedback() noexcept;
  void begin_tick(std::size_t frames);
  //! Adds the next `count` frames to the card outputs, and meters them.
  void send_part(const audio_tick_state& state, std::size_t count) noexcept;
  void end_tick() noexcept;
  //! The gain of a card input: `ramp` is the read or the sent one.
  [[nodiscard]] sample_gain input_gain(
      std::size_t chan, gain_ramp audio_parameter::*ramp,
      std::size_t frames) const noexcept;

public:
  virtual_audio_parameter(int num_channels, ossia::net::node_base& n);

  //! The card input each channel starts from, and the card output it is
  //! added to: empty for none, an entry that is negative or past the card's
  //! channels for none on that channel. Changed between two ticks only.
  audio_mapping input_mapping;
  audio_mapping output_mapping;

  //! Buffers for another channel count, made off the audio thread.
  struct channels
  {
    std::vector<ossia::float_vector> data;
    std::vector<card_input> inputs;
    std::vector<ossia::float_vector> feedback;
    ossia::small_vector<std::span<float>, inline_channels> spans;
    std::size_t max_frames{};

    // The spans of a copy would be those of the original.
    channels() = default;
    channels(channels&&) noexcept = default;
    channels& operator=(channels&&) noexcept = default;
  };
  //! Buffers for ticks of up to `max_frames` frames.
  [[nodiscard]] static channels
  allocate_channels(std::size_t num_channels, std::size_t max_frames);
  [[nodiscard]] channels make_channels(int num_channels) const;
  //! Takes buffers made by make_channels, between two ticks; `c` gets the
  //! previous ones, to be freed off the audio thread.
  void swap_channels(channels& c) noexcept
  {
    std::swap(m_audio_data, c.data);
    std::swap(m_inputs, c.inputs);
    std::swap(m_feedback, c.feedback);
    std::swap(audio, c.spans);
    std::swap(m_max_frames, c.max_frames);
    m_feedback_pos = 0;
    m_feedback_frames = 0;
    m_data_frames = 0;
  }

  //! Changes the channel count; only while the audio callback does not run.
  void set_channels(int num_channels);

  void clone_value(audio_vector& res) const override { read_tick(res, nullptr, false); }
  void push_value(const audio_port& port) override;
  void read_tick(
      audio_vector& res, const audio_port* written, bool feedback) const override;
  void push_feedback(const audio_port& port) override;

  //! Meters the bus once each tick is done. Set by the interface thread; the
  //! telemetry arena owns the tap and keeps it alive until the audio thread
  //! can no longer be writing to it.
  std::atomic<ossia::telemetry::meter_tap*> meter{};

  //! For the execution policies that let several threads write to a bus.
  ossia::audio_spin_mutex mix_mutex;

  virtual ~virtual_audio_parameter();

private:
  //! Whether the graph wrote to the bus during the current tick.
  bool m_written{};
};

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
