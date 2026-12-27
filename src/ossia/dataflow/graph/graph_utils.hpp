#pragma once
#include <ossia/dataflow/bench_state.hpp>
#include <ossia/dataflow/bypass.hpp>
#include <ossia/dataflow/data_copy.hpp>
#include <ossia/dataflow/dataflow.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/for_each_port.hpp>
#include <ossia/dataflow/graph/breadth_first_search.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/graph/graph_ordering.hpp>
#include <ossia/dataflow/graph/small_graph.hpp>
#include <ossia/dataflow/graph_edge.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/step_gate.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/disable_fpe.hpp>
#include <ossia/detail/flat_set.hpp>
#include <ossia/detail/math.hpp>
#include <ossia/detail/ptr_set.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <boost/graph/adjacency_list.hpp>
#include <boost/graph/filtered_graph.hpp>
#include <boost/predef.h>
// broken due to dynamic_property_map requiring rtti...
// #include <boost/graph/graphviz.hpp>
#include <boost/graph/topological_sort.hpp>

#include <ankerl/unordered_dense.h>

#include <vector>

#if BOOST_LIB_STD_GNU >= BOOST_VERSION_NUMBER(13, 0, 0) \
    && BOOST_VERSION_NUMBER <= BOOST_VERSION_NUMBER(1, 83, 0)
#define OSSIA_SMALL_VECTOR_ALLOCATOR_REBIND_FAILS 1
#endif

class DataflowTest;
namespace ossia
{
using graph_t = boost::adjacency_list<
    boost::smallvecS, boost::smallvecS, boost::directedS, node_ptr,
    std::shared_ptr<graph_edge>>;
}
namespace boost::detail
{

template <>
class stored_edge_property<unsigned long, std::shared_ptr<ossia::graph_edge>>
    : public stored_edge<unsigned long>
{
  using Vertex = unsigned long;
  using Property = std::shared_ptr<ossia::graph_edge>;
  typedef stored_edge_property self;
  typedef stored_edge<Vertex> Base;

public:
  typedef Property property_type;
  inline stored_edge_property() { }
  inline stored_edge_property(Vertex target, Property p = {})
      : stored_edge<Vertex>(target)
      , m_property(std::move(p))
  {
  }
  stored_edge_property(self&& x) noexcept
      : Base(static_cast<Base&&>(x))
      , m_property(std::move(x.m_property))
  {
  }
  stored_edge_property(self const& x)
      : Base(static_cast<Base const&>(x))
      , m_property(std::move(const_cast<self&>(x).m_property))
  {
  }
  self& operator=(self&& x)
  {
    // NOTE: avoid 'Base::operator=(x);' broken on SGI MIPSpro (bug
    // 55771 of Mozilla).
    static_cast<Base&>(*this) = static_cast<Base&&>(x);
    m_property = std::move(x.m_property);
    return *this;
  }
  self& operator=(self const& x)
  {
    // NOTE: avoid 'Base::operator=(x);' broken on SGI MIPSpro (bug
    // 55771 of Mozilla).
    static_cast<Base&>(*this) = static_cast<Base const&>(x);
    m_property = std::move(const_cast<self&>(x).m_property);
    return *this;
  }
  inline Property& get_property() noexcept { return m_property; }
  inline const Property& get_property() const noexcept { return m_property; }

protected:
  Property m_property;
};

}

