// This is an open source non-commercial project. Dear PVS-Studio, please check it.
// PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com

#include "../Editor/TestUtils.hpp"
#include "../Network/TestUtils.hpp"

#include <ossia/detail/config.hpp>

#include <ossia/dataflow/execution/local_state_execution_policy.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/graph/graph.hpp>
#include <ossia/dataflow/graph/graph_static.hpp>
#include <ossia/detail/jthread.hpp>
#include <ossia/network/base/parameter.hpp>

#include <algorithm>
#include <barrier>
#include <numeric>
#include <random>

#include "include_catch.hpp"

namespace ossia
{
class node_mock final : public graph_node
{

public:
  const char* lbl{};
  std::string label() const noexcept override { return lbl; }

  node_mock(inlets in, outlets out)
  {
    m_inlets = std::move(in);
    m_outlets = std::move(out);
  }

  std::function<void(token_request t, exec_state_facade e)> fun;
  void run(const token_request& t, exec_state_facade e) noexcept override
  {
    if(fun)
      fun(t, e);
  }

  void set_enabled(bool b)
  {
    if(b)
    {
      request({});
    }
    else
    {
      disable();
    }
  }
};

template <typename T>
auto pop_front(std::vector<T>& vec)
{
  if(!vec.empty())
  {
    auto val = vec.front();
    vec.erase(vec.begin());
    return val;
  }
  else
  {
    throw std::runtime_error("invalid pop");
  }
}

template <typename T, std::size_t N>
auto pop_front(ossia::small_vector<T, N>& vec)
{
  if(!vec.empty())
  {
    auto val = vec.front();
    vec.erase(vec.begin());
    return val;
  }
  else
  {
    throw std::runtime_error("invalid pop");
  }
}

auto pop_front(ossia::value_vector<ossia::timed_value> container)
{
  if(container.size() > 0)
  {
    auto val = container.front();
    auto it = container.begin();
    container.erase(it);
    return val;
  }
  else
  {
    throw std::runtime_error("invalid pop");
  }
}

struct debug_mock
{
  debug_mock(int f, std::weak_ptr<node_mock> p)
      : factor{f}
      , node{p}
  {
  }
  const int factor = 1;
  std::weak_ptr<node_mock> node;
  void operator()(ossia::token_request tk, ossia::exec_state_facade)
  {
    if(auto n = node.lock())
    {
      messages.emplace_back(factor, tk.date.impl);
    }
  }
  static std::vector<std::pair<int, int>> messages;
};
std::vector<std::pair<int, int>> debug_mock::messages;
struct execution_mock
{
  execution_mock(int f, std::weak_ptr<node_mock> p)
      : factor{f}
      , node{p}
  {
  }
  const int factor = 1;
  std::weak_ptr<node_mock> node;
  void operator()(ossia::token_request tk, ossia::exec_state_facade)
  {
    if(auto n = node.lock())
    {
      auto& in_port = *n->root_inputs()[0]->target<value_port>();
      auto& out_port = *n->root_outputs()[0]->target<value_port>();

      ossia::timed_value elt = in_port.get_data().front();
      if(auto val = elt.value.target<std::vector<ossia::value>>())
      {
        auto v = *val;
        v.push_back(ossia::value{int32_t(factor * (1 + tk.date.impl))});
        out_port.write_value(std::move(v), 0);
      }
    }
  }
};

}

struct base_graph
{
  std::unique_ptr<ossia::tc_graph> gg = std::make_unique<ossia::tc_graph>();
  ossia::tc_graph& g = *gg;
  ossia::execution_state e;

  base_graph(ossia::TestDevice& test) { e.register_device(&test.device); }

  void state()
  {
    e.begin_tick();
    g.state(e);
    e.commit();
  }
};
struct simple_explicit_graph : base_graph
{
  ossia::node_mock *n1, *n2;
  simple_explicit_graph(ossia::TestDevice& test, ossia::connection c)
      : base_graph{test}
  {
    using namespace ossia;
    auto n1_in = new value_inlet(*test.tuple_addr);
    auto n1_out = new value_outlet(*test.tuple_addr);
    auto n1 = std::make_shared<node_mock>(inlets{n1_in}, outlets{n1_out});
    n1->fun = execution_mock{1, n1};
    n1->lbl = "n1";

    auto n2_in = new value_inlet(*test.tuple_addr);
    auto n2_out = new value_outlet(*test.tuple_addr);
    auto n2 = std::make_shared<node_mock>(inlets{n2_in}, outlets{n2_out});
    n2->fun = execution_mock{10, n2};
    n2->lbl = "n2";

    g.add_node(n1);
    g.add_node(n2);
    g.connect(g.allocate_edge(c, n1_out, n2_in, n1, n2));

    this->n1 = n1.get();
    this->n2 = n2.get();
  }
};

struct simple_implicit_graph : base_graph
{
  ossia::node_mock *n1, *n2;
  simple_implicit_graph(ossia::TestDevice& test)
      : base_graph{test}
  {
    using namespace ossia;
    auto n1_in = new value_inlet(*test.tuple_addr);
    auto n1_out = new value_outlet(*test.tuple_addr);
    auto n1 = std::make_shared<node_mock>(inlets{n1_in}, outlets{n1_out});
    n1->fun = execution_mock{1, n1};
    n1->lbl = "n1";

    auto n2_in = new value_inlet(*test.tuple_addr);
    auto n2_out = new value_outlet(*test.tuple_addr);
    auto n2 = std::make_shared<node_mock>(inlets{n2_in}, outlets{n2_out});
    n2->fun = execution_mock{10, n2};
    n2->lbl = "n2";

    g.add_node(n1);
    g.add_node(n2);

    g.connect(g.allocate_edge(
        ossia::dependency_connection{}, outlet_ptr{}, inlet_ptr{}, n1, n2));

    this->n1 = n1.get();
    this->n2 = n2.get();
  }
};

struct no_parameter_explicit_graph : base_graph
{
  ossia::node_mock *n1, *n2;
  no_parameter_explicit_graph(ossia::TestDevice& test, ossia::connection c)
      : base_graph{test}
  {
    using namespace ossia;
    auto n1_out = new value_outlet;
    auto n1 = std::make_shared<node_mock>(inlets{}, outlets{n1_out});
    n1->fun = debug_mock{1, n1};
    n1->lbl = "n1";

    auto n2_in = new value_inlet;
    auto n2_out = new value_outlet;
    auto n2 = std::make_shared<node_mock>(inlets{n2_in}, outlets{n2_out});
    n2->fun = debug_mock{10, n2};
    n2->lbl = "n2";

    g.add_node(n1);
    g.add_node(n2);
    g.connect(g.allocate_edge(c, n1_out, n2_in, n1, n2));

    this->n1 = n1.get();
    this->n2 = n2.get();
  }
};

