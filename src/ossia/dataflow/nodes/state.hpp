#pragma once
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/inlet_target.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/editor/scenario/scene_clock.hpp>
#include <ossia/editor/state/state_element.hpp>

#include <vector>

namespace ossia::nodes
{
struct inlet_message
{
  inlet_target target;
  ossia::value value;
};

struct scene_message
{
  //! Which can hold the state that has this message
  std::weak_ptr<ossia::scene_clock> clock;
  scene_request request;
};

struct direct_message
{
  std::shared_ptr<ossia::direct_target> target;
  ossia::value value;
};

//! What a state tells to a seek
struct OSSIA_EXPORT state_seek
{
  state_seek() = default;
  //! Off the audio thread: a seek then allocates nothing
  state_seek(
      const ossia::state& data, const std::vector<inlet_message>& inlets,
      const std::vector<scene_message>& scenes);

  std::vector<ossia::seek_value> values;
  std::vector<ossia::seek_scene> scenes;
  //! The seek has the values sent when the next tick starts: the event which happens
  //! in it does not
  bool sends_values{};
};

struct OSSIA_EXPORT state_writer final : public ossia::graph_node
{
public:
  state_writer(const ossia::state& other);
  state_writer(ossia::state&& other);
  state_writer() = default;

  ~state_writer() override;

  void run(const ossia::token_request&, ossia::exec_state_facade e) noexcept override;
  [[nodiscard]] std::string label() const noexcept override;

  ossia::state data;
  std::vector<ossia::control_message> controls;

  //! Sent in the temporal pass, by state_process.
  std::vector<inlet_message> inlets;
  std::vector<scene_message> scenes;
  std::vector<direct_message> others;
  std::shared_ptr<const ossia::execution_state> execution;
  state_seek seek;
  //! Called on the audio thread once the inlets have been written.
  smallfun::function<void(), 64> written;

  //! Impulses are events, not values.
  void write_inlets(int32_t sample, bool only_values = false) noexcept;
  void write_inlet_events(int32_t sample) noexcept;
  void request_scenes(int32_t sample) noexcept;
  void write_others(int32_t sample) noexcept;

  enum class sent_by : uint8_t
  {
    seek,
    //! The tick which follows sends the rest: impulses, scenes...
    seek_only_values,
    tick
  };
  //! Tells the seek going on that this was sent. The impulses are left out:
  //! they are events, not values.
  void held(ossia::seek_order when, sent_by who = sent_by::seek) noexcept;

  //! Sends the values that wait for a tick since the last seek. Those which set the
  //! same address go to `parts`.
  void send_reached(int32_t sample, ossia::state& parts) noexcept;
  void forget_reached() noexcept;
  //! For the next time it is played only
  bool only_events{};

private:
  void launch_events();
  void make_seek_room();
};

//! Plays a state_writer: what reaches running processes and scenes is sent in
//! the temporal pass, at the sample of the state, and the rest in the graph.
class OSSIA_EXPORT state_process final : public ossia::node_process
{
public:
  explicit state_process(std::shared_ptr<state_writer> writer);
  ~state_process() override;

  void state(const ossia::token_request& tok) override;

private:
  void state_early(const ossia::token_request& tok);
};
}
