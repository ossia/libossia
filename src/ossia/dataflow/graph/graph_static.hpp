#pragma once
#include <ossia/audio/audio_parameter.hpp>
#include <ossia/dataflow/bench_state.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/graph/graph_utils.hpp>
#include <ossia/dataflow/graph/node_executors.hpp>
#include <ossia/dataflow/graph/transitive_closure.hpp>
#include <ossia/detail/flat_map.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/editor/scenario/execution_log.hpp>

#include <boost/circular_buffer.hpp>
#include <boost/graph/transitive_closure.hpp>

#include <ossia-config.hpp>

#include <algorithm>
#include <functional>
#include <span>

// #define OSSIA_GRAPH_DEBUG

namespace ossia
{
using filtered_graph_t = std::decay_t<decltype(boost::filtered_graph(
    std::declval<graph_t>(), ordering_edges{nullptr}))>;
template <typename UpdateImpl, typename TickImpl>
struct graph_static final
    : public graph_util
    , public graph_base
{
public:
  UpdateImpl update_fun;
  TickImpl tick_fun{*this};
  std::vector<boost::default_color_type> m_color_map_cache;
  std::vector<boost::detail::DFSVertexInfo<graph_t, filtered_graph_t>> m_stack_cache;
  explicit graph_static(const ossia::graph_setup_options& opt = {})
      : update_fun{*this, opt}
  {
#if !defined(OSSIA_FREESTANDING)
    m_all_nodes.reserve(1024);
    m_enabled_cache.reserve(1024);
    m_topo_order_cache.reserve(1024);
    m_color_map_cache.reserve(1024);
    m_stack_cache.reserve(1024);
    m_positions.reserve(1024);
#endif
  }
  ~graph_static() override { clear(); }

  void sort_all_nodes(const graph_t& gr)
  {
    sort_all_nodes(gr, [&] {
      auto view = boost::filtered_graph{gr, ordering_edges{&gr}};
      custom_topological_sort<graph_t>(
          view, std::back_inserter(m_topo_order_cache), m_color_map_cache,
          m_stack_cache);
    });
  }

  //! `sort` fills m_topo_order_cache.
  template <typename F>
  void sort_all_nodes(const graph_t& gr, F&& sort)
  {
    try
    {
      // Get a total order on nodes
      m_all_nodes.clear();
      m_nodes_without_ports = 0;
      m_all_nodes.reserve(m_nodes.size());

      // TODO this should be doable with a single vector
      m_topo_order_cache.clear();
      m_topo_order_cache.reserve(m_nodes.size());
      sort();

      // First put the ones without any I/O (most likely states)
      for(auto vtx : m_topo_order_cache)
      {
        auto node = gr[vtx].get();
        assert(node);
        if(node->root_inputs().empty() && node->root_outputs().empty())
        {
          m_all_nodes.push_back(node);
        }
      }
      m_nodes_without_ports = m_all_nodes.size();
      // Then the others
      for(auto vtx : m_topo_order_cache)
      {
        auto node = gr[vtx].get();
        assert(node);

        if(!(node->root_inputs().empty() && node->root_outputs().empty()))
        {
          m_all_nodes.push_back(node);
        }
      }
    }
    catch(const boost::not_a_dag&)
    {
      not_sorted();
      ossia::logger().error(
          "Execution graph is not a DAG, nothing will execute: {}",
          graph_util::describe_immediate_cycle(gr));
    }
    catch(const std::exception& e)
    {
      not_sorted();
      ossia::logger().error("Execution graph could not be sorted: {}", e.what());
    }
    catch(...)
    {
      not_sorted();
      ossia::logger().error("Execution graph could not be sorted");
    }
  }

  void state(execution_state& e) override
  {
    try
    {
      // The buses that an address leads to can change while the graph does not.
      const auto buses = e.audio_buses_revision();
      if(m_dirty || buses != m_buses_revision)
      {
        update_fun(*this, e.exec_devices());
        watch_cables(m_topo_order_cache);
        m_dirty = false;
        m_buses_revision = buses;
      }

      // Filter disabled nodes (through strict relationships).
      m_enabled_cache.clear();
      m_enabled_cache.reserve(m_nodes.size());
      m_disabled_cache.reserve(m_nodes.size());

      for(auto node : m_all_nodes)
        if(node->enabled())
          m_enabled_cache.push_back(node);

      disable_strict_nodes_rec(m_enabled_cache, m_disabled_cache);

      if constexpr(TickImpl::in_order)
      {
        // The nodes without ports, the states, run first. What they push to
        // an address reaches the nodes reading it in the tick the state is
        // in, as a cable would carry it, rather than in the next one.
        const std::span<graph_node* const> nodes{m_all_nodes};
        const std::size_t first = std::min(m_nodes_without_ports, nodes.size());
        if(first > 0)
        {
          tick_fun(*this, update_fun, e, nodes.first(first));
          e.apply_states();
        }
        tick_fun(*this, update_fun, e, nodes.subspan(first));
      }
      else
      {
        // The parallel executor runs the nodes without ports first and reads
        // the queues again before running the others itself.
        tick_fun(*this, update_fun, e, m_all_nodes);
      }

#if defined(OSSIA_EXECUTION_LOG)
      auto log = g_exec_log.log_executed_nodes(m_graph, m_all_nodes);
#endif

      finish_nodes(m_nodes, e);
    }
    catch(const boost::not_a_dag&)
    {
      ossia::logger().error("Execution graph is not a DAG.");
      return;
    }
  }

  [[nodiscard]] const graph_t& impl() const { return m_graph; }
  graph_t& impl() { return m_graph; }
  std::vector<graph_node*> m_all_nodes;
  //! How many nodes at the start of m_all_nodes have no ports.
  std::size_t m_nodes_without_ports{};

  std::vector<graph_vertex_t> m_topo_order_cache;

protected:
  void print(std::ostream& stream) override { print_graph(m_graph, stream); }

private:
  void not_sorted() noexcept
  {
    m_all_nodes.clear();
    m_nodes_without_ports = 0;
    m_topo_order_cache.clear();
  }

  std::vector<graph_node*> m_enabled_cache;
  std::vector<graph_node*> m_disabled_cache;
  uint64_t m_buses_revision{};

  friend class ::DataflowTest;
};

//! That a node runs after another one without a cable between them.
struct node_dependency
{
  graph_vertex_t after{};
  graph_vertex_t before{};
  //! The next one of the same node, in the list they are in.
  int next{-1};
};

//! Orders the nodes that write to a bus of the audio device before those that
//! read it, as a cable would. Where that would close a loop, the ports are
//! marked: the loop goes through the feedback of the bus.
struct bus_order
{
  //! A graph is sorted on the audio thread when it changes.
  void reserve([[maybe_unused]] std::size_t n)
  {
#if defined(OSSIA_PROTOCOL_AUDIO) && !defined(OSSIA_FREESTANDING)
    m_readers.reserve(n);
    m_writers.reserve(n);
    m_vertices.reserve(n);
    m_seen.reserve(n);
    m_lists.reserve(n);
    m_stack.reserve(n);
    m_positions.reserve(n);
    m_dependencies.reserve(4 * n);
#endif
  }

