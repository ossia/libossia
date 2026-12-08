#pragma once
#include <ossia/network/value/value.hpp>
#include <ossia/sync/endpoint.hpp>
#include <ossia/sync/messages.hpp>
#include <ossia/sync/smpte.hpp>

#include <ossia_export.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ossia::net
{
class node_base;
class parameter_base;
}

namespace ossia::sync
{
//! The kinds of commands a protocol carries
struct command_families
{
  //! play, stop, pause, resume, deferred_play, fast_forward, rewind,
  //! record_start, record_stop, record_pause, eject, chase, reset, locate,
  //! locate_quarters, shuttle, step
  bool transport{};
  //! cue/go, cue/stop, cue/resume, cue/timed_go, cue/load, cue/release,
  //! cue/go_jam_clock
  bool cues{};
  //! show/all_off, show/restore, ... show/close_path
  bool show{};
  //! set, macro, show_load, key, soft_key
  bool set{};
  bool macro{};
  bool show_load{};
  bool key{};
  bool soft_key{};
  //! clock/start, clock/stop, clock/zero, clock/set, clock/chase_on, clock/chase_off
  bool clock{};
};

//! A command as a node below a protocol's node, and its value; nullopt for
//! one the families do not carry
OSSIA_EXPORT std::optional<std::pair<std::string, ossia::value>>
to_node(const message& m) noexcept;

//! The command a value written to the node at `path` (below a protocol's
//! node) stands for
OSSIA_EXPORT std::optional<message>
from_node(std::string_view path, const ossia::value& v, frame_rate rate) noexcept;

//! The nodes of the commands of these families
OSSIA_EXPORT std::vector<std::string> command_nodes(const command_families& f);

struct endpoint_nodes_options
{
  //! The protocol's node, below the device's root: "mtc", "mmc", ...
  std::string name;
  command_families commands;
  //! It receives a clock: <name> (the position as text), <name>/seconds or
  //! <name>/position, <name>/running, <name>/rate, <name>/tempo
  bool clock{};
  //! Writing a command node sends it
  bool send{};
  //! Commands received set their node and <name>/device
  bool receive{};
  frame_rate rate{frame_rate::fps_25};
  //! The device a written command is addressed to
  uint8_t device{0x7F};
};

/**
 * What an endpoint carries, as nodes of its device: commands both ways, and
 * the clock it receives. Its nodes never go through the device's protocol: a
 * value written to one goes to the endpoint, from whichever thread writes; a
 * value received is set for the listeners. GUI thread otherwise.
 */
class OSSIA_EXPORT endpoint_nodes
{
public:
  endpoint_nodes(
      ossia::net::node_base& root, std::shared_ptr<endpoint> ep,
      endpoint_nodes_options opts);
  ~endpoint_nodes();
  endpoint_nodes(const endpoint_nodes&) = delete;
  endpoint_nodes& operator=(const endpoint_nodes&) = delete;

  //! Sets the nodes of what came in since the last call
  void poll();

  [[nodiscard]] ossia::net::node_base* node() const noexcept { return m_node; }
  [[nodiscard]] const std::shared_ptr<endpoint>& ep() const noexcept { return m_ep; }

private:
  struct command_node
  {
    std::string path;
    ossia::net::parameter_base* param{};
  };
  void on_written(const std::string& path, const ossia::value& v);
  void on_deleted(const ossia::net::node_base&);

  ossia::net::node_base* m_node{};
  std::shared_ptr<endpoint> m_ep;
  endpoint_nodes_options m_opts;
  std::vector<command_node> m_commands;
  ossia::net::parameter_base* m_device{};
  struct
  {
    ossia::net::parameter_base* text{};
    ossia::net::parameter_base* position{};
    ossia::net::parameter_base* running{};
    ossia::net::parameter_base* rate{};
    ossia::net::parameter_base* tempo{};
  } m_clock;
  source_sample m_last{};
};
}