struct three_outputs_one_input_explicit_graph : base_graph
{
  ossia::node_mock *n1, *n2, *n3, *nin;
  three_outputs_one_input_explicit_graph(ossia::TestDevice& test, ossia::connection c)
      : base_graph{test}
  {
    using namespace ossia;

    auto n1_in = new value_inlet(*test.tuple_addr);
    auto n1_out = new value_outlet;
    auto n1 = std::make_shared<node_mock>(inlets{n1_in}, outlets{n1_out});
    n1->fun = execution_mock{1, n1};
    n1->lbl = "n1";

    auto n2_in = new value_inlet(*test.tuple_addr);
    auto n2_out = new value_outlet;
    auto n2 = std::make_shared<node_mock>(inlets{n2_in}, outlets{n2_out});
    n2->fun = execution_mock{10, n2};
    n2->lbl = "n2";

    auto n3_in = new value_inlet(*test.tuple_addr);
    auto n3_out = new value_outlet;
    auto n3 = std::make_shared<node_mock>(inlets{n3_in}, outlets{n3_out});
    n3->fun = execution_mock{100, n3};
    n3->lbl = "n3";

    auto nin_in = new value_inlet;
    auto nin_out = new value_outlet(*test.tuple_addr);
    auto nin = std::make_shared<node_mock>(inlets{nin_in}, outlets{nin_out});
    nin->fun = execution_mock{1000, nin};
    nin->lbl = "nin";

    g.add_node(n1);
    g.add_node(n2);
    g.add_node(n3);
    g.add_node(nin);

    g.connect(g.allocate_edge(c, n1_out, nin_in, n1, nin));
    g.connect(g.allocate_edge(c, n2_out, nin_in, n2, nin));
    g.connect(g.allocate_edge(c, n3_out, nin_in, n3, nin));

    g.connect(
        g.allocate_edge(dependency_connection{}, outlet_ptr{}, inlet_ptr{}, n1, n2));
    g.connect(
        g.allocate_edge(dependency_connection{}, outlet_ptr{}, inlet_ptr{}, n2, n3));

    this->n1 = n1.get();
    this->n2 = n2.get();
    this->n3 = n3.get();
    this->nin = nin.get();
  }
};

struct three_serial_nodes_explicit_graph : base_graph
{
  ossia::node_mock *n1, *n2, *n3;
  three_serial_nodes_explicit_graph(ossia::TestDevice& test, ossia::connection c)
      : base_graph{test}
  {
    using namespace ossia;

    auto n1_in = new value_inlet(*test.tuple_addr);
    auto n1_out = new value_outlet;
    auto n1 = std::make_shared<node_mock>(inlets{n1_in}, outlets{n1_out});
    n1->fun = execution_mock{1, n1};
    n1->lbl = "n1";

    auto n2_in = new value_inlet;
    auto n2_out = new value_outlet;
    auto n2 = std::make_shared<node_mock>(inlets{n2_in}, outlets{n2_out});
    n2->fun = execution_mock{10, n2};
    n2->lbl = "n2";

    auto n3_in = new value_inlet;
    auto n3_out = new value_outlet(*test.tuple_addr);
    auto n3 = std::make_shared<node_mock>(inlets{n3_in}, outlets{n3_out});
    n3->fun = execution_mock{100, n3};
    n3->lbl = "n3";

    g.add_node(n1);
    g.add_node(n2);
    g.add_node(n3);

    g.connect(g.allocate_edge(c, n1_out, n2_in, n1, n2));
    g.connect(g.allocate_edge(c, n2_out, n3_in, n2, n3));

    this->n1 = n1.get();
    this->n2 = n2.get();
    this->n3 = n3.get();
  }
};

struct three_serial_nodes_implicit_graph : base_graph
{
  ossia::node_mock *n1, *n2, *n3;
  three_serial_nodes_implicit_graph(ossia::TestDevice& test, ossia::connection c)
      : base_graph{test}
  {
    using namespace ossia;

    auto n1_in = new value_inlet(*test.tuple_addr);
    auto n1_out = new value_outlet(*test.tuple_addr);
    auto n1 = std::make_shared<node_mock>(inlets{n1_in}, outlets{n1_out});
    n1->fun = execution_mock{1, n1};
    n1->lbl = "n1";

    auto n2_in = new value_inlet(*test.tuple_addr);
    auto n2_out = new value_outlet(*test.tuple_addr);
    auto n2 = std::make_shared<node_mock>(inlets{n2_in}, outlets{n2_out});
    n2->fun = execution_mock{10, n2};
    n2->lbl = "n2";

    auto n3_in = new value_inlet(*test.tuple_addr);
    auto n3_out = new value_outlet(*test.tuple_addr);
    auto n3 = std::make_shared<node_mock>(inlets{n3_in}, outlets{n3_out});
    n3->fun = execution_mock{100, n3};
    n3->lbl = "n3";

    g.add_node(n1);
    g.add_node(n2);
    g.add_node(n3);

    this->n1 = n1.get();
    this->n2 = n2.get();
    this->n3 = n3.get();
  }
};
struct ab_bc_graph : base_graph
{
  ossia::node_mock *n1, *n2;
  ab_bc_graph(ossia::TestDevice& test, ossia::connection c)
      : base_graph{test}
  {
    using namespace ossia;

    auto n1_in = new value_inlet(*test.a);
    auto n1_out = new value_outlet(*test.b);
    auto n1 = std::make_shared<node_mock>(inlets{n1_in}, outlets{n1_out});
    n1->fun = execution_mock{1, n1};
    n1->lbl = "n1 (a->b)";

    auto n2_in = new value_inlet(*test.b);
    auto n2_out = new value_outlet(*test.c);
    auto n2 = std::make_shared<node_mock>(inlets{n2_in}, outlets{n2_out});
    n2->fun = execution_mock{10, n2};
    n1->lbl = "n2 (b->c)";

    g.add_node(n1);
    g.add_node(n2);

    this->n1 = n1.get();
    this->n2 = n2.get();
  }
};