  [[nodiscard]] std::span<const node_dependency> dependencies() const noexcept
  {
#if defined(OSSIA_PROTOCOL_AUDIO)
    return m_dependencies;
#else
    return {};
#endif
  }

  //! Finds the dependencies. They are kept beside the graph, whose edges stay
  //! as they are.
  template <typename Graph_T, typename DevicesT>
  void update(Graph_T& g, const DevicesT& devices)
  {
#if defined(OSSIA_PROTOCOL_AUDIO)
    const ossia::graph_t& graph = g.m_graph;
    find_users(graph, devices);
    m_dependencies.clear();
    m_lists.assign(boost::num_vertices(graph), {});
    for(const auto& w : m_writers)
    {
      const auto rs = readers(w.bus);
      if(rs.empty())
        continue;
      // The dependencies added for a writer lead to it: what it runs after does
      // not change until the next one.
      visit_dependencies(w.vertex, graph);
      for(const auto& r : rs)
      {
        if(m_seen[r.vertex])
          mark_feedback(r, w);
        else
          add(r.vertex, w.vertex);
      }
    }
#endif
  }

  //! For the schedulings that order the nodes by all their addresses: marks the
  //! ports of the loops that are left in `order`.
  template <typename DevicesT>
  void mark_loops(
      [[maybe_unused]] const ossia::graph_t& graph,
      [[maybe_unused]] const DevicesT& devices,
      [[maybe_unused]] std::span<const graph_vertex_t> order)
  {
#if defined(OSSIA_PROTOCOL_AUDIO)
    find_users(graph, devices);
    m_positions.assign(boost::num_vertices(graph), 0);
    for(std::size_t i = 0; i < order.size(); i++)
      m_positions[order[i]] = i;
    for(const auto& w : m_writers)
      for(const auto& r : readers(w.bus))
        if(m_positions[r.vertex] <= m_positions[w.vertex])
          mark_feedback(r, w);
#endif
  }

