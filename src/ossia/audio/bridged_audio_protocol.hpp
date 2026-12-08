#pragma once
#include <ossia/audio/audio_bridge.hpp>
#include <ossia/audio/audio_protocol.hpp>

#include <atomic>
#include <memory>
#include <vector>

namespace ossia
{

/**
 * The tree of an audio_protocol, for a sound card that is not the one the
 * engine runs on.
 *
 * The card's own callback calls device_tick; the engine reads the inputs and
 * writes the outputs through two audio_bridge, which cancel the drift between
 * the two clocks. Mapped and virtual parameters work as on the main card.
 */
class OSSIA_EXPORT bridged_audio_protocol final : public audio_protocol
{
public:
  bridged_audio_protocol();
  ~bridged_audio_protocol() override;

  //! Not real-time safe; neither the card nor the engine may be running.
  void prepare(
      int inputs, int outputs, double device_rate, int device_max_block,
      double engine_rate, int engine_max_block, const audio_bridge_config& conf);

  //! The card's audio thread.
  void device_tick(const audio_tick_state& st);

  //! The engine's thread.
  void pre_tick(std::size_t frames) override;
  void post_tick(std::size_t frames) override;

  //! The engine's thread: its rate changed.
  void set_engine_rate(double rate) noexcept;

  //! Where the engine's rate is: followed at each tick once set.
  void follow_engine_rate(const std::atomic<int>* rate) noexcept { m_rate_source = rate; }

  int inputs() const noexcept { return m_inputs; }
  int outputs() const noexcept { return m_outputs; }

  const std::shared_ptr<audio_bridge>& input_bridge() const noexcept { return m_in; }
  const std::shared_ptr<audio_bridge>& output_bridge() const noexcept { return m_out; }

private:
  std::shared_ptr<audio_bridge> m_in;
  std::shared_ptr<audio_bridge> m_out;

  std::vector<float> m_in_storage;
  std::vector<float> m_out_storage;
  std::vector<float*> m_in_ptrs;
  std::vector<float*> m_out_ptrs;
  std::vector<float*> m_dev_ptrs;
  int m_inputs{};
  int m_outputs{};
  int m_engine_max_block{};
  int m_device_max_block{};
  int m_last_frames{};
  const std::atomic<int>* m_rate_source{};
  int m_engine_rate{};

  void update_engine_rate() noexcept;
};

}
