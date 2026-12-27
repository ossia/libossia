#pragma once
#include <cstdint>
#if SIZE_MAX == 0xFFFFFFFF // 32-bit
#include <ossia/dataflow/audio_port.hpp>
#include <ossia/dataflow/midi_port.hpp>
#include <ossia/dataflow/value_port.hpp>
#endif

#include <ossia/dataflow/dataflow_fwd.hpp>
#include <ossia/dataflow/exec_state_facade.hpp>
#include <ossia/dataflow/node_state.hpp>
#include <ossia/dataflow/token_request.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/detail/string_view.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>

namespace ossia
{
class graph;
namespace telemetry
{
struct bench_tap;
}
struct bypass_buffers;
struct timed_value;
struct typed_value;
class state;
using token_request_vec = ossia::small_vector<token_request, 4>;
using simple_token_request_vec = ossia::small_vector<simple_token_request, 4>;
inline bool operator==(const token_request_vec& lhs, const simple_token_request_vec& rhs)
{
  if(lhs.size() != rhs.size())
    return false;

  auto it1 = lhs.begin();
  auto it2 = rhs.begin();
  auto e1 = lhs.end();
  for(; it1 < e1; ++it1, ++it2)
  {
    if(*it1 == *it2)
      continue;
    else
      return false;
  }
  return true;
}

inline bool operator!=(const token_request_vec& lhs, const simple_token_request_vec& rhs)
{
  if(lhs.size() != rhs.size())
    return true;

  auto it1 = lhs.begin();
  auto it2 = rhs.begin();
  auto e1 = lhs.end();
  for(; it1 < e1; ++it1, ++it2)
  {
    if(*it1 != *it2)
      continue;
    else
      return false;
  }
  return true;
}
inline bool operator==(const simple_token_request_vec& lhs, const token_request_vec& rhs)
{
  return rhs == lhs;
}
inline bool operator!=(const simple_token_request_vec& lhs, const token_request_vec& rhs)
{
  return rhs != lhs;
}

using inlets = ossia::small_vector<inlet_ptr, 2>;
using outlets = ossia::small_vector<outlet_ptr, 2>;
/*
class inlet_iterator
{
  using iterator_category = std::forward_iterator_tag;
  using value_type = ossia::inlet*;
  using difference_type = std::ptrdiff_t;
  using pointer = ossia::inlet**;
  using reference = ossia::inlet*&;
private:
  ossia::small_vector<const inlets*, 2> m_parent{};
  std::size_t m_index{};
public:
  explicit inlet_iterator(const inlets* parent, std::size_t index) noexcept
  : m_parent{parent}
  , m_index{index}
  {

  }

  inlet* operator*() const noexcept
  { return (*m_parent.back())[m_index]; }
  bool operator==(const inlet_iterator& other) const noexcept
  { return m_parent == other.m_parent && m_index == other.m_index; }
  bool operator!=(const inlet_iterator& other) const noexcept
  { return !(*this == other); }

  inlet_iterator operator++(int) noexcept
  {
      auto ret = *this;
      ++*this;
      return ret;
  }
  inlet_iterator& operator++() noexcept
  {

      return *this;
  }
};
*/

class step_gate;
class OSSIA_EXPORT graph_node
{
public:
  graph_node() noexcept;
  virtual ~graph_node();

  [[nodiscard]] bool enabled() const noexcept { return !requested_tokens.empty(); }

  [[nodiscard]] bool executed() const noexcept { return m_executed; }

  //! The next token requested starts a run.
  void set_start_discontinuous(bool b) noexcept
  {
    mark_next_request(starts_run, b);
  }
  //! The run is cut at the end of the last token requested; of the next one
  //! when none is.
  void set_end_discontinuous(bool b) noexcept
  {
    const bool requested = !requested_tokens.empty();
    if(requested)
      requested_tokens.back().end_discontinuous = b;
    mark_next_request(ends_run, b && !requested);
  }