struct bc_ab_graph : base_graph
{
  ossia::node_mock *n1, *n2;
  bc_ab_graph(ossia::TestDevice& test, ossia::connection c)
      : base_graph{test}
  {
    using namespace ossia;

    auto n1_in = new value_inlet(*test.b);
    auto n1_out = new value_outlet(*test.c);
    auto n1 = std::make_shared<node_mock>(inlets{n1_in}, outlets{n1_out});
    n1->fun = execution_mock{1, n1};
    n1->lbl = "n1 (b->c)";

    auto n2_in = new value_inlet(*test.a);
    auto n2_out = new value_outlet(*test.b);
    auto n2 = std::make_shared<node_mock>(inlets{n2_in}, outlets{n2_out});
    n2->fun = execution_mock{10, n2};
    n2->lbl = "n2 (a->b)";

    g.add_node(n1);
    g.add_node(n2);

    this->n1 = n1.get();
    this->n2 = n2.get();
  }
};

// n1 feeds n2 (forward edge) and n2 feeds back into n1 (feedback edge): the two
// edges form a cycle. It is only sortable because the feedback edge is excluded
// from the topological sort. debug_mock is used so that execution is observed
// directly (which nodes ran, in which order) regardless of port data.
struct feedback_cycle_graph : base_graph
{
  ossia::node_mock *n1, *n2;
  feedback_cycle_graph(
      ossia::TestDevice& test, ossia::connection forward, ossia::connection feedback)
      : base_graph{test}
  {
    using namespace ossia;

    auto n1_fb_in = new value_inlet; // only there to receive the feedback edge
    auto n1_out = new value_outlet;
    auto n1 = std::make_shared<node_mock>(inlets{n1_fb_in}, outlets{n1_out});
    n1->fun = debug_mock{1, n1};
    n1->lbl = "n1";

    auto n2_in = new value_inlet;
    auto n2_out = new value_outlet;
    auto n2 = std::make_shared<node_mock>(inlets{n2_in}, outlets{n2_out});
    n2->fun = debug_mock{10, n2};
    n2->lbl = "n2";

    g.add_node(n1);
    g.add_node(n2);

    // Forward edge n1 -> n2 then feedback edge n2 -> n1 close the cycle.
    g.connect(g.allocate_edge(forward, n1_out, n2_in, n1, n2));
    g.connect(g.allocate_edge(feedback, n2_out, n1_fb_in, n2, n1));

    this->n1 = n1.get();
    this->n2 = n2.get();
  }
};

TEST_CASE("test_bfs", "test_bfs")
{
  using namespace ossia;
  auto gg = std::make_unique<bfs_graph>();
  auto& g = *gg;
  auto n1 = boost::add_vertex({}, g.impl());
  auto n2 = boost::add_vertex({}, g.impl());
  auto n3 = boost::add_vertex({}, g.impl());

  boost::add_edge(n1, n2, g.impl());
  boost::add_edge(n2, n3, g.impl());

  REQUIRE(g.update_fun.find_path(n1, n3, g.impl()));
}
TEST_CASE("test_bfs_addr", "test_bfs_addr")
{
  using namespace ossia;

  TestDevice test;

  auto gg = std::make_unique<bfs_graph>();
  auto& g = *gg;
  auto n1 = std::make_shared<node_mock>(
      ossia::inlets{new value_inlet(*test.a)},
      ossia::outlets{new value_outlet(*test.b)});
  auto n2 = std::make_shared<node_mock>(
      ossia::inlets{new value_inlet(*test.b)},
      ossia::outlets{new value_outlet(*test.c)});
  auto n3 = std::make_shared<node_mock>(
      ossia::inlets{new value_inlet(*test.c)},
      ossia::outlets{new value_outlet(*test.a)});

  g.add_node(n1);
  g.add_node(n2);
  g.add_node(n3);

  g.update_fun(g, std::vector<ossia::net::device_base*>{&test.device});
}
TEST_CASE("test_tcl_addr", "test_tcl_addr")
{
  using namespace ossia;

  TestDevice test;

  auto gg = std::make_unique<tc_graph>();
  auto& g = *gg;
  auto n1 = std::make_shared<node_mock>(
      ossia::inlets{new value_inlet(*test.a)},
      ossia::outlets{new value_outlet(*test.b)});
  auto n2 = std::make_shared<node_mock>(
      ossia::inlets{new value_inlet(*test.b)},
      ossia::outlets{new value_outlet(*test.c)});
  auto n3 = std::make_shared<node_mock>(
      ossia::inlets{new value_inlet(*test.c)},
      ossia::outlets{new value_outlet(*test.a)});

  g.add_node(n1);
  g.add_node(n2);
  g.add_node(n3);

  g.update_fun(g, std::vector<ossia::net::device_base*>{&test.device});
}

TEST_CASE("test_mock", "test_mock")
{
  using namespace ossia;
  auto gg = std::make_unique<graph>();
  auto& g = *gg;

  auto n1
      = std::make_shared<node_mock>(inlets{new value_inlet}, outlets{new value_outlet});
  auto n2
      = std::make_shared<node_mock>(inlets{new value_inlet}, outlets{new value_outlet});
  auto n3
      = std::make_shared<node_mock>(inlets{new value_inlet}, outlets{new value_outlet});
  auto n4 = std::make_shared<node_mock>(
      inlets{new value_inlet, new value_inlet},
      outlets{new value_outlet, new value_outlet});
  auto n5 = std::make_shared<node_mock>(
      inlets{new value_inlet, new value_inlet},
      outlets{new value_outlet, new value_outlet});

  g.add_node(n1);
  g.add_node(n2);
  g.add_node(n3);
  g.add_node(n4);
  g.add_node(n5);

  auto c1 = g.allocate_edge(
      connection{immediate_glutton_connection{}}, n1->root_outputs()[0],
      n2->root_inputs()[0], n1, n2);
  auto c2 = g.allocate_edge(
      connection{immediate_glutton_connection{}}, n1->root_outputs()[0],
      n3->root_inputs()[0], n1, n3);
  auto c3 = g.allocate_edge(
      connection{immediate_glutton_connection{}}, n2->root_outputs()[0],
      n4->root_inputs()[0], n2, n4);
  auto c4 = g.allocate_edge(
      connection{immediate_glutton_connection{}}, n3->root_outputs()[0],
      n4->root_inputs()[1], n3, n4);

  auto c5 = g.allocate_edge(
      connection{immediate_glutton_connection{}}, n4->root_outputs()[0],
      n5->root_inputs()[0], n4, n5);
  auto c6 = g.allocate_edge(
      connection{immediate_glutton_connection{}}, n4->root_outputs()[1],
      n5->root_inputs()[1], n4, n5);

  g.connect(c1);
  g.connect(c2);
  g.connect(c3);
  g.connect(c4);
  g.connect(c5);
  g.connect(c6);

  REQUIRE(n1->root_outputs()[0]->targets[0]);
  REQUIRE(n1->root_outputs()[0]->targets[0]->in_node == std::shared_ptr<graph_node>(n2));
  REQUIRE(n1->root_outputs()[0]->targets[0]->in == n2->root_inputs()[0]);
  REQUIRE(
      n1->root_outputs()[0]->targets[0]->out_node == std::shared_ptr<graph_node>(n1));
  REQUIRE(n1->root_outputs()[0]->targets[0]->out == n1->root_outputs()[0]);

  REQUIRE(n2->root_inputs()[0]->sources[0]);
  REQUIRE(n2->root_inputs()[0]->sources[0]->in_node == std::shared_ptr<graph_node>(n2));
  REQUIRE(n2->root_inputs()[0]->sources[0]->in == n2->root_inputs()[0]);
  REQUIRE(n2->root_inputs()[0]->sources[0]->out_node == std::shared_ptr<graph_node>(n1));
  REQUIRE(n2->root_inputs()[0]->sources[0]->out == n1->root_outputs()[0]);
}

