// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/dataflow/bypass.hpp>
#include <ossia/detail/math.hpp>
#include <ossia/dataflow/dataflow.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/for_each_port.hpp>
#include <ossia/dataflow/fx_node.hpp>
#include <ossia/dataflow/data_copy.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/graph_edge.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/dataflow/step_gate.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/logger.hpp>

#include <algorithm>
#include <utility>

namespace ossia
{
audio_buffer_pool::audio_buffer_pool() = default;
audio_buffer_pool::~audio_buffer_pool() = default;

audio_buffer_pool& audio_buffer_pool::instance() noexcept
{
  static audio_buffer_pool p;
  return p;
}

#if defined(OSSIA_SCENARIO_DATAFLOW)
node_process::node_process(node_ptr n)
{
  assert(n);
  node = std::move(n);
}

void node_process::offset_impl(time_value date) { }

void node_process::transport_impl(time_value date) { }

void node_process::start()
{
  // TODO reset all delay buffer positions
}

void node_process::stop()
{
  if(node)
    node->request_all_notes_off();
}

void node_process::pause() { }

void node_process::resume() { }

void node_process::mute_impl(bool) { }

node_process::~node_process() = default;
#endif
/*
graph_edge::graph_edge(
    connection c, std::size_t pout, std::size_t pin, node_ptr pout_node,
    node_ptr pin_node) noexcept
    : graph_edge{c, pout_node->outputs()[pout], pin_node->inputs()[pin],
                 std::move(pout_node), std::move(pin_node)}
{
}
*/
graph_edge::graph_edge(
    connection c, outlet_ptr pout, inlet_ptr pin, node_ptr pout_node,
    node_ptr pin_node) noexcept
    : con{c}
    , out{std::move(pout)}
    , in{std::move(pin)}
    , out_node{std::move(pout_node)}
    , in_node{std::move(pin_node)}
{
  assert(out_node);
  assert(in_node);
}

template <typename T>
struct alloc_observer
{
  std::allocator<T> alloc;
  std::size_t& request;
  template <typename U>
  using rebind = alloc_observer<U>;
  using value_type = T;

  alloc_observer(std::size_t& request) noexcept
      : request(request)
  {
    // Tricky note: std::make/allocate_shared store the allocator. Thus the allocated size depend on alloc_observer / edge_pool_alloc size.
    // To get the correct size, we have to make sure that sizeof(alloc_observer) == sizeof(edge_pool_alloc) (which is just a shared_ptr)

    static_assert(sizeof(alloc_observer<T>) == sizeof(std::shared_ptr<int>));
  }

  template <typename U>
  alloc_observer(alloc_observer<U> const& other) noexcept
      : request(other.request)
  {
    static_assert(sizeof(alloc_observer<T>) == sizeof(std::shared_ptr<int>));
    static_assert(sizeof(alloc_observer<U>) == sizeof(std::shared_ptr<int>));
  }