namespace boost
{
namespace detail
{

template <typename G>
using VertexDescriptor = typename graph_traits<G>::vertex_descriptor;
template <typename G, typename FilteredG>
using OutEdgeIterator = std::decay_t<decltype(std::get<0>(
    out_edges(std::declval<VertexDescriptor<G>>(), std::declval<FilteredG>())))>;

template <typename G, typename FilteredG>
using DFSVertexInfo = std::pair<
    typename graph_traits<G>::vertex_descriptor,
    std::pair<
        boost::optional<typename graph_traits<G>::edge_descriptor>,
        std::pair<OutEdgeIterator<G, FilteredG>, OutEdgeIterator<G, FilteredG>>>>;

template <
    typename IncidenceGraph, typename FilteredGraph, class DFSVisitor, class ColorMap>
void custom_depth_first_visit_impl(
    const FilteredGraph& g, typename graph_traits<IncidenceGraph>::vertex_descriptor u,
    DFSVisitor& vis, ColorMap color,
    std::vector<DFSVertexInfo<IncidenceGraph, FilteredGraph>>& stack)
{
  constexpr detail::nontruth2 func;
  BOOST_CONCEPT_ASSERT((IncidenceGraphConcept<IncidenceGraph>));
  BOOST_CONCEPT_ASSERT((DFSVisitorConcept<DFSVisitor, IncidenceGraph>));
  typedef typename graph_traits<IncidenceGraph>::vertex_descriptor Vertex;
  typedef typename graph_traits<IncidenceGraph>::edge_descriptor Edge;
  BOOST_CONCEPT_ASSERT((ReadWritePropertyMapConcept<ColorMap, Vertex>));
  typedef typename property_traits<ColorMap>::value_type ColorValue;
  BOOST_CONCEPT_ASSERT((ColorValueConcept<ColorValue>));
  typedef color_traits<ColorValue> Color;
  typedef typename graph_traits<IncidenceGraph>::out_edge_iterator Iter;
  typedef std::pair<Vertex, std::pair<boost::optional<Edge>, std::pair<Iter, Iter>>>
      VertexInfo;

  boost::optional<Edge> src_e;

  // Possible optimization for vector
  stack.clear();
  stack.reserve(num_vertices(g));

  put(color, u, Color::gray());
  vis.discover_vertex(u, g);
  auto [ei, ei_end] = out_edges(u, g);

  if(func(u, g))
  {
    // If this vertex terminates the search, we push empty range
    stack.push_back(std::make_pair(
        u, std::make_pair(boost::optional<Edge>(), std::make_pair(ei_end, ei_end))));
  }
  else
  {
    stack.push_back(std::make_pair(
        u, std::make_pair(boost::optional<Edge>(), std::make_pair(ei, ei_end))));
  }
  while(!stack.empty())
  {
    auto& back = stack.back();
    u = back.first;
    src_e = back.second.first;
    boost::tie(ei, ei_end) = back.second.second;
    stack.pop_back();
    // finish_edge has to be called here, not after the
    // loop. Think of the pop as the return from a recursive call.
    if(src_e)
    {
      call_finish_edge(vis, src_e.get(), g);
    }
    while(ei != ei_end)
    {
      Vertex v = target(*ei, g);
      vis.examine_edge(*ei, g);
      ColorValue v_color = get(color, v);
      if(v_color == Color::white())
      {
        vis.tree_edge(*ei, g);
        src_e = *ei;
        stack.push_back(
            std::make_pair(u, std::make_pair(src_e, std::make_pair(++ei, ei_end))));
        u = v;
        put(color, u, Color::gray());
        vis.discover_vertex(u, g);
        boost::tie(ei, ei_end) = out_edges(u, g);
        if(func(u, g))
        {
          ei = ei_end;
        }
      }
      else
      {
        if(v_color == Color::gray())
        {
          vis.back_edge(*ei, g);
        }
        else
        {
          vis.forward_or_cross_edge(*ei, g);
        }
        call_finish_edge(vis, *ei, g);
        ++ei;
      }
    }
    put(color, u, Color::black());
    vis.finish_vertex(u, g);
  }
}
}

template <
    typename VertexListGraph, typename FilteredGraph, class DFSVisitor, class ColorMap>
void custom_depth_first_search(
    const FilteredGraph& g, DFSVisitor vis, ColorMap color,
    typename graph_traits<VertexListGraph>::vertex_descriptor start_vertex,
    std::vector<boost::detail::DFSVertexInfo<VertexListGraph, FilteredGraph>>& stack)
{
  typedef typename graph_traits<VertexListGraph>::vertex_descriptor Vertex;
  BOOST_CONCEPT_ASSERT((DFSVisitorConcept<DFSVisitor, VertexListGraph>));
  typedef typename property_traits<ColorMap>::value_type ColorValue;
  typedef color_traits<ColorValue> Color;

  for(auto [ui, ui_end] = vertices(g); ui != ui_end; ++ui)
  {
    Vertex u = *ui;
    put(color, u, Color::white());
    vis.initialize_vertex(u, g);
  }

  if(start_vertex != detail::get_default_starting_vertex(g))
  {
    vis.start_vertex(start_vertex, g);
    detail::custom_depth_first_visit_impl<VertexListGraph>(
        g, start_vertex, vis, color, stack);
  }

  for(auto [ui, ui_end] = vertices(g); ui != ui_end; ++ui)
  {
    Vertex u = *ui;
    ColorValue u_color = get(color, u);
    if(u_color == Color::white())
    {
      vis.start_vertex(u, g);
      detail::custom_depth_first_visit_impl<VertexListGraph>(g, u, vis, color, stack);
    }
  }
}

}
namespace ossia
{
inline void remove_vertex(typename graph_t::vertex_descriptor v, graph_t& g)
{
  typedef typename graph_t::directed_category Cat;
  g.removing_vertex(v, boost::graph_detail::iterator_stability(g.m_vertices));
  boost::detail::remove_vertex_dispatch(g, v, Cat());
}

template <typename VertexListGraph, typename FilteredGraph, typename OutputIterator>
void custom_topological_sort(
    FilteredGraph& g, OutputIterator result,
    std::vector<boost::default_color_type>& color_map,
    std::vector<boost::detail::DFSVertexInfo<VertexListGraph, FilteredGraph>>& stack)
{
  color_map.clear();
  color_map.resize(boost::num_vertices(g));

  auto map = boost::make_iterator_property_map(
      color_map.begin(), boost::get(boost::vertex_index, g), color_map[0]);

  boost::custom_depth_first_search<VertexListGraph>(
      g, boost::topo_sort_visitor<OutputIterator>(result), map,
      boost::detail::get_default_starting_vertex(g), stack);

  // depth_first_search(g, params.visitor(TopoVisitor(result)));
}

using graph_vertex_t = graph_t::vertex_descriptor;
using graph_edge_t = graph_t::edge_descriptor;

#if !defined(OSSIA_NO_FAST_CONTAINERS)
template <typename T, typename V>
using dense_shared_ptr_map = ankerl::unordered_dense::map<
    std::shared_ptr<T>, V, egur_hash, pointer_equal,
#if defined(OSSIA_SMALL_VECTOR_ALLOCATOR_REBIND_FAILS)
    std::vector<std::pair<std::shared_ptr<T>, V>>
#else
    ossia::small_vector<std::pair<std::shared_ptr<T>, V>, 1024>
#endif
    >;
#else
template <typename T, typename V>
using dense_shared_ptr_map
    = ossia::hash_map<std::shared_ptr<T>, V, egur_hash, pointer_equal>;
#endif
using node_map = ossia::dense_shared_ptr_map<ossia::graph_node, graph_vertex_t>;

using node_flat_set = ossia::flat_set<graph_node*>;
enum class node_ordering
{
  topological,
  temporal,
  hierarchical
};

template <typename T>
auto apply_con(const T& visitor, ossia::connection& con)
{
  auto tgt = con.target();
  switch(con.which().index())
  {
    case ossia::connection::index_of<immediate_glutton_connection>().index():
      return visitor(*reinterpret_cast<immediate_glutton_connection*>(tgt));
      break;
    case ossia::connection::index_of<immediate_strict_connection>().index():
      return visitor(*reinterpret_cast<immediate_strict_connection*>(tgt));
      break;
    case ossia::connection::index_of<delayed_glutton_connection>().index():
      return visitor(*reinterpret_cast<delayed_glutton_connection*>(tgt));
      break;
    case ossia::connection::index_of<delayed_strict_connection>().index():
      return visitor(*reinterpret_cast<delayed_strict_connection*>(tgt));
      break;
    case ossia::connection::index_of<dependency_connection>().index():
      return visitor(*reinterpret_cast<dependency_connection*>(tgt));
      break;
    default:
      return visitor();
      break;
  }
}
template <typename T>
auto apply_con(const T& visitor, const ossia::connection& con)
{
  auto tgt = con.target();
  switch(con.which().index())
  {
    case ossia::connection::index_of<immediate_glutton_connection>().index():
      return visitor(*reinterpret_cast<const immediate_glutton_connection*>(tgt));
      break;
    case ossia::connection::index_of<immediate_strict_connection>().index():
      return visitor(*reinterpret_cast<const immediate_strict_connection*>(tgt));
      break;
    case ossia::connection::index_of<delayed_glutton_connection>().index():
      return visitor(*reinterpret_cast<const delayed_glutton_connection*>(tgt));
      break;
    case ossia::connection::index_of<delayed_strict_connection>().index():
      return visitor(*reinterpret_cast<const delayed_strict_connection*>(tgt));
      break;
    case ossia::connection::index_of<dependency_connection>().index():
      return visitor(*reinterpret_cast<const dependency_connection*>(tgt));
      break;
    default:
      return visitor();
      break;
  }
}

template <typename Graph_T, typename IO>
void print_graph(Graph_T& g, IO& stream)
{
#if 0
  std::stringstream s;
  boost::write_graphviz(
      s, g,
      [&](auto& out, auto v) {
    if(g[v] && !g[v]->label().empty())
      out << "[label=\"" << g[v]->label() << "\"]";
    else
      out << "[]";
      },
      [](auto&&...) {});

  stream << s.str() << "\n";
#endif
}

//! Those after which the node that receives has to run
struct ordering_edges
{
  const graph_t* g{};