  virtual void prepare(const execution_state& st) noexcept;
  // Called once after port init, before all token slices of one graph execution.
  virtual void begin_execution() noexcept { }
  [[nodiscard]] virtual bool consumes(const execution_state&) const noexcept;
  virtual void run(const token_request&, exec_state_facade) noexcept;
  [[nodiscard]] virtual std::string label() const noexcept = 0;

  [[nodiscard]] bool has_port_inputs() const noexcept;
  [[nodiscard]] bool has_global_inputs() const noexcept;
  [[nodiscard]] bool has_local_inputs(const execution_state& st) const noexcept;

  [[nodiscard]] const inlets& root_inputs() const noexcept { return m_inlets; }
  [[nodiscard]] const outlets& root_outputs() const noexcept { return m_outlets; }
  inlets& root_inputs() noexcept { return m_inlets; }
  outlets& root_outputs() noexcept { return m_outlets; }

  virtual void clear() noexcept;

  [[nodiscard]] bool start_discontinuous() const noexcept
  {
    return m_next_request & starts_run;
  }
  [[nodiscard]] bool end_discontinuous() const noexcept
  {
    return (m_next_request & ends_run)
           || (!requested_tokens.empty() && requested_tokens.back().end_discontinuous);
  }

  void set_executed(bool b) noexcept { m_executed = b; }

  void request(const ossia::token_request& req) noexcept;

  //! What a node whose process requests a token more when it stops may get in a
  //! buffer: eight runs of it.
  static constexpr std::size_t split_requests = 16;
  //! Off the audio thread, for a node that is known to get several tokens in a
  //! buffer: the first such buffer then has room for them. Nothing asks for it on
  //! the audio thread but the first time a node without that much room gets more
  //! than it has, which gives it split_requests. Those beyond are refused.
  void reserve_requests(std::size_t count) { requested_tokens.reserve(count); }
  //! The same for a node that plays, between two buffers: the room it had is
  //! left in the argument, to be freed elsewhere.
  void swap_requests_room(token_request_vec& room) noexcept
  {
    if(room.capacity() <= requested_tokens.capacity())
      return;
    room.assign(requested_tokens.begin(), requested_tokens.end());
    // Not swap(), which exchanges the elements of a small_vector one by one
    token_request_vec before = std::move(requested_tokens);
    requested_tokens = std::move(room);
    // What is not on the heap is copied
    before.clear();
    room = std::move(before);
  }

  //! Requests a token of no length where the last one requested ends, for a
  //! node that has something to send when its process stops.
  void request_stop_token() noexcept;
  //! Before run(): where the tick about to run starts on the timeline
  void begin_request(const ossia::token_request& req, execution_state& st) noexcept;
  //! After run(): the frames the tick that ran pushed through the node
  void process_time(const ossia::token_request& req, execution_state& st) noexcept;

  //! The tokens requested are dropped; the notes to stop before them are not.
  void disable() noexcept
  {
    if(m_stop_requested) [[unlikely]]
      keep_notes_to_stop();
    keep_position_changes();
    requested_tokens.clear();
  }

  //! For tokens that the node does not run: the next one requested tells it
  //! that it does not go on from the last one it ran, and of the restarts.
  void keep_position_changes() noexcept
  {
    for(const auto& t : requested_tokens)
      keep_position_changes(t);
  }
  void keep_position_changes(const token_request& t) noexcept
  {
    if(t.restarts) [[unlikely]]
      m_next_request |= restarts_node;
    if(t.discontinuity || t.date != t.prev_date)
      m_next_request |= jumps;
    token_missed(t);
  }

  //! A token that the node does not run, being muted, bypassed or disabled,
  //! for those that must know more than where the next one starts.
  virtual void token_missed(const token_request&) noexcept;

  void set_logging(bool b) noexcept { m_logging = b; }
  [[nodiscard]] bool logged() const noexcept { return m_logging; }

