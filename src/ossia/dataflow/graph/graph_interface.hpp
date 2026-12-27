#pragma once
#include <ossia/dataflow/dataflow_fwd.hpp>
#include <ossia/dataflow/graph_edge.hpp>
#include <ossia/dataflow/transport.hpp>
#include <ossia/detail/audio_spin_mutex.hpp>
#include <ossia/detail/logger_fwd.hpp>
#include <ossia/detail/small_vector.hpp>

#include <span>
#include <vector>

#include <smallfun.hpp>

namespace spdlog
{
class logger;
}
namespace ossia
{
struct edge_pool;
struct bench_state;
struct connection;
class time_interval;
class OSSIA_EXPORT graph_interface
{
public:
  graph_interface();
  virtual ~graph_interface();
  /* [[deprecated]] */ virtual void add_node(ossia::node_ptr) = 0;
  /* [[deprecated]] */ virtual void remove_node(const ossia::node_ptr&) = 0;
  /* [[deprecated]] */ virtual void connect(ossia::edge_ptr) = 0;
  /* [[deprecated]] */ virtual void disconnect(const ossia::edge_ptr&) = 0;
  /* [[deprecated]] */ virtual void disconnect(ossia::graph_edge*) = 0;
  /* [[deprecated]] */ virtual void mark_dirty() = 0;

  [[nodiscard]] virtual ossia::small_vector<ossia::graph_edge*, 8>
  edges_off(const ossia::graph_node&) const = 0;

  virtual void state(execution_state& e) = 0;

  virtual void clear() = 0;

  virtual void print(std::ostream&) = 0;

  [[nodiscard]] virtual std::span<ossia::graph_node* const> get_nodes() const noexcept
      = 0;

  std::shared_ptr<edge_pool> pool;

  ossia::edge_ptr allocate_edge(
      connection c, outlet_ptr pout, inlet_ptr pin, node_ptr pout_node,
      node_ptr pin_node);
};

struct graph_setup_options
{
  enum
  {
    StaticFixed,
    StaticBFS,
    StaticTC,
    Dynamic
  } scheduling{};
  enum
  {
    Creation,
    XY,
    YX,
    Temporal
  } order{};
  enum
  {
    Merge,
    Append,
    Replace
  } merge{};

  bool parallel{};
  int parallel_threads = 8;
  std::shared_ptr<ossia::logger_type> log{};
  //! Times the nodes that have a tap. The Dynamic scheduling does not.
  std::shared_ptr<bench_state> bench{};
};

struct tick_setup_options
{
  enum
  {
    Default,
    Ordered,
    Priorized,
    Merged,
    MergedThreaded,
    DirectThreaded
  } commit{};
  enum
  {
    Buffer,
    ScoreAccurate,
    Precise
  } tick{};
};

OSSIA_EXPORT
std::shared_ptr<ossia::graph_interface> make_graph(const graph_setup_options&);

/**
 * Stops, on the devices they are bound to, the notes the MIDI outlets of the
 * graph hold. For when the graph stops being run while they sound: a pause,
 * or the end of the execution. The outlets still hold them: a node that goes
 * on later ends its notes itself.
 */
OSSIA_EXPORT
void release_held_notes(const graph_interface&, execution_state&);

}