  bool operator()(const boost::graph_traits<graph_t>::edge_descriptor& e) const
  {
    const auto& edge = *(*g)[e];
    return !edge.off && !edge.delayed();
  }
};

struct OSSIA_EXPORT graph_util
{
  //! The values of an inlet that a state or a scene wrote in this buffer
  static ossia::value_port* written_directly(inlet& in, const execution_state& e)
  {
    auto* const values = in.target<ossia::value_port>();
    return values && values->written_directly(e.samples_since_start) ? values : nullptr;
  }

  static void pull_from_parameter(inlet& in, execution_state& e)
  {
    apply_to_destination(
        in.address, e.exec_devices(),
        [&](ossia::net::parameter_base* addr, bool) {
      auto* const direct = written_directly(in, e);
      if(direct && !direct->is_event)
        return;
      if(in.scope & port::scope_t::local)
      {
        e.find_and_copy(*addr, in);
      }
      else if(in.scope & port::scope_t::global)
      {
        e.copy_from_global(*addr, in);
      }
      if(direct)
        direct->sort_by_time();
        },
        [&](ossia::net::node_base* node, bool) { e.copy_from_global_node(*node, in); });
  }

  /// Init : what happens just before a node is going to be executed
  static void init_outlet(outlet& out, execution_state& e)
  {
    out.visit(clear_data{});
    if(out.which() == audio_port::which)
      static_cast<audio_outlet&>(out).begin_tick(e.tick_index);

    out.pre_process();
  }