  //! Appends the vertices of the graph to `order`, each after those it depends
  //! on.
  void sort(
      [[maybe_unused]] const ossia::graph_t& graph,
      [[maybe_unused]] std::vector<graph_vertex_t>& order)
  {
#if defined(OSSIA_PROTOCOL_AUDIO)
    enum : char
    {
      unseen,
      open,
      done
    };
    const std::size_t count = boost::num_vertices(graph);
    m_seen.assign(count, unseen);
    m_stack.clear();
    const auto enter = [&](graph_vertex_t v) {
      m_seen[v] = open;
      m_stack.push_back({v, 0, m_lists[v].first});
    };
    for(graph_vertex_t root = 0; root < count; root++)
    {
      if(m_seen[root] != unseen)
        continue;
      enter(root);
      while(!m_stack.empty())
      {
        auto& cur = m_stack.back();
        const auto& edges = graph.out_edge_list(cur.vertex);
        graph_vertex_t next{};
        if(cur.edge < edges.size())
        {
          const auto& e = edges[cur.edge++];
          if(const auto& cable = *e.get_property(); cable.delayed() || cable.off)
            continue;
          next = e.get_target();
        }
        else if(cur.dependency >= 0)
        {
          const auto& d = m_dependencies[cur.dependency];
          cur.dependency = d.next;
          next = d.before;
        }
        else
        {
          m_seen[cur.vertex] = done;
          order.push_back(cur.vertex);
          m_stack.pop_back();
          continue;
        }

        if(m_seen[next] == unseen)
          enter(next);
        else if(m_seen[next] == open)
          throw boost::not_a_dag{};
      }
    }
#endif
  }

private:
#if defined(OSSIA_PROTOCOL_AUDIO)
  template <typename Port>
  struct user
  {
    ossia::virtual_audio_parameter* bus{};
    graph_vertex_t vertex{};
    Port* port{};
  };
  struct dependency_list
  {
    int first{-1};
    int last{-1};
  };
  struct visit
  {
    graph_vertex_t vertex{};
    std::size_t edge{};
    int dependency{};
  };

