#pragma once
#include <ossia/dataflow/connection.hpp>
#include <ossia/dataflow/typed_value.hpp>

#include <cstdint>

namespace ossia
{
struct init_delay_line
{
  delay_line_type& delay_line;
  void operator()(const audio_port&) const noexcept { delay_line = audio_delay_line{}; }
  void operator()(const value_port&) const noexcept { delay_line = value_delay_line{}; }
  void operator()(const midi_port&) const noexcept { delay_line = midi_delay_line{}; }
  void operator()(const geometry_port&) const noexcept
  {
    delay_line = geometry_delay_line{};
  }
  void operator()() const noexcept { }
};

class graph_interface;
/*
template <typename... Args>
std::shared_ptr<ossia::graph_edge> make_edge(Args&&... args);
*/
// A pure dependency edge does not have in/out ports set
struct OSSIA_EXPORT graph_edge
{
  friend graph_interface;
  /*
  template <typename... Args>
  friend std::shared_ptr<ossia::graph_edge> make_edge(Args&&...);
*/
private:
  graph_edge() = default;
  void count_off(bool b) noexcept;
  void count_stopped(int by) noexcept;

public:
  graph_edge(
      connection c, outlet_ptr pout, inlet_ptr pin, node_ptr pout_node,
      node_ptr pin_node) noexcept;
  ~graph_edge();

  void init() noexcept;
  void clear() noexcept;

  bool delayed() const noexcept
  {
    return con.target<delayed_glutton_connection>()
           || con.target<delayed_strict_connection>();
  }

  //! Where the cable stands among those of its inlet.
  void set_order(int32_t o) noexcept;

  //! A cable that is off is as if it was not there, but the graph keeps it: its
  //! ports do not list it, and the nodes are sorted without it. If they are then
  //! in an order that it cannot be turned on with, they are sorted again at the
  //! start of the next tick when it is.
  //! If it is strict, the nodes that need it do not run, as when the node at the
  //! other end does not.
  //! Execution thread; does not allocate.
  void set_enabled(bool on) noexcept;

  static std::size_t size_of_allocated_memory_by_make_shared() noexcept;

  connection con{};
  outlet_ptr out{};
  inlet_ptr in{};
  node_ptr out_node{};
  node_ptr in_node{};

  //! In the graph, which sets it: what to set for the nodes to be sorted again
  //! when the cable is turned on or off. Null if that needs no other order.
  bool* sort_again{};

  //! The edge only watches its outlet (monitoring, recording): the outlet
  //! still writes to its address, as when nothing is connected to it.
  bool observer{};

  //! See set_enabled. Can be set directly before the edge is in a graph.
  bool off{};

  //! The cables of an inlet are kept in increasing order: a texture is drawn
  //! over those of the cables before it. Those of equal order are in increasing
  //! rank, then in the order they were connected.
  int32_t order{};
  uint32_t rank{};

private:
  //! In graph_node::cables_off
  bool m_counted{};
};
/*
template <typename... Args>
std::shared_ptr<ossia::graph_edge> make_edge(Args&&... args)
{
  return std::shared_ptr<ossia::graph_edge>(
      new ossia::graph_edge(std::forward<Args>(args)...));
}
*/
}