  //! The same as below, for an inlet whose sources were chosen or are watched.
  static void init_chosen_inlet(inlet& in, execution_state& e);

  static void init_inlet(inlet& in, execution_state& e)
  {
    if(in.flags & (inlet::address_off | inlet::address_mixed | inlet::watched))
    {
      [[unlikely]];
      init_chosen_inlet(in, e);
      return;
    }

    bool must_copy = in.sources.empty();

    for(const graph_edge* edge : in.sources)
    {
      must_copy |= ossia::apply_con(init_must_copy_visitor{*edge}, edge->con);
    }

    if(must_copy)
      pull_from_parameter(in, e);
    // A cable now feeds a MIDI inlet bound to a device: the inlet no longer
    // reads the device, so the keys held there never get their note off to
    // it. They are stopped first, before what the cable brings.
    else if(in.address && in.target<ossia::midi_port>())
      e.release_held_notes(in);

    const std::size_t kind
        = in.sources.size() > 1 ? in.which() : std::size_t(ossia::audio_port::which);
    if(kind == ossia::value_port::which)
    {
      auto& port = static_cast<ossia::value_inlet&>(in).data;
      for(auto edge : in.sources)
      {
        const std::size_t before = port.get_data().size();
        ossia::apply_con(init_node_visitor{in, *edge, e}, edge->con);
        port.merge_from(before);
      }
    }
    else if(kind == ossia::midi_port::which)
    {
      auto& port = static_cast<ossia::midi_inlet&>(in);
      auto& merge = port.begin_merge();
      const std::size_t first = port.data.messages.size();
      for(std::size_t i = 0; i < in.sources.size(); i++)
      {
        auto edge = in.sources[i];
        merge.sources[i].begin = port.data.messages.size();
        ossia::apply_con(init_node_visitor{in, *edge, e}, edge->con);
        merge.sources[i].end = port.data.messages.size();
      }
      merge.merge(port.data.messages, first);
    }
    else if(!in.sources.empty())
    {
      for(auto edge : in.sources)
        ossia::apply_con(init_node_visitor{in, *edge, e}, edge->con);
      if(auto* direct = written_directly(in, e))
        direct->sort_by_time();
    }

    if(auto* audio = in.target<ossia::audio_port>())
      fit_to_tick(*audio, e.bufferSize);

    in.pre_process();
  }

  //! What reaches an audio inlet is sized by whoever produced it: a node set up
  //! for another block size, a device, a delay line. Nodes index their inputs
  //! with the tick's timings, so every channel is made to span exactly the tick
  //! (an empty one becomes silence rather than a null buffer).
  static void fit_to_tick(ossia::audio_port& port, int frames) noexcept
  {
    if(frames <= 0)
      return;
    for(auto& chan : port)
      if(chan.size() != std::size_t(frames))
        chan.resize(frames);
  }