  template <typename DevicesT>
  void find_users(const ossia::graph_t& graph, const DevicesT& devices)
  {
    const std::size_t count = boost::num_vertices(graph);
    m_readers.clear();
    m_writers.clear();
    // In the order of the vertices: which edge of a loop is the delayed one does
    // not depend on where the nodes are in memory.
    for(graph_vertex_t vertex = 0; vertex < count; vertex++)
    {
      auto& node = *graph[vertex];
      ossia::for_each_inlet(node, [&](ossia::inlet& in) {
        if(in.which() != ossia::audio_port::which)
          return;
        auto& port = static_cast<ossia::audio_inlet&>(in);
        port.feedback_buses.clear();
        if(!may_read(port))
          return;
        each_bus(port, devices, [&](ossia::virtual_audio_parameter* bus) {
          m_readers.push_back({bus, vertex, &port});
        });
      });
      ossia::for_each_outlet(node, [&](ossia::outlet& out) {
        if(out.which() != ossia::audio_port::which)
          return;
        auto& port = static_cast<ossia::audio_outlet&>(out);
        port.feedback_buses.clear();
        if(!may_write(port))
          return;
        each_bus(port, devices, [&](ossia::virtual_audio_parameter* bus) {
          m_writers.push_back({bus, vertex, &port});
        });
      });
    }

    // The readers of a bus are next to each other. A bus that only goes to the
    // card has none, and orders nothing.
    std::ranges::sort(m_readers, [](const auto& a, const auto& b) {
      return std::less<>{}(a.bus, b.bus) || (a.bus == b.bus && a.vertex < b.vertex);
    });
  }

  [[nodiscard]] std::span<const user<ossia::audio_inlet>>
  readers(const ossia::virtual_audio_parameter* bus) const
  {
    return std::ranges::equal_range(
        m_readers, bus, std::less<>{}, [](const auto& r) { return r.bus; });
  }

  static void mark_feedback(const auto& reader, const auto& writer)
  {
    mark(*writer.port, writer.bus);
    mark(*reader.port, writer.bus);
  }

  static bool is_glutton(const ossia::graph_edge* e) noexcept
  {
    return e->con.target<ossia::immediate_glutton_connection>();
  }

  //! Whether the inlet may read its address in some tick, depending on the nodes
  //! that are enabled: see init_inlet.
  static bool may_read(const ossia::inlet& in) noexcept
  {
    if(in.flags & ossia::inlet::address_off)
      return false;
    return (in.flags & ossia::inlet::address_mixed) || in.sources.empty()
           || ossia::any_of(in.sources, [](const ossia::graph_edge* e) {
      return !e->con.target<ossia::immediate_strict_connection>() && !e->delayed();
    });
  }

  //! Whether the outlet may write to its address: see teardown_outlet.
  static bool may_write(const ossia::outlet& out) noexcept
  {
    return ossia::all_of(
               out.targets, [](const ossia::graph_edge* e) { return e->observer; })
           || ossia::any_of(out.targets, is_glutton);
  }

  template <typename DevicesT, typename F>
  static void each_bus(const auto& port, const DevicesT& devices, F f)
  {
    if(port.address)
      apply_to_destination(
          port.address, devices, [&](ossia::net::parameter_base* p, bool) {
        if(auto bus = dynamic_cast<ossia::virtual_audio_parameter*>(p))
          f(bus);
      }, do_nothing_for_nodes{});
  }

  static void mark(auto& port, const ossia::audio_parameter* bus)
  {
    if(!ossia::contains(port.feedback_buses, bus))
      port.feedback_buses.push_back(bus);
  }

  void add(graph_vertex_t after, graph_vertex_t before)
  {
    const int index = int(m_dependencies.size());
    auto& list = m_lists[after];
    if(list.last >= 0)
      m_dependencies[list.last].next = index;
    else
      list.first = index;
    list.last = index;
    m_dependencies.push_back({after, before});
  }

  //! Marks in m_seen `node` and all the nodes it runs after. The delayed cables
  //! and those that are off do not order their nodes.
  void visit_dependencies(graph_vertex_t node, const ossia::graph_t& graph)
  {
    m_seen.assign(boost::num_vertices(graph), false);
    m_vertices.clear();
    m_vertices.push_back(node);
    while(!m_vertices.empty())
    {
      const auto v = m_vertices.back();
      m_vertices.pop_back();
      if(m_seen[v])
        continue;
      m_seen[v] = true;
      for(const auto& e : graph.out_edge_list(v))
        if(const auto& cable = *e.get_property(); !cable.delayed() && !cable.off)
          m_vertices.push_back(e.get_target());
      for(int d = m_lists[v].first; d >= 0; d = m_dependencies[d].next)
        m_vertices.push_back(m_dependencies[d].before);
    }
  }

