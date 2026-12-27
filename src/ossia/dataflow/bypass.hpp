#pragma once
#include <ossia/dataflow/dataflow_fwd.hpp>
#include <ossia/dataflow/midi_port.hpp>
#include <ossia/dataflow/node_state.hpp>

#include <vector>

namespace ossia
{
struct execution_state;

/**
 * What a node needs to let its input through, made outside of the execution
 * thread. A node without any is silent when bypassed. An input of more channels
 * than there is room for is read once the node has run, which only differs for
 * a node that writes to its inputs.
 */
struct OSSIA_EXPORT bypass_buffers
{
  bypass_buffers(int channels, int frames, int midi_ports = 0);

  std::vector<double> audio;
  value_vector<libremidi::ump> midi;
  //! Storage for the MIDI ports of the node, given to them as it switches
  std::vector<value_vector<libremidi::ump>> ports;

  bypass_route route{};
  //! For a node that stands for several others: one per type of port, and none
  //! of the type of the first one.
  std::vector<bypass_route> more;
  //! Frames of the fade already gone through by the input
  int16_t dry{};
};

//! One execution of a node that is bypassed or fading, in place of its runs.
//! False when the node itself did not run.
OSSIA_EXPORT
bool run_bypassed(graph_node& node, execution_state& e) noexcept;

//! After run_bypassed(), which gave @p ran. The inlets of a node that did not
//! run keep their last value for when it does, as a control is only written
//! when it changes; triggers are not kept.
OSSIA_EXPORT
void teardown_bypassed(graph_node& node, execution_state& e, bool ran) noexcept;
}