  static void init_node(graph_node& n, execution_state& e)
  {
    if(n.not_fp_safe())
    {
      [[unlikely]];
      disable_fpe();
    }

    // Clear the outputs of the node
    for_each_outlet(n, [&](auto& port) { init_outlet(port, e); });

    // Copy from environment and previous ports to inputs
    for_each_inlet(n, [&](auto& port) { init_inlet(port, e); });
  }

  /// Teardown : what happens just after a node has executed
  static bool writes_to_address(outlet& out)
  {
    // An outlet with no connection writes to its address; edges that only
    // observe it are not connections
    bool must_copy = true;
    for(const auto& tgt : out.targets)
    {
      if(!tgt->observer)
      {
        must_copy = false;
        break;
      }
    }

    // If some following glutton nodes aren't enabled, then we copy to the
    // env.
    for(const auto& tgt : out.targets)
    {
      must_copy |= ossia::apply_con(env_writer{out, *tgt}, tgt->con);
    }

    // if there are two outgoing glutton connections, one active, the other
    // inactive then we want to copy through cable for the first one, and
    // through env for the second one
    return must_copy;
  }

  static void teardown_inlet(inlet& in, execution_state&)
  {
    in.post_process();
    in.visit(clear_data{});
  }

  static void teardown_outlets(const graph_node& n, execution_state& e)
  {
    if(n.not_fp_safe())
    {
      [[unlikely]];
      disable_fpe();
    }

    // Copy from output ports to environment
    // Clear the outputs of the node
    if(n.address_gate) [[unlikely]]
    {
      for_each_outlet(n, [&](auto& port) { port.post_process(); });
      n.address_gate->write(n, e);
    }
    else
    {
      for_each_outlet(n, [&](auto& port) {
        port.post_process();
        if(writes_to_address(port))
          port.write(e);
      });
    }
  }

  static void teardown_node(const graph_node& n, execution_state& e)
  {
    teardown_outlets(n, e);

    // Copy from environment and previous ports to inputs
    for_each_inlet(n, [&](auto& port) { teardown_inlet(port, e); });
  }

  /*
    static void disable_strict_nodes_bfs(const graph_t& graph)
    {
      // while(Find a non-marked disabled node)
      // Do a BFS from it
      ossia::flat_map<graph_vertex_t, boost::two_bit_color_type> mark;
      struct disable_visitor : public boost::default_bfs_visitor
      {
          void discover_vertex(graph_vertex_t vtx, graph_t& g) const
          {
            auto ptr = g[vtx].get();

          }
      };
    }
  */

  static bool disable_strict_nodes(const graph_node* node)
  {
    if(node->muted())
      return true;

    auto test_disable_inlet = [&](const ossia::inlet& inlet) {
      if(inlet.stopping)
        return true;
      for(const auto& edge : inlet.sources)
      {
        assert(edge);
        assert(edge->out_node);

        if(immediate_strict_connection* sc
           = edge->con.target<immediate_strict_connection>())
        {
          if((sc->required_sides
              & immediate_strict_connection::required_sides_t::outbound)
             && node->enabled() && !edge->out_node->enabled())
          {
            return true;
          }
        }
        else if(
            delayed_strict_connection* delay
            = edge->con.target<delayed_strict_connection>())
        {
          const auto n = ossia::apply(data_size{}, delay->buffer);
          if(n == 0 || delay->pos >= n)
          {
            return true;
          }
        }
      }
      return false;
    };

    auto test_disable_outlet = [&](const ossia::outlet& outlet) {
      if(outlet.stopping)
        return true;
      for(const auto& edge : outlet.targets)
      {
        assert(edge->in_node);

        if(auto sc = edge->con.target<immediate_strict_connection>())
        {
          if((sc->required_sides
              & immediate_strict_connection::required_sides_t::inbound)
             && node->enabled() && !edge->in_node->enabled())
          {
            return true;
          }
        }
      }
      return false;
    };

    if(!any_of_inlet(*node, test_disable_inlet)
       && !any_of_outlet(*node, test_disable_outlet))
      return false;

    // Only the pair a bypassed node uses matters to it.
    if(node->bypassed())
    {
      return ossia::any_of(node->root_outputs(), [&](const ossia::outlet* out) {
        const auto in = node->passed_inlet(*out);
        return in && (test_disable_inlet(*in) || test_disable_outlet(*out));
      });
    }
    return true;
  }

