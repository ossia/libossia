#pragma once
#include <ossia/detail/config.hpp>

#include <cinttypes>

namespace ossia
{
enum class node_state : uint8_t
{
  active,   //!< The node runs
  bypassed, //!< It does not run: what enters its route comes out unchanged
  muted     //!< It does not run and gives nothing
};

/**
 * Where a bypassed node passes its input: indices in its root inlets and
 * outlets, of ports of the same type. Without a valid pair the node gives
 * nothing.
 */
struct bypass_route
{
  int16_t inlet{-1};
  int16_t outlet{-1};

  [[nodiscard]] bool valid() const noexcept { return inlet >= 0 && outlet >= 0; }
  friend bool operator==(const bypass_route&, const bypass_route&) = default;
};

/**
 * State of the bypass of a node, only touched by the execution thread. Every
 * node has one: it is small enough for the padding of graph_node, and the rest
 * is in the bypass_buffers that only the nodes ever bypassed have.
 */
struct bypass_control
{
  //! How long the sound takes to go from one state to the other.
  static constexpr double fade_seconds = 0.010;

  //! Frames of the fade already gone through by what the node gives
  int16_t wet{};
  //! The node takes the path of run_bypassed(): bypassed, or fading. The only
  //! thing looked at for the others.
  bool engaged : 1 {};
  bool bypassed : 1 {};
  //! Bypassed along the route; otherwise the node gives nothing.
  bool passes : 1 {};
  //! wet and dry were set since then
  bool started : 1 {};
  //! Go to the new state without a fade: the node was not heard.
  bool snap : 1 {};
  //! The state changed since the last run: held notes are to be released.
  bool switched : 1 {};
  //! One tick later: what a delayed cable brings may still stop some.
  bool just_switched : 1 {};
};
}