  std::vector<user<ossia::audio_inlet>> m_readers;
  std::vector<user<ossia::audio_outlet>> m_writers;
  std::vector<node_dependency> m_dependencies;
  //! Per vertex, those of its node.
  std::vector<dependency_list> m_lists;
  std::vector<graph_vertex_t> m_vertices;
  std::vector<visit> m_stack;
  std::vector<char> m_seen;
  std::vector<std::size_t> m_positions;
#endif
};

struct simple_update
{
  bus_order m_order;
  template <typename Graph_T>
  simple_update(Graph_T& g, const ossia::graph_setup_options& opt)
  {
    m_order.reserve(1024);
  }

  template <typename Graph_T, typename DevicesT>
  void operator()(Graph_T& g, const DevicesT& devices)
  {
    m_order.update(g, devices);
    if(m_order.dependencies().empty())
      g.sort_all_nodes(g.m_graph);
    else
      g.sort_all_nodes(
          g.m_graph, [&] { m_order.sort(g.m_graph, g.m_topo_order_cache); });
  }
};

//! With what the addresses will add, which has to be as if the cables that are
//! off were not there
inline void copy_cables_on(const graph_t& from, graph_t& to)
{
  to = from;
  boost::remove_edge_if([&to](const auto& e) { return to[e]->off; }, to);
}

struct bfs_update
{
public:
  template <typename Graph_T>
  bfs_update(Graph_T& g, const ossia::graph_setup_options& opt)
      : m_color{boost::make_two_bit_color_map_fast(
          0, boost::get(boost::vertex_index, g.m_graph))}
  {
    m_loops.reserve(1024);
  }

  template <typename Graph_T, typename DevicesT>
  void operator()(Graph_T& g, const DevicesT& devices)
  {
    auto& m_graph = g.m_graph;
    auto& m_nodes = g.m_nodes;
    auto& m_all_nodes = g.m_all_nodes;
    const auto N = boost::num_vertices(m_graph);
    // m_color.clear();
    // m_color.reserve(N);
    copy_cables_on(m_graph, m_sub_graph);

    g.sort_all_nodes(m_graph);
    if(m_all_nodes.size() != N)
      return;
    // m_active_nodes is in topo order

    for(std::size_t i = 0; i < N; i++)
    {
      ossia::graph_node* n1 = m_all_nodes[i];
      for(std::size_t j = i + 1; j < N; j++)
      {
        ossia::graph_node* n2 = m_all_nodes[j];

        auto source_vtx = m_nodes.find(n1)->second;
        auto sink_vtx = m_nodes.find(n2)->second;
        if(find_path(source_vtx, sink_vtx, m_sub_graph))
          continue;
        if(find_path(sink_vtx, source_vtx, m_sub_graph))
          continue;

        if(graph_util::find_address_connection(*n1, *n2, devices))
        {
          auto src_it = m_nodes.find(n1);
          auto sink_it = m_nodes.find(n2);
          assert(src_it != m_nodes.end());
          assert(sink_it != m_nodes.end());
          auto edge = g.allocate_edge(
              ossia::dependency_connection{}, ossia::outlet_ptr{}, ossia::inlet_ptr{},
              src_it->first, sink_it->first);
          boost::add_edge(sink_it->second, src_it->second, edge, m_sub_graph);

#if defined(OSSIA_GRAPH_DEBUG)
          auto all_nodes_old = std::move(m_all_nodes);
          m_all_nodes.clear();
          sort_all_nodes(sub_graph);
          m_all_nodes = std::move(all_nodes_old);
#endif
        }
        else if(graph_util::find_address_connection(*n2, *n1, devices))
        {
          auto src_it = m_nodes.find(n2);
          auto sink_it = m_nodes.find(n1);
          auto edge = g.allocate_edge(
              ossia::dependency_connection{}, ossia::outlet_ptr{}, ossia::inlet_ptr{},
              src_it->first, sink_it->first);
          boost::add_edge(sink_it->second, src_it->second, edge, m_sub_graph);

#if defined(OSSIA_GRAPH_DEBUG)
          auto all_nodes_old = std::move(m_all_nodes);
          m_all_nodes.clear();
          sort_all_nodes(sub_graph);
          m_all_nodes = std::move(all_nodes_old);
#endif
        }
      }
    }

    g.sort_all_nodes(m_sub_graph);
    m_loops.mark_loops(m_graph, devices, g.m_topo_order_cache);
  }

