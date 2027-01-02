#pragma once
#include <ossia/dataflow/dataflow_fwd.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/midi_note_tracker.hpp>
#include <ossia/dataflow/value_vector.hpp>
#include <ossia/detail/lockfree_queue.hpp>
#include <ossia/detail/ptr_set.hpp>
#include <ossia/network/base/device.hpp>
#if defined(OSSIA_SMALL_VECTOR)
#include <libremidi/message.hpp>
#else
namespace libremidi
{
struct message;
}
#endif
namespace ossia
{
namespace net::midi
{
class midi_protocol;
class midi_stream;
class midi_parameter;
}
class state;
class message_queue;
class audio_parameter;
struct typed_value;
struct timed_value;
struct local_pull_visitor;
struct global_pull_visitor;
struct state_exec_visitor;
struct execution_state_policy;
struct OSSIA_EXPORT execution_state : public Nano::Observer
{
  execution_state();
  execution_state(const execution_state&) = delete;
  execution_state(execution_state&&) = delete;
  execution_state& operator=(const execution_state&) = delete;
  execution_state& operator=(execution_state&&) = delete;
  ~execution_state();

  void set_policy(const tick_setup_options&);

  /// To be called from the edition thread ///
  void register_device(ossia::net::device_base* d);
  void unregister_device(net::device_base* d);

  const ossia::small_vector<ossia::net::device_base*, 4>& edit_devices() const noexcept
  {
    return m_devices_edit;
  }

  /// To be called from the execution thread ///
  void register_port(const ossia::inlet& port);
  void register_port(const ossia::outlet& port);
  void unregister_port(const ossia::inlet& port);
  void unregister_port(const ossia::outlet& port);

  //! Stops on the device a MIDI outlet is bound to the notes it holds
  void release_held_notes(const ossia::outlet& port);
  //! Stops in a MIDI inlet the notes it got from its address and that are
  //! still held, for when it stops reading the address while bound to it
  void release_held_notes(const ossia::inlet& port);

  //! The notes a device it is bound to gave to an inlet, null if none
  const ossia::midi_note_tracker* held_notes(const ossia::inlet& port) const noexcept;

  //! How an inlet reads its address: a combination of inlet::source_flags. Only
  //! a change of address_listened, for a value inlet, can allocate.
  void set_address_use(ossia::inlet& port, uint8_t flags);

  //! What reached the parameter for an inlet with address_mixed
  void copy_new_values(ossia::net::parameter_base& param, ossia::inlet& in);

  const ossia::small_vector<ossia::net::device_base*, 4>& exec_devices() const noexcept
  {
    return m_devices_exec;
  }

  ossia::net::node_base* find_node(std::string_view name) const noexcept
  {
    for(auto dev : m_devices_exec)
    {
      if(auto res = ossia::net::find_node(dev->get_root_node(), name))
        return res;
    }
    return nullptr;
  }

  template <typename T>
  auto get_value_or(std::string_view v, const T& val) noexcept
  {
    if(auto node = find_node(v))
      return ossia::convert<T>(node->get_parameter()->value());
    return val;
  }

  void begin_tick();

  //! Adds the values pushed to the parameters since begin_tick() to what the
  //! inlets reading them get in this tick. A value is received once: the next
  //! begin_tick() does not give it again.
  void receive_new_values();
  //! Once the states of a tick have run: what they sent to addresses reaches
  //! the nodes of that tick.
  void apply_states();
  //! Changes when the audio devices get or lose buses, and when an inlet starts or
  //! stops reading its address.
  [[nodiscard]] uint64_t audio_buses_revision() const noexcept;

  void clear_devices();
  void reset();

  void advance_tick(std::size_t);
  void apply_device_changes();

  void find_and_copy(ossia::net::parameter_base& addr, inlet& in);
  void copy_from_global(ossia::net::parameter_base& addr, inlet& in);
  void copy_from_global_node(ossia::net::node_base& addr, inlet& in);