  static void
  disable_strict_nodes(const node_flat_set& enabled_nodes, node_flat_set& ret)
  {
    for(graph_node* node : enabled_nodes)
    {
      if(disable_strict_nodes(node))
        ret.insert(node);
    }
  }

  static void disable_strict_nodes_rec(
      node_flat_set& cur_enabled_node, node_flat_set& disabled_cache)
  {
    do
    {
      disabled_cache.clear();
      disable_strict_nodes(cur_enabled_node, disabled_cache);
      for(ossia::graph_node* n : disabled_cache)
      {
        n->disable();

        cur_enabled_node.erase(n);
      }

    } while(!disabled_cache.empty());
  }

  //! The same, for nodes that are each there once, in any order.
  static void disable_strict_nodes_rec(
      std::vector<graph_node*>& enabled, std::vector<graph_node*>& disabled)
  {
    for(;;)
    {
      disabled.clear();
      for(graph_node* node : enabled)
        if(disable_strict_nodes(node))
          disabled.push_back(node);
      if(disabled.empty())
        return;
      for(graph_node* node : disabled)
        node->disable();
      std::erase_if(enabled, [](const graph_node* n) { return !n->enabled(); });
    }
  }

  //! Names the nodes of a cycle made of non-delayed edges, if there is one.
  //! Iterative DFS: O(V + E), no recursion depth bound on large graphs.
  static std::string describe_immediate_cycle(const graph_t& gr);

  static void log_inputs(const graph_node&, ossia::logger_type& logger);
  static void log_outputs(const graph_node&, ossia::logger_type& logger);

  static void check_inputs(const graph_node&, execution_state& e);
  static void
  check_outputs(const graph_node&, execution_state& e, const ossia::token_request& req);
  static void run_scaled(graph_node& first_node, execution_state& e);

#if !defined(NDEBUG)
#define OSSIA_DEBUG_MISBEHAVING_NODES 1
#endif
  static void run_tokens(graph_node& first_node, execution_state& e)
  {
    for(auto& request : first_node.requested_tokens)
    {
      if(request.releases_notes || request.stops_notes) [[unlikely]]
        apply_stops_before(first_node, request, e);
      first_node.begin_request(request, e);
      first_node.run(request, {&e});
      first_node.process_time(request, e);
#if defined(OSSIA_DEBUG_MISBEHAVING_NODES)
      check_outputs(first_node, e, request);
#endif
    }
  }

  static void exec_node(graph_node& first_node, execution_state& e)
  {
    init_node(first_node, e);
    first_node.begin_execution();

#if defined(OSSIA_DEBUG_MISBEHAVING_NODES)
    check_inputs(first_node, e);
#endif

    if(first_node.bypass_state().engaged)
    {
      [[unlikely]];
      const bool ran = run_bypassed(first_node, e);
      first_node.set_executed(true);
      teardown_bypassed(first_node, e, ran);
      return;
    }
    run_tokens(first_node, e);

    first_node.set_executed(true);
    teardown_node(first_node, e);
  }

  static void
  exec_node(graph_node& first_node, execution_state& e, ossia::logger_type& logger)
  {
    init_node(first_node, e);
    first_node.begin_execution();

#if defined(OSSIA_DEBUG_MISBEHAVING_NODES)
    check_inputs(first_node, e);
#endif

    log_inputs(first_node, logger);
    const bool engaged = first_node.bypass_state().engaged;
    bool ran = true;
    if(engaged)
      ran = run_bypassed(first_node, e);
    else
      run_tokens(first_node, e);
    log_outputs(first_node, logger);

    first_node.set_executed(true);
    if(engaged)
      teardown_bypassed(first_node, e, ran);
    else
      teardown_node(first_node, e);
  }

  // These methods are only accessed by ossia::graph
  static bool can_execute(graph_node& node, const execution_state&)
  {
    return all_of_inlet(node, [](const auto& inlet) {
      // A port can execute if : - it has source ports and all its source
      // ports have executed

      // if there was a strict connection, this node would have been
      // disabled so we can just do the following check.
      bool previous_nodes_executed = ossia::all_of(inlet.sources, [&](graph_edge* edge) {
        return edge->out_node->executed()
               || (!edge->out_node->enabled() /* && bool(inlet->address) */
                   /* TODO check that it's in scope */)
               || edge->delayed();
      });

      // it does not have source ports ; we have to check for variables :
      // find if address available in local / global scope
      return !inlet.sources.empty() ? previous_nodes_executed : true; // TODO
    });
  }