TEST_CASE("test_disable_strict_nodes", "test_disable_strict_nodes")
{
  using namespace ossia;
  auto gg = std::make_unique<graph>();
  auto& g = *gg;
  auto disable_nodes = [&](std::vector<std::shared_ptr<node_mock>> nodes) {
    node_flat_set enabled, disabled;
    for(auto node : nodes)
      if(node->enabled())
        enabled.insert(node.get());
    g.disable_strict_nodes(enabled, disabled);
    return disabled;
  };

  auto n1
      = std::make_shared<node_mock>(inlets{new value_inlet}, outlets{new value_outlet});
  auto n2
      = std::make_shared<node_mock>(inlets{new value_inlet}, outlets{new value_outlet});
  auto n3
      = std::make_shared<node_mock>(inlets{new value_inlet}, outlets{new value_outlet});
  auto n4 = std::make_shared<node_mock>(
      inlets{new value_inlet, new value_inlet}, outlets{new value_outlet});

  g.add_node(n1);
  g.add_node(n2);
  g.add_node(n3);
  g.add_node(n4);

  g.connect(g.allocate_edge(
      connection{immediate_strict_connection{}}, n1->root_outputs()[0],
      n2->root_inputs()[0], n1, n2));
  g.connect(g.allocate_edge(
      connection{immediate_strict_connection{}}, n1->root_outputs()[0],
      n3->root_inputs()[0], n1, n3));
  g.connect(g.allocate_edge(
      connection{immediate_strict_connection{}}, n2->root_outputs()[0],
      n4->root_inputs()[0], n2, n4));
  g.connect(g.allocate_edge(
      connection{immediate_strict_connection{}}, n3->root_outputs()[0],
      n4->root_inputs()[1], n3, n4));

  {
    n1->set_enabled(true);
    n2->set_enabled(true);
    n3->set_enabled(true);
    n4->set_enabled(true);
    auto res = disable_nodes({n1, n2, n3, n4});
    REQUIRE(res.empty());
  }

  {
    n1->set_enabled(false);
    n2->set_enabled(false);
    n3->set_enabled(false);
    n4->set_enabled(false);
    auto res = disable_nodes({n1, n2, n3, n4});
    REQUIRE(res.empty());
  }

  {
    n1->set_enabled(true);
    n2->set_enabled(true);
    n3->set_enabled(true);
    n4->set_enabled(false);
    auto res = disable_nodes({n1, n2, n3, n4});
    ossia::node_flat_set expected{n2.get(), n3.get()};
    REQUIRE(res == expected);
  }

  {
    n1->set_enabled(true);
    n2->set_enabled(false);
    n3->set_enabled(false);
    n4->set_enabled(false);
    auto res = disable_nodes({n1, n2, n3, n4});
    ossia::node_flat_set expected{n1.get()};
    REQUIRE(res == expected);
  }

  {
    n1->set_enabled(true);
    n2->set_enabled(true);
    n3->set_enabled(false);
    n4->set_enabled(false);
    auto res = disable_nodes({n1, n2, n3, n4});
    ossia::node_flat_set expected{n1.get(), n2.get()};
    REQUIRE(res == expected);
  }

  {
    n1->set_enabled(false);
    n2->set_enabled(true);
    n3->set_enabled(true);
    n4->set_enabled(true);
    auto res = disable_nodes({n1, n2, n3, n4});
    decltype(res) expected{n2.get(), n3.get()};
    REQUIRE(res == expected);
  }
  {
    n1->set_enabled(false);
    n2->set_enabled(false);
    n3->set_enabled(false);
    n4->set_enabled(true);
    auto res = disable_nodes({n1, n2, n3, n4});
    decltype(res) expected{n4.get()};
    REQUIRE(res == expected);
  }
}

TEST_CASE("strict_explicit_relationship_simple", "strict_explicit_relationship_simple")
{
  using namespace ossia;
  TestDevice test;

  // Functional dependency
  simple_explicit_graph g(test, immediate_strict_connection{});
  REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

  g.n1->request(simple_token_request{0_tv, 0_tv});

  g.state(); // nothing
  REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

  g.n1->request(simple_token_request{0_tv, 1_tv});
  g.n2->request(simple_token_request{0_tv, 1_tv});

  g.state(); // f2 o f1
  REQUIRE(
      test.tuple_addr->value()
      == ossia::value(std::vector<ossia::value>{1 * 2, 10 * 2}));

  g.n2->request(simple_token_request{1_tv, 2_tv});

  g.state(); // nothing
  REQUIRE(
      test.tuple_addr->value()
      == ossia::value(std::vector<ossia::value>{1 * 2, 10 * 2}));
}