  bool find_path(graph_vertex_t source, graph_vertex_t sink, graph_t& graph)
  {
    bool ok = false;
    struct bfs_find_visitor
    {
      graph_vertex_t node_to_find{};
      bool& ok;
      bool discover_vertex(graph_vertex_t u, const graph_t&) const noexcept
      {
        if(u == node_to_find)
          ok = true;
        return ok;
      }
    } to_find{sink, ok};

    m_queue.clear();

    const auto N = boost::num_vertices(graph);
    if(m_queue.capacity() <= N)
      m_queue.set_capacity(N);

    m_color.resize(N);

    ossia::bfs::breadth_first_search_simple(graph, source, to_find, m_queue, m_color);
    return ok;
  }
  graph_t m_sub_graph;

private:
  bus_order m_loops;
  boost::circular_buffer<graph_vertex_t> m_queue;

  using pmap_type = decltype(boost::make_two_bit_color_map_fast(
      0, get(boost::vertex_index, graph_t{})));

  pmap_type m_color;
};

template <typename Impl>
struct tc_update
{
  Impl impl;

public:
  template <typename Graph_T>
  tc_update(Graph_T& g, const ossia::graph_setup_options& opt)
  {
    m_loops.reserve(1024);
  }
  template <typename Graph_T, typename DevicesT>
  void operator()(Graph_T& g, const DevicesT& devices)
  {
    copy_cables_on(g.m_graph, m_sub_graph);

    g.sort_all_nodes(m_sub_graph);

    if(tc_add_addresses(g, g.m_nodes, g.m_all_nodes, devices))
      g.sort_all_nodes(m_sub_graph);
    m_loops.mark_loops(g.m_graph, devices, g.m_topo_order_cache);
  }

  graph_t m_sub_graph;

private:
  bus_order m_loops;

  //! The nodes in the order they were sorted, of which a port has an address.
  struct addressed_node
  {
    ossia::graph_node* node{};
    bool in{}, out{};
  };
  std::vector<addressed_node> m_addressed;

