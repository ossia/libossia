#pragma once
#include <ossia/dataflow/graph_node.hpp>

namespace ossia
{
//! One of the nodes around the graph of a lane, or the one after them all.
class OSSIA_EXPORT effect_node : public nonowning_graph_node
{
public:
  ~effect_node() override;
  void begin_execution() noexcept override { m_first = true; }
  //! Nothing is left of what was played before.
  virtual void start() noexcept { }

protected:
  bool m_first{true};
};
}