TEST_CASE("strict_explicit_relationship_serial", "strict_explicit_relationship_serial")
{
  using namespace ossia;
  TestDevice test;

  // Functional dependency
  three_serial_nodes_explicit_graph g(test, immediate_strict_connection{});
  REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

  g.n1->request(simple_token_request{0_tv, 0_tv});
  g.n2->request(simple_token_request{0_tv, 0_tv});
  g.n3->request(simple_token_request{0_tv, 0_tv});

  g.state(); // nothing
  REQUIRE(
      test.tuple_addr->value()
      == ossia::value(std::vector<ossia::value>{1 * 1, 10 * 1, 100 * 1}));
}

TEST_CASE("implicit_ab_bc", "implicit_ab_bc")
{
  using namespace ossia;
  TestDevice test;

  // Functional dependency
  ab_bc_graph g(test, immediate_strict_connection{});

  g.n1->request(simple_token_request{0_tv, 0_tv});
  g.n2->request(simple_token_request{0_tv, 0_tv});

  g.state(); // nothing
  REQUIRE(test.b->value() == ossia::value(std::vector<ossia::value>{1 * 1}));
  REQUIRE(test.c->value() == ossia::value(std::vector<ossia::value>{1 * 1, 10 * 1}));
}
TEST_CASE("implicit_bc_ab", "implicit_bc_ab")
{
  using namespace ossia;
  TestDevice test;

  // Functional dependency
  bc_ab_graph g(test, immediate_strict_connection{});

  g.n1->request(simple_token_request{0_tv, 0_tv});
  g.n2->request(simple_token_request{0_tv, 0_tv});

  g.state(); // nothing
  REQUIRE(test.b->value() == ossia::value(std::vector<ossia::value>{10 * 1}));
  REQUIRE(test.c->value() == ossia::value(std::vector<ossia::value>{10 * 1, 1 * 1}));
}

TEST_CASE("glutton_implicit_relationship", "glutton_implicit_relationship")
{
  using namespace ossia;
  TestDevice test;

  simple_implicit_graph g{test};
  REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

  g.n1->request(simple_token_request{0_tv, 0_tv});

  g.state(); // f1
  REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{1 * 1}));

  g.n1->request(simple_token_request{0_tv, 1_tv});
  g.n2->request(simple_token_request{0_tv, 1_tv});

  g.state(); // f2 o f1
  REQUIRE(
      test.tuple_addr->value()
      == ossia::value(std::vector<ossia::value>{1 * 1, 1 * 2, 10 * 2}));

  g.n2->request(simple_token_request{1_tv, 2_tv});

  g.state(); // f2
  REQUIRE(
      test.tuple_addr->value()
      == ossia::value(std::vector<ossia::value>{1 * 1, 1 * 2, 10 * 2, 10 * 3}));
}

TEST_CASE("glutton_explicit_relationship", "glutton_explicit_relationship")
{
  // Does it make sense ??
  // Cables : used to reduce "where" things go, so yeah, makes sense
  using namespace ossia;
  TestDevice test;

  simple_explicit_graph g(test, immediate_glutton_connection{});
  REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

  g.n1->request(simple_token_request{0_tv, 0_tv});

  g.state(); // f1
  REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{1 * 1}));

  g.n1->request(simple_token_request{0_tv, 1_tv});
  g.n2->request(simple_token_request{0_tv, 1_tv});

  g.state(); // f2 o f1
  REQUIRE(
      test.tuple_addr->value()
      == ossia::value(std::vector<ossia::value>{1 * 1, 1 * 2, 10 * 2}));

  g.n2->request(simple_token_request{1_tv, 2_tv});

  g.state(); // f2
  REQUIRE(
      test.tuple_addr->value()
      == ossia::value(std::vector<ossia::value>{1 * 1, 1 * 2, 10 * 2, 10 * 3}));
}

TEST_CASE("glutton_explicit_relationship_2", "glutton_explicit_relationship_2")
{
  // Does it make sense ??
  // Cables : used to reduce "where" things go, so yeah, makes sense
  using namespace ossia;
  TestDevice test;

  no_parameter_explicit_graph g(test, immediate_glutton_connection{});
  debug_mock::messages.clear();

  g.n1->request(simple_token_request{0_tv, 0_tv});

  g.state(); // f1
  REQUIRE((debug_mock::messages == std::vector<std::pair<int, int>>{{1, 0}}));

  g.n1->request(simple_token_request{0_tv, 1_tv});
  g.n2->request(simple_token_request{0_tv, 1_tv});

  debug_mock::messages.clear();
  g.state(); // f2 o f1
  REQUIRE((debug_mock::messages == std::vector<std::pair<int, int>>{{1, 1}, {10, 1}}));

  g.n2->request(simple_token_request{1_tv, 2_tv});

  debug_mock::messages.clear();
  g.state(); // f2
  REQUIRE((debug_mock::messages == std::vector<std::pair<int, int>>{{10, 2}}));
}

TEST_CASE("delayed_relationship", "delayed_relationship")
{
  using namespace ossia;
  TestDevice test;

  simple_explicit_graph g(test, delayed_strict_connection{});
  g.n1->root_outputs()[0]->address = {};
  REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

  g.n1->request(simple_token_request{0_tv, 0_tv});

  // f1 pushes 1 * 1 in its queue
  g.state();
  REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

  g.n1->request(simple_token_request{0_tv, 1_tv});
  g.n2->request(simple_token_request{0_tv, 0_tv});

  // f1(0) = 1
  // f1(1) = 2
  // f2(f1(0), 0) = [1, 10]
  g.state();
  REQUIRE(
      test.tuple_addr->value()
      == ossia::value(std::vector<ossia::value>{1 * 1, 10 * 1}));

  g.n2->request(simple_token_request{0_tv, 1_tv});

  // f2(f1(1), 1) = [2, 20]
  g.state(); // f2 o f1(t-1)
  REQUIRE(
      test.tuple_addr->value()
      == ossia::value(std::vector<ossia::value>{1 * 2, 10 * 2}));
  // 10 * 1 is not here because we start from {1 * 1} from the point of view of f1(t-1)
}