  //! Between two nodes which are not connected, what one writes to an address
  //! the other reads makes an edge. Only the nodes with addresses are looked
  //! at, and the transitive closure, which costs far more than the rest, is
  //! only made once two of them have one in common.
  //!
  //! Returns whether there is such an edge.
  template <typename Devices>
  bool tc_add_addresses(
      auto& g, auto& nodes, const std::vector<graph_node*>& all_nodes,
      const Devices& devices)
  {
    // m_active_nodes is in topo order

    // note: this is not enough.
    // eg consider
    //                 n1
    //              /       \  ..
    //  /a->n2->/b            /b->n3->/a
    // depending on the sort the connection may not happen, if n3 happens
    // before n2
    //.. is it a problem ? we should just sort every "non-connected" node ?
    // What we do is : do the topo sort, and only add edges if they don't
    // create cycles. That is, if there is already path from n2 to n1 we don't
    // add the edge. The order is defined... by what ? maybe we have to run
    // this every tick ? :( If using the topo sort order (eg DFS) we can do it
    // statically, else it's dynamically.

    // another case : [b -> c]   [a -> b]
    // if the first node occurs before the second there won't be any chaining,
    // while we want to ensure that there will be chainings. So: for each pair:
    // check if there is a path from one to the other. Problem: [a -> b]  [b ->
    // a] : which comes first ? one has to resolve the ambiguity manually.

    const auto has_address = [](const auto& port) { return bool(port.address); };
    m_addressed.clear();
    for(ossia::graph_node* n : all_nodes)
      if(const addressed_node a{
             n, any_of_inlet(*n, has_address), any_of_outlet(*n, has_address)};
         a.in || a.out)
        m_addressed.push_back(a);

    bool added = false;
    bool closed = false;
    for(std::size_t i = 0; i < m_addressed.size(); i++)
    {
      const auto& n1 = m_addressed[i];
      for(std::size_t j = i + 1; j < m_addressed.size(); j++)
      {
        const auto& n2 = m_addressed[j];

        ossia::graph_node *source{}, *sink{};
        if(n1.out && n2.in
           && graph_util::find_address_connection(*n1.node, *n2.node, devices))
        {
          source = n1.node;
          sink = n2.node;
        }
        else if(
            n2.out && n1.in
            && graph_util::find_address_connection(*n2.node, *n1.node, devices))
        {
          source = n2.node;
          sink = n1.node;
        }
        else
        {
          continue;
        }

        if(!closed)
        {
          impl.update(m_sub_graph);
          closed = true;
        }

        const auto src_it = nodes.find(source);
        const auto sink_it = nodes.find(sink);
        if(impl.has_edge(src_it->second, sink_it->second)
           || impl.has_edge(sink_it->second, src_it->second))
          continue;

        auto edge = g.allocate_edge(
            ossia::dependency_connection{}, ossia::outlet_ptr{}, ossia::inlet_ptr{},
            src_it->first, sink_it->first);
        boost::add_edge(sink_it->second, src_it->second, edge, m_sub_graph);
        impl.update(m_sub_graph);
        added = true;
      }
    }
    return added;
  }
};

struct fast_tc
{
public:
  using transitive_closure_t = boost::adjacency_list<
      boost::vecS, boost::vecS, boost::directedS, ossia::graph_node*, int64_t>;

  [[nodiscard]] bool has_edge(int source_vtx, int sink_vtx) const
  {
    return boost::edge(source_vtx, sink_vtx, m_transitive_closure).second;
  }
  void update(const graph_t& sub_graph)
  {
    m_transitive_closure = transitive_closure_t{};
    ossia::transitive_closure(sub_graph, m_transitive_closure, m_tcState);

#if defined(OSSIA_GRAPH_DEBUG)
    auto vertices = boost::vertices(sub_graph);
    for(auto i = vertices.first; i != vertices.second; i++)
    {
      tclos[*i] = sub_graph[*i].get();
      assert(tclos[*i]);
    }
    print_graph(tclos, std::cout);
#endif
  }
  transitive_closure_t m_transitive_closure;
  ossia::TransitiveClosureState<graph_t, transitive_closure_t> m_tcState;
};

struct boost_tc
{
public:
  using transitive_closure_t = boost::adjacency_list<
      boost::vecS, boost::vecS, boost::directedS, ossia::graph_node*, int64_t>;

  [[nodiscard]] bool has_edge(int source_vtx, int sink_vtx) const
  {
    return boost::edge(source_vtx, sink_vtx, m_transitive_closure).second;
  }

  void update(const graph_t& sub_graph)
  {
    m_transitive_closure = transitive_closure_t{};
    boost::transitive_closure(sub_graph, m_transitive_closure);

#if defined(OSSIA_GRAPH_DEBUG)
    auto vertices = boost::vertices(sub_graph);
    for(auto i = vertices.first; i != vertices.second; i++)
    {
      tclos[*i] = sub_graph[*i].get();
      assert(tclos[*i]);
    }
    print_graph(tclos, std::cout);
#endif
  }

private:
  transitive_closure_t m_transitive_closure;
};

using tc_graph = graph_static<tc_update<fast_tc>, static_exec>;
using bfs_graph = graph_static<bfs_update, static_exec>;

using logged_tc_graph = graph_static<tc_update<fast_tc>, static_exec_logger>;
}
