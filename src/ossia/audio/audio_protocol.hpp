#pragma once
#include <ossia/audio/audio_tick.hpp>
#include <ossia/detail/pod_vector.hpp>
#include <ossia/network/base/protocol.hpp>
#include <ossia/network/generic/generic_device.hpp>

#include <atomic>

namespace ossia
{
class audio_parameter;
class virtual_audio_parameter;
class mapped_audio_parameter;
class OSSIA_EXPORT audio_protocol final : public ossia::net::protocol_base
{
public:
  audio_protocol();
  ~audio_protocol() override;

  // Allocates and mutates the node tree: must not be called from the audio thread.
  void setup_tree(int inputs, int outputs);
  void advance_tick(std::size_t count);
  void setup_buffers(audio_tick_state state);

  // Drops every span pointing into the driver's buffers.
  void clear_buffers() noexcept;

  // Scales every hardware output by the gain of /out/main and of its /out/N,
  // once the whole tick has been summed into them: /out/main is the master and
  // /out/N the channel, whichever address a signal was sent to. A gain change
  // ramps over the buffer, or over the part it was made in when the buffer is
  // played in several, that advance_tick ends.
  void apply_main_gain(const audio_tick_state& state) noexcept;

  // Once the graph is done, before apply_main_gain: adds every bus to the card
  // outputs it is sent to, and meters it.
  void finish_tick(const audio_tick_state& state) noexcept;
  //! The next apply_main_gain starts at the gains of /out/main and /out/N instead of
  //! ramping from the one of its previous call, which may be long ago.
  void reset_main_gain_ramp() noexcept
  {
    m_main_gain_reset.store(true, std::memory_order_relaxed);
    m_read_gain_reset.store(true, std::memory_order_relaxed);
  }

  //! The gains of what the graph reads during a tick of `frames` frames: called
  //! before each, and once its states are applied.
  void update_gains(std::size_t frames) noexcept;
  void pre_tick(std::size_t frames) override;

  bool pull(ossia::net::parameter_base&) override;
  bool push(const ossia::net::parameter_base&, const ossia::value& v) override;
  bool push_bundle(const std::vector<const ossia::net::parameter_base*>&) override;
  bool push_raw(const ossia::net::full_parameter_data&) override;
  bool push_raw_bundle(const std::vector<ossia::net::full_parameter_data>&) override;
  bool observe(ossia::net::parameter_base&, bool) override;
  bool update(ossia::net::node_base& node_base) override;
  void set_device(ossia::net::device_base& dev) override;
  void stop() override;

  void register_parameter(mapped_audio_parameter& p);
  void unregister_parameter(mapped_audio_parameter& p);
  void register_parameter(virtual_audio_parameter& p);
  void unregister_parameter(virtual_audio_parameter& p);

  //! The mapped and virtual ports that the audio callback walks.
  struct ports
  {
    std::vector<ossia::mapped_audio_parameter*> in_mappings;
    std::vector<ossia::mapped_audio_parameter*> out_mappings;
    std::vector<ossia::virtual_audio_parameter*> virtaudio;
  };

  //! By default the callback walks the lists below as they are changed. Once
  //! deferred, it walks its own copy, which only changes through swap_ports:
  //! the lists can then change while the audio runs. Only called while no
  //! callback runs.
  //! A port can be destroyed once the callback no longer reaches it: after
  //! unregister_parameter and swap_ports, and once the addresses of the ports of
  //! the graph that lead to it are cleared, between two ticks as well.
  void defer_port_changes(bool b);
  //! A copy of the lists below, made off the audio thread.
  [[nodiscard]] ports current_ports() const;
  //! Hands the lists to the callback: call it between two ticks. `p` gets the
  //! previous ones, to be freed off the audio thread.
  void swap_ports(ports& p) noexcept;

  //! The longest tick of the engine, which the buses made from then on are
  //! sized for. Also the delay of a loop through a bus.
  void set_max_frames(std::size_t f) noexcept
  {
    m_max_frames.store(f > 0 ? f : 1, std::memory_order_relaxed);
  }
  [[nodiscard]] std::size_t max_frames() const noexcept
  {
    return m_max_frames.load(std::memory_order_relaxed);
  }

  //! Changes along with the list that the callback walks, and the names in it.
  [[nodiscard]] uint64_t buses_revision() const noexcept
  {
    return m_buses_revision.load(std::memory_order_relaxed);
  }

  [[nodiscard]] ossia::net::device_base& get_device() const { return *m_dev; }
  ossia::audio_parameter* main_audio_in{};
  ossia::audio_parameter* main_audio_out{};
  std::vector<ossia::audio_parameter*> audio_ins;
  std::vector<ossia::audio_parameter*> audio_outs;

  //! The mapped and virtual ports, as the interface sees them.
  std::vector<ossia::mapped_audio_parameter*> in_mappings;
  std::vector<ossia::mapped_audio_parameter*> out_mappings;
  std::vector<ossia::virtual_audio_parameter*> virtaudio;

protected:
  ossia::net::device_base* m_dev{};

private:
  void on_node_renamed(const ossia::net::node_base&, const std::string&) noexcept;
  [[nodiscard]] const std::vector<ossia::virtual_audio_parameter*>& buses() const noexcept
  {
    return m_deferred ? m_live.virtaudio : virtaudio;
  }
  void scale_outputs(
      const audio_tick_state& state, std::size_t from, std::size_t count) noexcept;
  //! f(p, gain) for the card outputs, that apply_main_gain scales, with the gain
  //! that goes to each.
  template <typename F>
  void each_output_gain(F f) noexcept;
  //! The same for what the graph can read: the inputs and the buses.
  template <typename F>
  void each_read_gain(F f) noexcept;
  void end_part(const audio_tick_state& state, std::size_t count) noexcept;

  // What the card gave for the tick, and how much of it is played already.
  audio_tick_state m_tick;
  std::size_t m_tick_pos{};
  ports m_live;
  std::atomic<uint64_t> m_buses_revision{1};
  // The callback raises it when the driver asks for more than it announced.
  std::atomic<std::size_t> m_max_frames{512};
  std::atomic_bool m_main_gain_reset{true};
  // For the inputs and the buses.
  std::atomic_bool m_read_gain_reset{true};
  bool m_deferred{};
};

}