// Validates that graph_edge::delayed() — which decides whether an edge is
// dropped from the topological sort — classifies every connection type
// correctly. Only the two explicitly delayed (feedback) connections are
// delayed; immediate and dependency edges must keep constraining the order.
TEST_CASE("delayed_edge_classification", "delayed_edge_classification")
{
  using namespace ossia;
  auto gg = std::make_unique<graph>();
  auto& g = *gg;

  auto n1
      = std::make_shared<node_mock>(inlets{new value_inlet}, outlets{new value_outlet});
  auto n2
      = std::make_shared<node_mock>(inlets{new value_inlet}, outlets{new value_outlet});
  g.add_node(n1);
  g.add_node(n2);

  auto out = n1->root_outputs()[0];
  auto in = n2->root_inputs()[0];

  REQUIRE_FALSE(g.allocate_edge(immediate_glutton_connection{}, out, in, n1, n2)->delayed());
  REQUIRE_FALSE(g.allocate_edge(immediate_strict_connection{}, out, in, n1, n2)->delayed());
  REQUIRE(g.allocate_edge(delayed_glutton_connection{}, out, in, n1, n2)->delayed());
  REQUIRE(g.allocate_edge(delayed_strict_connection{}, out, in, n1, n2)->delayed());
  REQUIRE_FALSE(
      g.allocate_edge(dependency_connection{}, outlet_ptr{}, inlet_ptr{}, n1, n2)
          ->delayed());
}

// A cycle made acyclic only by a feedback edge must still topologically sort
// and execute. If the delayed edge were (wrongly) kept in the sort, the graph
// would not be a DAG, the sort would abort, and neither node would run.
//
// A realistic feedback loop uses glutton connections: a strict delayed edge
// would (correctly) disable its target on the first tick, as the delay buffer
// is still empty, which combined with a strict forward edge deadlocks the
// 2-cycle. Glutton edges impose no such data requirement, so both nodes run.
TEST_CASE("feedback_cycle_executes", "feedback_cycle_executes")
{
  using namespace ossia;
  TestDevice test;

  feedback_cycle_graph g(
      test, immediate_glutton_connection{}, delayed_glutton_connection{});
  debug_mock::messages.clear();

  g.n1->request(simple_token_request{0_tv, 0_tv});
  g.n2->request(simple_token_request{0_tv, 0_tv});

  g.state();

  // Both nodes execute, and n1 runs before n2 (the forward edge orders them).
  REQUIRE((debug_mock::messages == std::vector<std::pair<int, int>>{{1, 0}, {10, 0}}));
}

// Two immediate edges closing a cycle cannot be sorted: nothing runs, and the
// report names the nodes of the cycle so that the user knows which cable to
// make delayed.
TEST_CASE("immediate_cycle_is_reported", "immediate_cycle_is_reported")
{
  using namespace ossia;
  TestDevice test;

  feedback_cycle_graph g(
      test, immediate_glutton_connection{}, immediate_glutton_connection{});
  debug_mock::messages.clear();

  g.n1->request(simple_token_request{0_tv, 0_tv});
  g.n2->request(simple_token_request{0_tv, 0_tv});

  g.state();
  REQUIRE(debug_mock::messages.empty());

  const auto report = graph_util::describe_immediate_cycle(g.g.m_graph);
  REQUIRE(report.find("n1 -> n2 -> n1") != std::string::npos);
}

TEST_CASE("delayed_cycle_is_not_reported", "delayed_cycle_is_not_reported")
{
  using namespace ossia;
  TestDevice test;

  feedback_cycle_graph g(
      test, immediate_glutton_connection{}, delayed_glutton_connection{});
  REQUIRE(
      graph_util::describe_immediate_cycle(g.g.m_graph)
      == "no immediate cycle found");
}

// A long chain closed by one immediate edge: the search is iterative (no call
// stack depth proportional to the chain) and linear in the graph size.
TEST_CASE("immediate_cycle_in_a_large_graph", "immediate_cycle_in_a_large_graph")
{
  using namespace ossia;
  auto gg = std::make_unique<graph>();
  auto& g = *gg;
  // Too large for the stack
  const auto grr = std::make_unique<graph_t>();
  auto& gr = *grr;

  constexpr int count = 10000;
  std::vector<std::shared_ptr<node_mock>> nodes;
  nodes.reserve(count);
  for(int i = 0; i < count; i++)
  {
    auto n = std::make_shared<node_mock>(
        inlets{new value_inlet}, outlets{new value_outlet});
    n->lbl = i == 0 ? "first" : i == count - 1 ? "last" : "middle";
    boost::add_vertex(n, gr);
    nodes.push_back(std::move(n));
  }

  auto link = [&](int from, int to, connection c) {
    auto& a = nodes[from];
    auto& b = nodes[to];
    boost::add_edge(
        from, to,
        g.allocate_edge(c, a->root_outputs()[0], b->root_inputs()[0], a, b), gr);
  };
  for(int i = 0; i + 1 < count; i++)
    link(i, i + 1, immediate_glutton_connection{});

  link(count - 1, 0, delayed_glutton_connection{});
  REQUIRE(graph_util::describe_immediate_cycle(gr) == "no immediate cycle found");

  link(count - 1, 0, immediate_glutton_connection{});
  const auto report = graph_util::describe_immediate_cycle(gr);
  REQUIRE(report.starts_with("immediate cables form a cycle: first -> middle"));
  REQUIRE(report.find("-> (9984 more) -> middle") != std::string::npos);
  REQUIRE(report.find("-> last -> first;") != std::string::npos);
  REQUIRE(report.size() < 512);
}

TEST_CASE("reduced_implicit_relationship", "reduced_implicit_relationship") { }

TEST_CASE("reduced_explicit_relationship", "reduced_explicit_relationship")
{
  //    using namespace ossia;
  //    TestUtils test;

  //    // Two ways to envision reduction : reduce at the input of an outlet, or reduce the execution of all nodes that did take
  //    // the same input at this tick. but would not always make sense.
  //    three_outputs_one_input_explicit_graph g(test, reduction_connection{});
  //    REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

  //    g.g.enable(*g.n1);
  //    g.g.enable(*g.n2);
  //    g.g.enable(*g.n3);
  //    g.g.enable(*g.nin);

  //    g.n1->set_time(0);
  //    g.n2->set_time(0);
  //    g.n3->set_time(0);
  //    g.nin->set_time(0);

  //    g.state();

  //    // The reduction operation for values just take the last.
}

TEST_CASE("replaced_implicit_relationship", "replaced_implicit_relationship")
{
  //    using namespace ossia;
  //    TestUtils test;

  //    three_outputs_one_input_explicit_graph g(test, replacing_connection{});
  //    REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

  //    g.g.enable(*g.n1);
  //    g.g.enable(*g.n2);
  //    g.g.enable(*g.n3);
  //    g.g.enable(*g.nin);

  //    g.n1->set_time(0);
  //    g.n2->set_time(0);
  //    g.n3->set_time(0);
  //    g.nin->set_time(0);

  //    g.state();
}