  //! A node whose process stopped and started again within this execution:
  //! what it held is stopped where the new run begins, in its own outputs,
  //! once it has run.
  static void apply_stops_before(
      graph_node& n, ossia::token_request& request, execution_state& e)
  {
    const bool releases = request.releases_notes;
    if(request.stops_notes)
      n.all_notes_off();
    request.stops_notes = false;
    request.releases_notes = false;
    if(!releases)
      return;
    const auto timestamp = request.physical_start(e.modelToSamplesRatio);
    for(ossia::outlet* out : n.root_outputs())
      if(out->which() == ossia::midi_port::which)
        static_cast<ossia::midi_outlet*>(out)->release_held_notes_at(timestamp);
  }

  //! A node whose process stopped and which has run everything it was asked:
  //! it will not write to its outputs again, so what it holds is stopped at
  //! the other end of them, cable by cable and on its device.
  static void release_notes_after(graph_node& n, execution_state& e)
  {
    for(ossia::outlet* out : n.root_outputs())
    {
      if(out->which() != ossia::midi_port::which)
        continue;

      auto& held = static_cast<ossia::midi_outlet*>(out)->held;
      if(held.empty())
        continue;

      for(ossia::graph_edge* edge : out->targets)
        if(edge->in && edge->in->which() == ossia::midi_port::which)
          static_cast<ossia::midi_inlet*>(edge->in)->release_source(*edge, held);

      e.release_held_notes(*out);
      held.clear();
    }
  }

  static void finish_nodes(const node_map& nodes, execution_state& e)
  {
    for(auto& node : nodes)
    {
      ossia::graph_node& n = *node.first;
      if(n.stop_requested()) [[unlikely]]
      {
        const auto stops = n.take_notes_to_stop();
        if(stops.all_off)
          n.all_notes_off();
        if(stops.release)
          release_notes_after(n, e);
      }
      if(n.executed())
        n.set_executed(false);
      if(n.enabled())
        n.requested_tokens.clear();
    }
  }

  template <typename DevicesT>
  static auto find_address_connection(
      ossia::graph_node& source, ossia::graph_node& sink, const DevicesT& devices)
  {
    return any_of_outlet(source, [&](auto& outlet) {
      return any_of_inlet(sink, [&](auto& inlet) {
        bool ok = false;
        apply_to_destination(
            outlet.address, devices,
            [&](ossia::net::parameter_base* p1, bool) {
          apply_to_destination(
              inlet.address, devices,
              [&](ossia::net::parameter_base* p2, bool) {
            if(p1 == p2)
              ok = true;
              },
              do_nothing_for_nodes{});
            },
            do_nothing_for_nodes{});
        return ok;
      });
    });
  }
};

struct OSSIA_EXPORT graph_base : graph_interface
{
  graph_base() noexcept
  {
#if !defined(OSSIA_FREESTANDING)
    m_nodes.reserve(1024);
    m_node_list.reserve(1024);
#endif
  }
  [[nodiscard]] std::span<ossia::graph_node* const>
  get_nodes() const noexcept final override
  {
    return std::span{m_node_list};
  }

  auto add_node_impl(node_ptr n)
  {
    // auto& bench = *ossia::bench_ptr();
    // bench[n.get()];

    reset_inlet_channels(*n);

    auto vtx = boost::add_vertex(n, m_graph);
    n->graph_order = ++m_last_order;
    m_node_list.push_back(n.get());
    m_nodes.insert({std::move(n), vtx});
    m_dirty = true;
    return vtx;
  }

  void add_node(node_ptr n) final override
  {
    if(m_nodes.find(n) == m_nodes.end())
    {
      add_node_impl(std::move(n));
    }
  }

  //! The cables of a node that are off: its ports do not list them.
  [[nodiscard]] ossia::small_vector<graph_edge*, 8>
  edges_off(const graph_node& n) const final override
  {
    ossia::small_vector<graph_edge*, 8> res;
    for(auto [e, end] = boost::edges(m_graph); e != end && res.size() < n.cables_off; ++e)
      if(const auto& edge = m_graph[*e];
         edge && edge->off && (edge->in_node.get() == &n || edge->out_node.get() == &n))
        res.push_back(edge.get());
    return res;
  }

