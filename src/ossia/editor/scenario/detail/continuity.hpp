#pragma once
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/editor/loop/loop.hpp>
#include <ossia/editor/scenario/scenario.hpp>
#include <ossia/editor/scenario/time_interval.hpp>
namespace ossia
{

//! Marks what an interval holds as starting or ending on a discontinuity.
//!
//! With `only_ticked`, only the nodes that play in the current tick are
//! marked: the mark is taken by the first buffer a node plays, so it is only
//! right for a node that has a buffer in this tick. Otherwise it would wait
//! for a buffer of a later run.
template <void (graph_node::*fun_T)(bool), bool only_ticked>
struct mark_discontinuous
{
  static void mark(graph_node& n) noexcept
  {
    if(!only_ticked || !n.requested_tokens.empty())
      (n.*fun_T)(true);
  }

  void operator()(scenario& s) const
  {
#if defined(OSSIA_SCENARIO_DATAFLOW)
    mark(*s.node);
    for(auto& itv : s.get_time_intervals())
    {
      if(!itv->node->requested_tokens.empty())
      {
        (*this)(*itv);
      }
    }
#endif
  }
  void operator()(time_interval& itv) const
  {
#if defined(OSSIA_SCENARIO_DATAFLOW) && defined(__cpp_rtti)
    mark(*itv.node);
    for(auto& proc : itv.get_time_processes())
    {
      if(proc->node)
      {
        mark(*proc->node);
        auto ptr = proc->node.get();
        if(auto scenar = dynamic_cast<scenario*>(ptr))
          (*this)(*scenar);
      }
    }
#endif
  }
};
//! A run starts: its first buffer, in this tick or the next.
using mark_start_discontinuous
    = mark_discontinuous<&graph_node::set_start_discontinuous, false>;
//! A run is cut: the buffer being played, when there is one. A cut that falls
//! between two buffers has nothing left to fade.
using mark_end_discontinuous
    = mark_discontinuous<&graph_node::set_end_discontinuous, true>;
}