TEST_CASE("replaced_explicit_relationship", "replaced_explicit_relationship") { }

TEST_CASE("temporal_ordering", "temporal_ordering")
{
  /*
    // what if both happen at exact same time.
    // orders should superimperpose themselves so that there is always
    // a "default" ordering (this could be the hierarchical one)
    using namespace ossia;

    {
      TestDevice test;
      simple_implicit_graph g(test, immediate_glutton_connection{});
      g.g.m_ordering = node_ordering::temporal;
      REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

      g.g.enable(*g.n1);
      g.g.disable(*g.n2);
      g.n1->set_date(0, 0);
      g.n1->temporal_priority = {0};
      g.n2->set_date(0, 0);

      g.state(); // f1
      REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{1 * 1}));

      g.g.enable(*g.n1);
      g.g.enable(*g.n2);
      g.n1->set_date(1, 0.5);
      g.n2->set_date(1, 0.5);
      g.n2->temporal_priority = {1};

      g.state(); // f2 o f1
      REQUIRE(test.tuple_addr->value(), ossia::value(std::vector<ossia::value>{1 * 1, 1 * 2 == 10 * 2}));

      g.g.enable(*g.n1);
      g.g.enable(*g.n2);
      g.n1->set_date(2, 1);
      g.n2->set_date(2, 1);

      g.state(); // f2 o f1
      REQUIRE(test.tuple_addr->value(), ossia::value(std::vector<ossia::value>{1 * 1, 1 * 2, 10 * 2, 1 * 3 == 10 * 3}));
    }

    {
      TestDevice test;
      simple_implicit_graph g(test, immediate_glutton_connection{});
      g.g.m_ordering = node_ordering::temporal;
      REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{}));

      g.g.enable(*g.n1);
      g.g.disable(*g.n2);
      g.n1->set_date(0, 0);
      g.n1->temporal_priority = {1};
      g.n2->set_date(0, 0);

      g.state(); // f1
      REQUIRE(test.tuple_addr->value() == ossia::value(std::vector<ossia::value>{1 * 1}));

      g.g.enable(*g.n1);
      g.g.enable(*g.n2);
      g.n1->set_date(1, 0.5);
      g.n2->set_date(1, 0.5);
      g.n2->temporal_priority = {0};

      g.state(); // f1 o f2
      REQUIRE(test.tuple_addr->value(), ossia::value(std::vector<ossia::value>{1 * 1, 10 * 2 == 1 * 2}));

      g.g.enable(*g.n1);
      g.g.enable(*g.n2);
      g.n1->set_date(2, 1);
      g.n2->set_date(2, 1);

      g.state(); // f1 o f2
      REQUIRE(test.tuple_addr->value(), ossia::value(std::vector<ossia::value>{1 * 1, 10 * 2, 1 * 2, 10 * 3 == 1 * 3}));
    }
    */
}

TEST_CASE("hierarchical_ordering", "hierarchical_ordering") { }

namespace
{
//! The implicit edges, looked for between all the nodes with the closure of the
//! whole graph.
std::vector<std::pair<ossia::graph_node*, ossia::graph_node*>>
all_pairs_implicit_edges(ossia::tc_graph& g, const auto& devices)
{
  std::vector<std::pair<ossia::graph_node*, ossia::graph_node*>> res;
  const auto copy = std::make_unique<ossia::graph_t>(g.m_graph);
  auto& sub = *copy;
  g.sort_all_nodes(sub);
  const auto nodes = g.m_all_nodes;
  ossia::fast_tc tc;
  tc.update(sub);
  for(std::size_t i = 0; i < nodes.size(); i++)
    for(std::size_t j = i + 1; j < nodes.size(); j++)
    {
      auto v1 = g.m_nodes.find(nodes[i]);
      auto v2 = g.m_nodes.find(nodes[j]);
      if(tc.has_edge(v1->second, v2->second) || tc.has_edge(v2->second, v1->second))
        continue;
      if(!ossia::graph_util::find_address_connection(*nodes[i], *nodes[j], devices))
      {
        if(!ossia::graph_util::find_address_connection(*nodes[j], *nodes[i], devices))
          continue;
        std::swap(v1, v2);
      }
      boost::add_edge(
          v2->second, v1->second,
          g.allocate_edge(
              ossia::dependency_connection{}, ossia::outlet_ptr{}, ossia::inlet_ptr{},
              v1->first, v2->first),
          sub);
      tc.update(sub);
      res.emplace_back(v1->first.get(), v2->first.get());
    }
  return res;
}
}

