#pragma once
#include <ossia/detail/lockfree_queue.hpp>
#include <ossia/network/base/device.hpp>
#include <ossia/network/base/parameter.hpp>
#include <ossia/network/base/protocol.hpp>
#include <ossia/network/common/parameter_properties.hpp>
#include <ossia/network/context_functions.hpp>
#include <ossia/network/domain/domain.hpp>
#include <ossia/network/value/value.hpp>
#include <ossia/protocols/midi/detail/channel.hpp>
#include <ossia/protocols/midi/midi_stream.hpp>

#include <ossia/network/common/raw_listener.hpp>

#include <libremidi/api.hpp>
#include <libremidi/configurations.hpp>
#include <libremidi/detail/conversion.hpp>
#include <libremidi/message.hpp>
#include <libremidi/types.hpp>
#include <libremidi/observer_configuration.hpp>
#include <libremidi/ump.hpp>

#include <array>
#include <atomic>
#include <cassert>
namespace libremidi
{
class midi_in;
class midi_out;
struct input_configuration;
struct output_configuration;
struct message;
}
namespace ossia::net::midi
{
class midi_device;
struct OSSIA_EXPORT midi_info
{
  enum class Type
  {
    Input,
    Output
  };

  midi_info() = default;
  midi_info(const libremidi::input_port& p, bool v)
      : type{Type::Input}
      , handle{p}
      , is_virtual{v}
  {
  }
  midi_info(const libremidi::output_port& p, bool v)
      : type{Type::Output}
      , handle{p}
      , is_virtual{v}
  {
  }

  midi_info(Type t, const libremidi::port_information& p, bool v)
      : type{t}
      , handle{p}
      , is_virtual{v}
  {
  }

  Type type{};
  libremidi::port_information handle{};
  bool is_virtual{};
};

struct midi_protocol_configuration
{
  std::string device_name;
  bool velocity_zero_is_note_off{};

  //! What the messages of an input give on the device's MIDI port for bank
  //! select, data entry and parameter selection controllers: themselves
  //! (raw), or MIDI 2 registered / assignable controllers and program changes
  //! with their bank (semantic).
  libremidi::controller_translation controllers{libremidi::controller_translation::raw};
};

class OSSIA_EXPORT midi_protocol final
    : public ossia::net::protocol_base
    , public Nano::Observer
    , public midi_stream
{
public:
  explicit midi_protocol(
      ossia::net::network_context_ptr, midi_protocol_configuration,
      libremidi::input_configuration&, libremidi::input_api_configuration midi_api);
  explicit midi_protocol(
      ossia::net::network_context_ptr, midi_protocol_configuration,
      libremidi::output_configuration&, libremidi::output_api_configuration midi_api);
  // Convenience overload: builds a midi_protocol from a midi_info
  // and immediately opens the described port.
  explicit midi_protocol(ossia::net::network_context_ptr, midi_info);
  ~midi_protocol();

  bool set_info(midi_info);
  midi_info get_info() const;

  int64_t get_timestamp() const noexcept;

  static std::string
  get_midi_port_name(ossia::net::device_base* dev, const midi_info& info);

  static std::vector<midi_info> scan(libremidi::API = libremidi::API::UNSPECIFIED);

  void push_value(const libremidi::message&) override;
  //! Sends raw bytes without building a message
  void push_bytes(std::span<const uint8_t> bytes) noexcept;
  void push_value(const libremidi::ump&) override;

  void enable_registration() override;

  bool learning() const;
  void set_learning(bool);

  libremidi::midi_in* midi_in() const noexcept override { return m_input.get(); }

  //! System common and real-time messages and system exclusive (MTC, clock,
  //! MMC, MSC), on the MIDI thread, timestamped with std::chrono::steady_clock
  ossia::net::raw_listener_set system_listeners;

  //! A channel node stands for its channel; everything else for the whole
  //! stream.
  std::optional<int> stream_channel(const node_base& n) const noexcept override;

private:
  ossia::net::network_context_ptr m_context;
  std::unique_ptr<libremidi::midi_in> m_input;
  std::unique_ptr<libremidi::midi_out> m_output;

  std::array<midi_channel, 16> m_channels;

  midi_protocol_configuration m_config{};
  midi_info m_info{};
  midi_device* m_dev{};
  bool m_registers{};
  std::atomic_bool m_learning{};

  friend class midi_device;
  friend class midi_parameter;
  bool pull(ossia::net::parameter_base&) override;
  bool push(const ossia::net::parameter_base&, const ossia::value& v) override;
  bool push_raw(const ossia::net::full_parameter_data& parameter_base) override;
  bool observe(ossia::net::parameter_base&, bool) override;
  bool update(ossia::net::node_base& node_base) override;
  void set_device(ossia::net::device_base& dev) override;

  void register_parameter(midi_parameter& adrs);
  void unregister_parameter(midi_parameter& adrs);
  void register_parameter_base(const ossia::net::parameter_base& adrs);
  void unregister_parameter_base(const ossia::net::parameter_base& adrs);
  void register_node_base(const ossia::net::node_base& adrs);
  void unregister_node_base(const ossia::net::node_base& adrs);
  void value_callback(
      bool observed, ossia::net::parameter_base& param, const ossia::value& val);

  void midi_callback(libremidi::message&&);
  void on_learn(const libremidi::message& m);
  void on_conversion_error(const stdx::error& e);

  libremidi::midi1_to_midi2 to_midi2;
  //! One bit per kind of conversion error already logged: the input callback
  //! reports each kind once.
  uint32_t m_conversion_errors{};
};
}