  //! A muted node no longer runs: the notes it holds are released.
  void set_mute(bool b) noexcept
  {
    m_muted = b;
    if(b)
      request_note_release();
  }
  [[nodiscard]] bool muted() const noexcept { return m_muted; }

  /**
   * A bypassed node no longer runs: what enters the inlet of the route comes
   * out of its outlet unchanged, and its other outlets give nothing. Its sound
   * fades from one to the other, during which the node still runs; the notes
   * it was given and those it holds are released.
   *
   * What it holds in memory is kept: a delay still has its content when it
   * runs again. A node that is also muted is muted.
   *
   * The route is only followed by a node that has bypass_buffers.
   */
  void set_bypass(bool b, bypass_route route = {}) noexcept;
  [[nodiscard]] bool bypassed() const noexcept { return m_bypass.bypassed; }
  [[nodiscard]] node_state state() const noexcept
  {
    return m_muted               ? node_state::muted
           : m_bypass.bypassed ? node_state::bypassed
                               : node_state::active;
  }

  //! Gives the node what its fades use, made outside of the execution thread.
  //! What it had, if anything, is left in @p b, to be released there too.
  void set_bypass_buffers(std::unique_ptr<bypass_buffers>& b) noexcept;
  [[nodiscard]] bypass_buffers* bypass_storage() const noexcept
  {
    return m_bypass_buffers.get();
  }

  //! Where the input goes through; not valid if it does not.
  [[nodiscard]] bypass_route passing_route() const noexcept;

  /**
   * The inlet whose content is what \p out has: that of a node that forwards,
   * or of the route of a bypassed one. Null for what the node makes.
   */
  [[nodiscard]] const ossia::inlet* passed_inlet(const ossia::outlet& out) const noexcept;

  bypass_control& bypass_state() noexcept { return m_bypass; }
  [[nodiscard]] const bypass_control& bypass_state() const noexcept { return m_bypass; }

  /**
   * Called for each request in place of run() while the node is bypassed, for
   * the nodes whose inputs and outputs are not in their ports (textures...).
   * The ports themselves are passed through by the graph.
   */
  virtual void
  run_pass_through(const token_request&, bypass_route, exec_state_facade) noexcept;

  /**
   * Indicates that the node implementation does manipulate the floating-point environment
   */
  [[nodiscard]]
  bool not_fp_safe() const noexcept
  {
    return m_not_fp_safe;
  }
  void set_not_fp_safe() noexcept { m_not_fp_safe = true; }

  /**
   * Indicates that the node implementation must always be scheduled on the same thread.
   * Main use case: QJSEngine which is not thread-safe.
   */
  [[nodiscard]]
  bool not_threadable() const noexcept
  {
    return m_not_threadable;
  }

  /**
   * Number of frames (physical time) processed through this node since the start 
   * of the current execution.
   */
  [[nodiscard]]
  int64_t processed_frames() const noexcept
  {
    return m_processed_frames;
  }

  /**
   * Where the playhead sits on the timeline, in frames, at the first sample of
   * the current tick.
   *
   * Distinct from processed_frames(): that counts audio pushed through the node
   * and only ever rises, which is what a steady counter should do. This one
   * follows the transport and goes back down when the timeline runs backwards.
   * A plug-in wants the transport position, not the counter.
   *
   * Set before run(), by begin_request(). In frames at the tick's speed: at
   * the tick's tempo, which carries the speed, they make its musical position.
   */
  [[nodiscard]]
  int64_t transport_frames() const noexcept
  {
    return m_transport_frames;
  }

  virtual void all_notes_off() noexcept;

  /**
   * The inlet whose content \p out hands over as it is, for a node that only
   * passes it on; null for a node that computes what it outputs.
   *
   * Textures and geometries are not in the ports: whoever renders follows this
   * to the nodes that make them.
   */
  [[nodiscard]] virtual const ossia::inlet*
  forwarded_inlet(const ossia::outlet& out) const noexcept;