TEST_CASE("nodes and edges come and go", "[graph]")
{
  using namespace ossia;
  TestDevice test;
  const std::vector<net::device_base*> devices{&test.device};
  net::parameter_base* const params[]{
      test.a->get_node().get_parameter(), test.b->get_node().get_parameter(),
      test.c->get_node().get_parameter()};

  std::mt19937 gen{GENERATE(1u, 2u, 3u, 4u, 5u)};
  const auto below
      = [&](std::size_t n) { return std::uniform_int_distribution<int>(0, n - 1)(gen); };

  auto gg = std::make_unique<tc_graph>();
  auto& g = *gg;
  std::vector<std::shared_ptr<node_mock>> nodes;
  std::vector<std::shared_ptr<graph_edge>> edges;
  std::size_t implicit = 0;

  for(int step = 0; step < 300; step++)
  {
    switch(nodes.size() < 5 ? 0 : below(6))
    {
      case 0:
      case 1: {
        auto in = new value_inlet;
        auto out = new value_outlet;
        if(below(3) == 0)
          in->address = params[below(3)];
        if(below(3) == 0)
          out->address = params[below(3)];
        nodes.push_back(std::make_shared<node_mock>(inlets{in}, outlets{out}));
        g.add_node(nodes.back());
        break;
      }
      case 2:
      case 3: {
        // Always towards the newer one: no cycle
        const int to = 1 + below(nodes.size() - 1);
        const int from = below(to);
        edges.push_back(g.allocate_edge(
            immediate_glutton_connection{}, nodes[from]->root_outputs()[0],
            nodes[to]->root_inputs()[0], nodes[from], nodes[to]));
        g.connect(edges.back());
        break;
      }
      case 4: {
        if(edges.empty())
          break;
        const int i = below(edges.size());
        g.disconnect(edges[i]);
        edges.erase(edges.begin() + i);
        break;
      }
      case 5: {
        const int i = below(nodes.size());
        std::erase_if(edges, [&](const auto& e) {
          return e->in_node == nodes[i] || e->out_node == nodes[i];
        });
        g.remove_node(nodes[i]);
        nodes.erase(nodes.begin() + i);
        break;
      }
    }

    REQUIRE(g.m_nodes.size() == nodes.size());
    REQUIRE(boost::num_vertices(g.m_graph) == nodes.size());
    REQUIRE(g.get_nodes().size() == nodes.size());
    for(const auto& [node, vtx] : g.m_nodes)
      REQUIRE(g.m_graph[vtx] == node);

    REQUIRE(boost::num_edges(g.m_graph) == edges.size());
    for(auto [e, end] = boost::edges(g.m_graph); e != end; ++e)
    {
      const auto& edge = g.m_graph[*e];
      REQUIRE(ossia::contains(edges, edge));
      REQUIRE(g.m_graph[boost::source(*e, g.m_graph)] == edge->in_node);
      REQUIRE(g.m_graph[boost::target(*e, g.m_graph)] == edge->out_node);
    }

    const auto expected = all_pairs_implicit_edges(g, devices);
    g.update_fun(g, devices);
    std::vector<std::pair<graph_node*, graph_node*>> found;
    const auto& sub = g.update_fun.m_sub_graph;
    for(auto [e, end] = boost::edges(sub); e != end; ++e)
      if(!sub[*e]->in)
        found.emplace_back(sub[*e]->out_node.get(), sub[*e]->in_node.get());
    implicit += expected.size();
    REQUIRE(found.size() == expected.size());
    for(const auto& e : expected)
      REQUIRE(ossia::contains(found, e));
  }
  CHECK(implicit > 100);
}

TEST_CASE("nodes tied by strict cables run together or not at all", "[graph]")
{
  using namespace ossia;
  std::mt19937 gen{GENERATE(1u, 2u, 3u, 4u, 5u)};
  const auto below
      = [&](std::size_t n) { return std::uniform_int_distribution<int>(0, n - 1)(gen); };

  constexpr int count = 60;
  auto gg = std::make_unique<tc_graph>();
  auto& g = *gg;
  execution_state e;
  std::vector<std::shared_ptr<node_mock>> nodes;
  std::vector<int> group(count), runs(count);
  std::iota(group.begin(), group.end(), 0);
  for(int i = 0; i < count; i++)
  {
    nodes.push_back(std::make_shared<node_mock>(
        inlets{new value_inlet}, outlets{new value_outlet}));
    nodes[i]->fun = [&runs, i](const token_request&, exec_state_facade) { runs[i]++; };
    g.add_node(nodes[i]);
  }
  for(int c = 0; c < count / 2; c++)
  {
    const int to = 1 + below(count - 1);
    const int from = below(to);
    g.connect(g.allocate_edge(
        immediate_strict_connection{}, nodes[from]->root_outputs()[0],
        nodes[to]->root_inputs()[0], nodes[from], nodes[to]));
    std::replace(group.begin(), group.end(), int(group[to]), int(group[from]));
  }

  int ran = 0, held = 0;
  for(int tick = 0; tick < 50; tick++)
  {
    std::vector<bool> asked(count), whole(count, true);
    for(int i = 0; i < count; i++)
    {
      asked[i] = below(6) != 0;
      if(asked[i])
        nodes[i]->set_enabled(true);
      else
        whole[group[i]] = false;
    }
    std::fill(runs.begin(), runs.end(), 0);
    g.state(e);
    for(int i = 0; i < count; i++)
    {
      CAPTURE(tick, i);
      REQUIRE(runs[i] == (whole[group[i]] ? 1 : 0));
      REQUIRE(!nodes[i]->enabled());
      REQUIRE(!nodes[i]->executed());
      (runs[i] ? ran : held) += asked[i];
    }
  }
  CHECK(ran > 100);
  CHECK(held > 100);
}

#if defined(OSSIA_PARALLEL)
TEST_CASE("Nodes that run together write their values", "[dataflow][parallel]")
{
  using namespace ossia;
  constexpr int threads = 4, own = 100, rounds = 20;
  net::generic_device dev{"d"};
  const auto add = [&](const std::string& name) {
    return net::create_node(dev, name).create_parameter(val_type::INT);
  };
  std::vector<net::parameter_base*> addresses;
  for(int i = 0; i < threads * own; i++)
    addresses.push_back(add("/own" + std::to_string(i)));
  auto shared = add("/shared");
  std::vector<int> received;
  shared->add_callback(
      [&](const ossia::value& v) { received.push_back(ossia::convert<int>(v)); });
  std::vector<int> each(threads * own);
  std::iota(each.begin(), each.end(), 0);

  for(int round = 0; round < rounds; round++)
  {
    // The addresses are new: the map of what is written grows meanwhile.
    execution_state state;
    state.set_policy({.commit = tick_setup_options::Ordered});
    std::barrier sync{threads};
    {
      std::vector<std::jthread> all;
      for(int t = 0; t < threads; t++)
        all.emplace_back([&, t] {
          value_port port;
          port.mix_method = data_mix_method::mix_append;
          port.write_value(round * threads + t, 0);
          value_port to_shared;
          to_shared.mix_method = data_mix_method::mix_append;
          to_shared.write_value(0, 0);
          sync.arrive_and_wait();
          for(int i = 0; i < own; i++)
          {
            state.insert(*addresses[t * own + i], port);
            to_shared.get_data()[0].value = t * own + i;
            state.insert(*shared, to_shared);
          }
        });
    }

#if defined(OSSIA_TESTING)
    // Each message has its own place in the order of the tick.
    const auto& policy = dynamic_cast<const local_state_execution_policy&>(*state.m_policy);
    std::vector<int> order;
    for(const auto& [address, messages] : policy.m_valueState)
      for(const auto& message : messages)
        order.push_back(message.second);
    std::ranges::sort(order);
    REQUIRE(order.size() == 2 * threads * own);
    REQUIRE(std::ranges::adjacent_find(order) == order.end());
#endif

    received.clear();
    state.commit();
    std::ranges::sort(received);
    REQUIRE(received == each);
    for(int i = 0; i < threads * own; i++)
      REQUIRE(addresses[i]->value() == ossia::value{round * threads + i / own});
  }
}
#endif
