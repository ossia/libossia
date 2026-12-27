#pragma once
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/editor/scenario/time_process.hpp>

namespace ossia
{

struct node_chain_process final : public looping_process<node_chain_process>
{
  node_chain_process() = default;

  void state_impl(const ossia::token_request& req)
  {
    for(auto& node : nodes)
    {
      node->request(req);
    }
  }

  void add_node(int64_t idx, std::shared_ptr<ossia::graph_node> n)
  {
    // n->set_prev_date(this->m_lastDate);
    nodes.insert(nodes.begin() + idx, std::move(n));
  }

  void stop() override
  {
    for(auto& node : nodes)
    {
      node->request_all_notes_off();
      node->request_note_release();
    }
  }

  void offset_impl(time_value date) override
  {
    for(auto& node : nodes)
    {
      node->request_all_notes_off();
      node->request_note_release();
    }
  }

  void transport_impl(ossia::time_value date) override
  {
    for(auto& node : nodes)
    {
      node->request_all_notes_off();
      node->request_note_release();
    }
  }

  void mute_impl(bool b) override
  {
    for(auto& node : nodes)
      node->set_mute(b);
  }

  void bypass_impl(bool b) override
  {
    const bypass_route route = m_parent_bypassed ? bypass_route{} : bypass_route{0, 0};
    for(auto& node : nodes)
      node->set_bypass(b, route);
  }
  std::vector<std::shared_ptr<ossia::graph_node>> nodes;
};
}