  /**
   * The process this node plays for has stopped: the notes its MIDI outlets
   * hold from the ticks requested so far are to be stopped by the graph.
   *
   * The node may still run those ticks, and may be started again and given new
   * ones within the same graph execution, several times: the next token
   * requested carries it, so that what is played from there is not stopped.
   */
  void request_note_release() noexcept
  {
    m_next_request |= releases_notes;
    m_stop_requested = true;
  }

  /**
   * all_notes_off(), once the tokens requested so far have run: a run stopped
   * inside a buffer still has its last tokens to play. At once if there are none.
   */
  void request_all_notes_off() noexcept
  {
    if(requested_tokens.empty())
    {
      all_notes_off();
      return;
    }
    m_next_request |= stops_notes;
    m_stop_requested = true;
  }

  /**
   * The process this node plays for starts: the next token requested says so,
   * and the node forgets there what the runs before left. Those may still have
   * tokens to run, and several runs may start before the graph executes.
   */
  void request_restart() noexcept { m_next_request |= restarts_node; }

  //! Whether one of these was requested since the last graph execution.
  [[nodiscard]] bool stop_requested() const noexcept { return m_stop_requested; }

  struct notes_to_stop
  {
    bool release{};
    bool all_off{};
  };
  //! What is left to do once the node has run: requested after its last token,
  //! or before one that did not run.
  [[nodiscard]] notes_to_stop take_notes_to_stop() noexcept;

protected:
  // Next to the size of requested_tokens: it is all that is read, at each buffer,
  // of the nodes that do not play.
  bypass_control m_bypass{};
  bool m_executed{};
  bool m_not_threadable : 1 {};
  bool m_not_fp_safe : 1 {};

private:
  uint8_t m_next_request{};
  bool m_stop_requested : 1 {};
  bool m_logging : 1 {};
  bool m_muted : 1 {};

public:
  token_request_vec requested_tokens;

  //! When set and benchmarking is on, the executors add the time this node
  //! takes to run. Swap it in and out from the audio thread only.
  std::shared_ptr<ossia::telemetry::bench_tap> bench_tap;
  //! What the outlets write to addresses goes through it. Set by request(),
  //! see request_gate.
  step_gate* address_gate{};
  //! For the gate that it waits for.
  mutable const graph_node* next_waiting{};
  mutable uint64_t waits_since{};

  //! How many of its cables are off, see graph_edge::set_enabled.
  uint32_t cables_off{};

  //! Tokens that there was no room for.
  [[nodiscard]] uint32_t refused_requests() const noexcept { return m_refused; }

  //! The nodes of a graph without cables between them run in this order. Set
  //! when it is added to one.
  uint64_t graph_order{};

protected:
  inlets m_inlets;
  outlets m_outlets;
  std::unique_ptr<bypass_buffers> m_bypass_buffers;
  int64_t m_processed_frames{};
  int64_t m_transport_frames{};

private:
  //! What the next token requested carries
  enum request_mark : uint8_t
  {
    starts_run = 1,
    ends_run = 2,
    releases_notes = 4,
    stops_notes = 8,
    restarts_node = 16,
    jumps = 32,
    //! The last one was requested through a gate: the next may not be
    leaves_gate = 64
  };
  void mark_next_request(request_mark m, bool b) noexcept
  {
    m_next_request = b ? (m_next_request | m) : (m_next_request & ~m);
  }
  void request_marked(const token_request& req) noexcept;
  void mark_token(token_request& tk) noexcept;
  void keep_notes_to_stop() noexcept;

  uint32_t m_refused{};
};

class OSSIA_EXPORT nonowning_graph_node : public graph_node
{
public:
  using graph_node::graph_node;
  ~nonowning_graph_node() override;

  void clear() noexcept override;
};

template <typename T, typename... Args>
  requires std::is_constructible_v<T, Args...>
auto make_node(const execution_state& st, Args&&... args)
{
  auto n = std::make_shared<T>(std::forward<Args>(args)...);
  n->prepare(st);
  return n;
}
}