  void remove_node(const node_ptr& n) final override
  {
    for(auto edge : edges_off(*n))
      disconnect(edge);
    for_each_inlet(*n, [&](auto& port) {
      auto s = port.sources;
      for(auto edge : s)
        disconnect(edge);
    });
    for_each_outlet(*n, [&](auto& port) {
      auto s = port.targets;
      for(auto edge : s)
        disconnect(edge);
    });

    auto it = m_nodes.find(n);
    if(it != m_nodes.end())
    {
      const graph_vertex_t removed = it->second;
      boost::clear_vertex(removed, m_graph);
      remove_vertex(removed, m_graph);
      m_nodes.erase(it);

      // The vertices are indices: the next ones took a step back
      for(auto& [node, vtx] : m_nodes)
        if(vtx > removed)
          --vtx;
    }
    ossia::remove_one(m_node_list, n.get());
    m_dirty = true;
  }

  void connect(std::shared_ptr<graph_edge> edge) final override
  {
    if(edge)
    {
      edge->init();

      graph_vertex_t in_vtx, out_vtx;
      auto it1 = m_nodes.find(edge->in_node);
      if(it1 == m_nodes.end())
        in_vtx = add_node_impl(edge->in_node);
      else
        in_vtx = it1->second;

      auto it2 = m_nodes.find(edge->out_node);
      if(it2 == m_nodes.end())
        out_vtx = add_node_impl(edge->out_node);
      else
        out_vtx = it2->second;

      // TODO check that two edges can be added
      boost::add_edge(in_vtx, out_vtx, edge, m_graph);
      m_dirty = true;
    }
  }

  void disconnect(const std::shared_ptr<graph_edge>& edge) final override
  {
    disconnect(edge.get());
  }

  void disconnect(graph_edge* edge) final override
  {
    if(edge)
    {
      const auto it = m_nodes.find(edge->in_node);
      const auto source = edge->out_node;
      const auto out = edge->out;
      edge->clear();
      if(source && any_of_outlet(*source, [&](const outlet& o) { return &o == out; }))
        out->update_fallback();
      if(it == m_nodes.end())
        return;

      // Edges go from the node which receives to the one which sends
      auto [e, end] = boost::out_edges(it->second, m_graph);
      e = std::find_if(
          e, end, [&](const graph_edge_t& k) { return m_graph[k].get() == edge; });
      if(e != end)
      {
        const std::shared_ptr<graph_edge> keep = m_graph[*e];
        boost::remove_edge(e, m_graph);
        m_dirty = true;
      }
    }
  }

  void clear() final override
  {
    // TODO clear all the connections, ports, etc, to ensure that there is no
    // shared_ptr loop
    for(auto [e, end] = boost::edges(m_graph); e != end; ++e)
    {
      if(const auto& edge = m_graph[*e])
        edge->clear();
    }
    for(auto& node : m_nodes)
    {
      node.first->clear();
    }
    m_dirty = true;
    m_nodes.clear();
    m_node_list.clear();
    m_graph.clear();
  }

  void mark_dirty() final override { m_dirty = true; }

  //! Whether an audio port may start or stop using its address, and with it the
  //! buses that order the nodes, along with this cable.
  static bool changes_buses(const graph_edge& edge) noexcept
  {
    const auto has_bus = [](const auto* port) {
      return port && port->which() == audio_port::which && port->address;
    };
    return has_bus(edge.in) || has_bus(edge.out);
  }

  //! Once the nodes are sorted: which cables need another sort when they are
  //! turned on or off. \p order is empty if there is a cycle.
  void watch_cables(std::span<const graph_vertex_t> order)
  {
    const bool sorted = order.size() == boost::num_vertices(m_graph);
    m_positions.resize(order.size());
    if(sorted)
      for(std::size_t i = 0; i < order.size(); i++)
        m_positions[order[i]] = i;
    for(auto [e, end] = boost::edges(m_graph); e != end; ++e)
    {
      auto& edge = *m_graph[*e];
      const bool against = sorted && edge.off && !edge.delayed()
                           && m_positions[(*e).m_target] >= m_positions[(*e).m_source];
      edge.sort_again
          = !sorted || against || changes_buses(edge) ? &m_dirty : nullptr;
    }
  }

  ~graph_base() override { clear(); }

  node_map m_nodes;
#if defined(OSSIA_FREESTANDING)
  ossia::small_vector<ossia::graph_node*, 16> m_node_list;
#else
  ossia::small_vector<ossia::graph_node*, 1024> m_node_list;
#endif

  graph_t m_graph;
  std::vector<std::size_t> m_positions;

  uint64_t m_last_order{};
  bool m_dirty{};
};
}