  void insert(ossia::net::parameter_base& dest, const ossia::value_port& v);
  void insert(ossia::audio_parameter& dest, const audio_port& v);
  void insert_feedback(ossia::audio_parameter& dest, const audio_port& v);
  void insert(ossia::net::midi::midi_parameter& dest, const midi_port& v);

  void commit();

  bool in_local_scope(ossia::net::parameter_base& other) const;

  int sampleRate{44100};
  //! Frames of the current tick, written by the audio thread on each one.
  int bufferSize{64};
  //! Frames the engine was configured for. Ticks can be shorter for a while
  //! (another client of the audio server imposing its block size), so nodes
  //! created meanwhile size their fixed buffers from setupBufferSize().
  int maxBufferSize{};
  [[nodiscard]] int setupBufferSize() const noexcept
  {
    return bufferSize > maxBufferSize ? bufferSize : maxBufferSize;
  }
  //! Frames the audio backend reports between the hardware and the engine.
  int inputLatency{};
  int outputLatency{};
  double modelToSamplesRatio{1.};
  double samplesToModelRatio{1.};
  int64_t samples_since_start{};
  uint64_t tick_index{};
  double start_date{}; // in ns, for vst
  double cur_date{};

#if !defined(OSSIA_TESTING)
private:
#endif
  void init_midi_timings();
  void get_new_values();

  void register_parameter(ossia::net::parameter_base& p);
  void unregister_parameter(ossia::net::parameter_base& p);
  void register_midi_parameter(net::midi::midi_stream& p);
  void unregister_midi_parameter(net::midi::midi_stream* p);
  void register_midi_inlet(const ossia::inlet& port, net::midi::midi_stream& p);
  ossia::small_vector<ossia::net::device_base*, 4> m_devices_edit;
  ossia::small_vector<ossia::net::device_base*, 4> m_devices_exec;
  struct device_operation
  {
    enum
    {
      REGISTER,
      UNREGISTER
    } operation{};
    ossia::net::device_base* device{};
    //! The device's MIDI stream, if it has one, taken while the device is
    //! alive: an unregistered device may be destroyed before the operation
    //! is applied.
    ossia::net::midi::midi_stream* midi{};
  };
  ossia::spsc_queue<device_operation> m_device_change_queue;

  std::list<message_queue> m_valueQueues;

  ossia::ptr_map<ossia::net::parameter_base*, value_vector<ossia::value>>
      m_receivedValues;

  struct received_midi_state
  {
    value_vector<libremidi::ump> messages;
    int64_t last_buffer_start{};
    int64_t current_buffer_start{};
    int count{};
  };

  ossia::ptr_map<ossia::net::midi::midi_stream*, received_midi_state> m_receivedMidi;
  //! The stream each MIDI inlet registered with. Unregistering an inlet goes
  //! through this rather than its address: the device the address points into
  //! may be destroyed by then.
  struct midi_inlet_binding
  {
    ossia::net::midi::midi_stream* stream{};
    //! The notes the inlet got from its address and that are not yet stopped:
    //! an inlet that stops reading it never sees their note offs, and whatever
    //! plays them would hold them. They are stopped in the inlet instead.
    ossia::midi_note_tracker held;
  };
  ossia::ptr_map<const ossia::inlet*, midi_inlet_binding> m_midiInlets;
  void track_midi_input(const ossia::inlet& in, std::size_t from);
  static void release_midi_input(const ossia::inlet& in, midi_inlet_binding& b);

  //! Where each MIDI outlet bound to a device sends, to stop there the notes
  //! the outlet holds when it is unbound. Kept here for the same reason: the
  //! address cannot be followed once its device may be gone.
  struct midi_outlet_binding
  {
    ossia::net::midi::midi_stream* stream{};
    //! 1-16 when the outlet is bound to one channel of the stream
    int channel{};
  };
  ossia::ptr_map<const ossia::outlet*, midi_outlet_binding> m_midiOutlets;

  friend struct local_pull_visitor;
  friend struct global_pull_visitor;
  friend struct global_pull_node_visitor;
  friend struct state_exec_visitor;

  std::unique_ptr<execution_state_policy> m_policy;
  uint64_t m_addressUses{};
};
}