  T* allocate(const std::size_t n) noexcept
  {
    request = sizeof(T);
    return alloc.allocate(n);
  }
  void deallocate(T* ptr, const size_t n) noexcept { return alloc.deallocate(ptr, n); }
};

std::size_t graph_edge::size_of_allocated_memory_by_make_shared() noexcept
{
  struct private_bypass : graph_edge
  {
  public:
    private_bypass() = default;
  };
  std::size_t request{};
  alloc_observer<private_bypass> alloc{request};

  std::allocate_shared<private_bypass, alloc_observer<private_bypass>>(alloc);

  return request;
}

void graph_edge::count_off(bool b) noexcept
{
  if(!in_node || !out_node || std::exchange(m_counted, b) == b)
    return;
  const auto count = [b](graph_node& n) { b ? n.cables_off++ : n.cables_off--; };
  count(*in_node);
  if(in_node != out_node)
    count(*out_node);
  count_stopped(b ? 1 : -1);
}

void graph_edge::count_stopped(int by) noexcept
{
  using strict = immediate_strict_connection;
  bool source{}, sink{};
  if(auto s = con.target<strict>())
  {
    source = s->required_sides & strict::inbound;
    sink = s->required_sides & strict::outbound;
  }
  else if(con.target<delayed_strict_connection>())
  {
    sink = true;
  }
  if(source
     && ossia::any_of_outlet(*out_node, [&](const ossia::outlet& p) { return &p == out; }))
    out->stopping += by;
  if(sink
     && ossia::any_of_inlet(*in_node, [&](const ossia::inlet& p) { return &p == in; }))
    in->stopping += by;
}

void outlet::update_fallback() noexcept
{
  if(fallback)
    fallback->set_enabled(ossia::none_of(targets, [&](const graph_edge* e) {
      return e != fallback && !e->observer;
    }));
}

void graph_edge::init() noexcept
{
  count_off(off);
  if(in && out && in_node && out_node)
  {
    bool found_in = false;
    bool found_out = false;
    ossia::for_each_inlet(*in_node, [&](ossia::inlet& e) { found_in |= &e == in; });
    ossia::for_each_outlet(*out_node, [&](ossia::outlet& e) { found_out |= &e == out; });
    if(!found_in || !found_out)
    {
      ossia::logger().error("Trying to connect missing inlets / outlets");
      return;
    }
    if(!off)
    {
      out->connect(this);
      in->connect(this);
      set_order(order);
      if(out->fallback != this)
        out->update_fallback();
    }
    // For those that are off, as they are turned on while the graph plays
    in->sources.reserve(in->sources.size() + in_node->cables_off);
    out->targets.reserve(out->targets.size() + out_node->cables_off);
    if(in->which() == midi_port::which)
      static_cast<midi_inlet*>(in)->prepare_merge(
          in->sources.size() + in_node->cables_off);

    if(auto delay = con.target<delayed_glutton_connection>())
    {
      out->visit(init_delay_line{delay->buffer});
    }
    else if(auto sdelay = con.target<delayed_strict_connection>())
    {
      out->visit(init_delay_line{sdelay->buffer});
    }
  }
  else if(!con.target<dependency_connection>())
  {
    ossia::logger().error("Missing in_node / out_node");
  }
}

void graph_edge::set_order(int32_t o) noexcept
{
  order = o;
  if(!in)
    return;

  auto& s = in->sources;
  auto it = ossia::find(s, this);
  if(it == s.end())
    return;
  const auto before = [](const graph_edge& a, const graph_edge& b) {
    return a.order != b.order ? a.order < b.order : a.rank < b.rank;
  };
  while(it != s.begin() && before(*this, **(it - 1)))
  {
    std::iter_swap(it, it - 1);
    --it;
  }
  while(it + 1 != s.end() && before(**(it + 1), *this))
  {
    std::iter_swap(it, it + 1);
    ++it;
  }
}

void graph_edge::set_enabled(bool on) noexcept
{
  if(on != off)
    return;
  off = !on;
  count_off(off);
  if(sort_again)
    *sort_again = true;
  if(!in || !out || !in_node || !out_node)
    return;
  if(!ossia::any_of_inlet(*in_node, [&](const ossia::inlet& p) { return &p == in; })
     || !ossia::any_of_outlet(
         *out_node, [&](const ossia::outlet& p) { return &p == out; }))
    return;

  if(on)
  {
    // What was delayed before it was turned off is not played now
    if(auto delay = con.target<delayed_glutton_connection>())
      delay->pos = ossia::apply(data_size{}, delay->buffer);
    else if(auto sdelay = con.target<delayed_strict_connection>())
      sdelay->pos = ossia::apply(data_size{}, sdelay->buffer);
    out->connect(this);
    in->connect(this);
    set_order(order);
  }
  else
  {
    if(out->which() == midi_port::which && in->which() == midi_port::which)
    {
      auto& to = *static_cast<midi_inlet*>(in);
      to.release_source(*this, static_cast<const midi_outlet*>(out)->held);
      to.forget_source(this);
    }
    out->disconnect(this);
    in->disconnect(this);
  }
  if(out->fallback != this)
    out->update_fallback();
}

graph_edge::~graph_edge()
{
  clear();
}

void graph_edge::clear() noexcept
{
  if(in && out && in_node && out_node)
  {
    bool found_in = false;
    bool found_out = false;
    ossia::for_each_inlet(*in_node, [&](ossia::inlet& e) { found_in |= &e == in; });
    ossia::for_each_outlet(*out_node, [&](ossia::outlet& e) { found_out |= &e == out; });
    if(found_out && out->fallback == this)
      out->fallback = nullptr;
    if(found_in && found_out)
    {
      // Whatever the source left sounding through this cable would never be
      // stopped: the sink finds the note offs in its inlet the next time it
      // runs.
      if(!off && out->which() == midi_port::which && in->which() == midi_port::which)
      {
        auto& to = *static_cast<midi_inlet*>(in);
        to.release_source(*this, static_cast<const midi_outlet*>(out)->held);
        to.forget_source(this);
      }

      out->disconnect(this);
      in->disconnect(this);
    }
    else
    {
      ossia::logger().error("Trying to disconnect missing inlets / outlets");
    }
  }

  count_off(false);
  sort_again = nullptr;
  con = connection{};
  out = {};
  in = {};
  out_node.reset();
  in_node.reset();
}

graph_node::~graph_node()
{
  for(auto inl : m_inlets)
    delete inl;
  for(auto outl : m_outlets)
    delete outl;
}

void graph_node::prepare(const execution_state& st) noexcept
{
  struct
  {
    std::size_t buffer_size{};
    void operator()(ossia::audio_port& p) const noexcept
    {
      if(p.empty())
        p.set_channels(2);

      for(auto& c : p.get())
      {
        c.shrink_to_fit();
        c.reserve(buffer_size);
      }
    }
    void operator()(ossia::midi_port& p) const noexcept { p.messages.reserve(128); }
    void operator()(ossia::value_port& p) const noexcept { }
    void operator()(ossia::geometry_port& p) const noexcept { }
  } vis;
  for(auto& in : this->m_inlets)
  {
    in->visit(vis);
  }
  for(auto& out : this->m_outlets)
  {
    out->visit(vis);
  }
}

graph_node::graph_node() noexcept = default;

bool graph_node::consumes(const execution_state&) const noexcept
{
  return false;
}

void graph_node::run(const token_request& t, exec_state_facade) noexcept { }

std::string graph_node::label() const noexcept
{
  return {};
}

bool graph_node::has_port_inputs() const noexcept
{
  return any_of_inlet(*this, [](const inlet& inlet) { return !inlet.sources.empty(); });
}

bool graph_node::has_global_inputs() const noexcept
{
  return any_of_inlet(*this, [&](const inlet& inlet) {
    return (inlet.scope & port::scope_t::global) && bool(inlet.address);
  });
}

bool graph_node::has_local_inputs(const execution_state& st) const noexcept
{
  return any_of_inlet(*this, [&](const inlet& inlet) {
    if(inlet.scope & port::scope_t::local)
    {
      bool b = false;

      // TODO optimize by stopping when found
      apply_to_destination(
          inlet.address, st.exec_devices(),
          [&](ossia::net::parameter_base* addr, bool) {
        if(!b || st.in_local_scope(*addr))
          b = true;
          },
          do_nothing_for_nodes{});

      if(b)
        return true;

      if(consumes(st))
        return true;
    }
    return false;
  });
}

void graph_node::clear() noexcept
{
  for_each_inlet(*this, [](auto& port) {
    for(ossia::graph_edge* e : port.cables())
    {
      e->clear();
    }
  });
  for_each_outlet(*this, [](auto& port) {
    for(ossia::graph_edge* e : port.cables())
    {
      e->clear();
    }
  });

  for(auto outl : m_outlets)
  {
    delete outl;
  }
  for(auto inl : m_inlets)
  {
    delete inl;
  }
  m_inlets.clear();
  m_outlets.clear();
}

void graph_node::request(const token_request& req) noexcept
{
  /*
  if(std::abs(req.date - req.prev_date) > 1000)
  {
    std::cerr << typeid(this).name() << " " << req.prev_date << " => " <<
  req.date << std::endl;
  }
  */

  if(requested_tokens.size() == requested_tokens.capacity() || m_next_request
     || request_gate::any()) [[unlikely]]
    request_marked(req);
  else
    requested_tokens.push_back(req);
}

void graph_node::request_marked(const token_request& req) noexcept
{
  if(requested_tokens.size() == requested_tokens.capacity())
  {
    if(requested_tokens.capacity() >= split_requests)
    {
      m_refused++;
      keep_position_changes(req);
      return;
    }
    requested_tokens.reserve(split_requests);
  }
  auto& tk = requested_tokens.emplace_back(req);
  if(m_next_request & ~leaves_gate)
    mark_token(tk);
  address_gate = request_gate::current();
  mark_next_request(leaves_gate, address_gate != nullptr);
}

void graph_node::mark_token(token_request& tk) noexcept
{
  const auto marks = std::exchange(m_next_request, 0);
  if(marks & starts_run)
    tk.start_discontinuous = true;
  if(marks & ends_run)
    tk.end_discontinuous = true;
  tk.releases_notes = marks & releases_notes;
  tk.stops_notes = marks & stops_notes;
  tk.restarts = marks & restarts_node;
  if(marks & jumps)
    tk.discontinuity = true;
}

void graph_node::token_missed(const token_request&) noexcept { }

void graph_node::keep_notes_to_stop() noexcept
{
  for(const auto& t : requested_tokens)
  {
    if(t.releases_notes)
      m_next_request |= releases_notes;
    if(t.stops_notes)
      m_next_request |= stops_notes;
  }
}

auto graph_node::take_notes_to_stop() noexcept -> notes_to_stop
{
  keep_notes_to_stop();
  const notes_to_stop res{
      bool(m_next_request & releases_notes), bool(m_next_request & stops_notes)};
  m_next_request &= ~(releases_notes | stops_notes);
  m_stop_requested = false;
  return res;
}

void graph_node::request_stop_token() noexcept
{
  token_request tk;
  if(!requested_tokens.empty())
  {
    tk = requested_tokens.back();
    tk.offset += abs(tk.date - tk.prev_date);
    tk.prev_date = tk.date;
    tk.musical_start_last_bar = tk.musical_end_last_bar;
    tk.musical_start_position = tk.musical_end_position;
    if(tk.start_sample >= 0 && tk.length_sample >= 0)
    {
      // On the last sample played: the one after may not be in the buffer.
      tk.start_sample += std::max(tk.length_sample - 1, 0);
      tk.length_sample = 0;
    }
    tk.start_discontinuous = false;
    tk.end_discontinuous = false;
    tk.discontinuity = false;
    tk.releases_notes = false;
    tk.stops_notes = false;
    tk.restarts = false;
  }
  request(tk);
}

void graph_node::process_time(
    const ossia::token_request& req, execution_state& st) noexcept
{
  auto [s, d] = exec_state_facade{&st}.timings(req);
  this->m_processed_frames += d;
}

void graph_node::begin_request(
    const ossia::token_request& req, execution_state& st) noexcept
{
  // A span length is never negative, so the frame counter cannot follow a
  // rewind. The playhead can: map the date of the tick's first sample through
  // the same model -> sample map the spans are taken from. Set before the
  // tick runs, so that run() sees where its own first sample is.
  if(req.speed != 0.)
    this->m_transport_frames = req.start_date_to_physical(st.modelToSamplesRatio);
}

void graph_node::all_notes_off() noexcept { }

const ossia::inlet* graph_node::forwarded_inlet(const ossia::outlet&) const noexcept
{
  return nullptr;
}

void graph_node::set_bypass(bool b, bypass_route route) noexcept
{
  auto* const buffers = m_bypass_buffers.get();
  const bool passes = b && route.valid() && buffers;
  // Without a route, what was passing until now is still to fade out.
  const bool same_route = !route.valid() || !buffers || route == buffers->route;
  if(b == m_bypass.bypassed && passes == m_bypass.passes && same_route)
    return;

  m_bypass.bypassed = b;
  m_bypass.passes = passes;
  if(route.valid() && buffers)
    buffers->route = route;
  m_bypass.switched = true;
  m_bypass.engaged = true;
  if(m_muted)
    m_bypass.snap = true;
}

void graph_node::set_bypass_buffers(std::unique_ptr<bypass_buffers>& b) noexcept
{
  if(b && m_bypass_buffers)
  {
    b->route = m_bypass_buffers->route;
    b->dry = m_bypass_buffers->dry;
  }
  std::swap(m_bypass_buffers, b);
  if(!m_bypass_buffers)
    m_bypass.passes = false;
}

bypass_route graph_node::passing_route() const noexcept
{
  return m_bypass.passes && m_bypass_buffers ? m_bypass_buffers->route : bypass_route{};
}

const ossia::inlet* graph_node::passed_inlet(const ossia::outlet& out) const noexcept
{
  if(!m_bypass.bypassed)
    return forwarded_inlet(out);
  if(!m_bypass.passes || !m_bypass_buffers)
    return nullptr;

  const auto along = [&](bypass_route r) -> const ossia::inlet* {
    const bool leads = ossia::valid_index(r.outlet, m_outlets)
                       && ossia::valid_index(r.inlet, m_inlets)
                       && m_outlets[r.outlet] == &out
                       && m_inlets[r.inlet]->which() == out.which();
    return leads ? m_inlets[r.inlet] : nullptr;
  };
  if(auto in = along(m_bypass_buffers->route))
    return in;
  for(const auto& r : m_bypass_buffers->more)
    if(auto in = along(r))
      return in;
  return nullptr;
}

void graph_node::run_pass_through(
    const token_request&, bypass_route, exec_state_facade) noexcept
{
}

void release_held_notes(const graph_interface& g, execution_state& e)
{
  for(ossia::graph_node* n : g.get_nodes())
    for(ossia::outlet* out : n->root_outputs())
      e.release_held_notes(*out);
}

nonowning_graph_node::~nonowning_graph_node()
{
  m_inlets.clear();
  m_outlets.clear();
}

void nonowning_graph_node::clear() noexcept
{
  for(auto inl : m_inlets)
  {
    for(ossia::graph_edge* e : inl->sources)
    {
      e->clear();
    }
  }
  for(auto outl : m_outlets)
  {
    for(ossia::graph_edge* e : outl->targets)
    {
      e->clear();
    }
  }
}
}
