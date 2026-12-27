#pragma once
#include <ossia/dataflow/audio_port.hpp>
#include <ossia/dataflow/geometry_port.hpp>
#include <ossia/dataflow/graph/graph_interface.hpp>
#include <ossia/dataflow/graph_edge.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/midi_port.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/math/safe_math.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>
namespace ossia::nodes
{
class forward_node;

/**
 * The textures that go through a node, drawn together with an opacity: what
 * looks for them finds this instead. Made and freed by the interface.
 */
struct graphics_opacity
{
  virtual ~graphics_opacity() = default;
  //! Execution thread, in each tick in which the node runs. In [0; 1], at the
  //! date where the tick ends.
  virtual void run(
      const forward_node& node, const token_request& t, exec_state_facade e,
      float opacity) noexcept = 0;

  //! Those drawn above this one that fade against it: both together are then a
  //! mix, of the same opacity throughout. Execution thread, between two buffers:
  //! those it had are left in the argument.
  using above_t = std::array<std::shared_ptr<graphics_opacity>, 2>;
  virtual void swap_above(above_t& above) noexcept { }
};

/**
 * Textures and geometries are made outside of the execution graph, whose cables
 * only say what goes where. When one of these outlets of a forwarding node has
 * an address, this is told of it, on the execution thread, once per tick.
 */
struct graphics_forward
{
  virtual ~graphics_forward() = default;
  virtual void
  forward(const ossia::graph_node& node, const ossia::outlet& out) noexcept = 0;

  //! Off the execution thread. Null when nothing can be drawn. `mixes`: it can
  //! have others above it, see graphics_opacity::swap_above.
  [[nodiscard]] virtual std::shared_ptr<graphics_opacity> make_opacity(bool mixes)
  {
    return {};
  }
};

//! All the outlets of a node that hands textures and geometries over
inline void
forward_addresses(const ossia::graph_node& node, graphics_forward& graphics) noexcept
{
  for(const auto* out : node.root_outputs())
    if((out->which() == ossia::texture_port::which
        || out->which() == ossia::geometry_port::which)
       && out->address)
      graphics.forward(node, *out);
}

/**
 * The ports of a forward_node for what is not audio: it only gets them when
 * something first goes through. They are made outside of the execution thread,
 * several at once as every node up to the root may need its own: see next.
 */
struct forward_ports
{
  forward_ports()
  {
    static constexpr int max_ports = 8;
    inlets.reserve(max_ports);
    outlets.reserve(max_ports);
  }

  static std::unique_ptr<forward_ports> make(int count)
  {
    std::unique_ptr<forward_ports> ret;
    for(int i = 0; i < count; i++)
    {
      auto p = std::make_unique<forward_ports>();
      p->next = std::move(ret);
      ret = std::move(p);
    }
    return ret;
  }

  ossia::midi_inlet midi_in;
  ossia::texture_inlet texture_in;
  ossia::geometry_inlet geometry_in;

  ossia::midi_outlet midi_out;
  ossia::texture_outlet texture_out;
  ossia::geometry_outlet geometry_out;

  //! Outlives the node
  graphics_forward* graphics{};

  //! Spare ones, for the parents
  std::unique_ptr<forward_ports> next;

  //! Room for the lists of ports of the node, then those it had before
  ossia::inlets inlets;
  ossia::outlets outlets;
};

/**
 * @brief Hands over what reaches its inlets, unchanged.
 *
 * What the processes of an interval, the intervals of a scenario, or the
 * children of a host send to their parent goes through one of these.
 *
 * Audio is summed. MIDI is merged by date. Textures and geometries stay where
 * they are: forwarded_inlet() leads to the nodes that make them, in the order
 * of the cables, from bottom to top.
 *
 * Only the audio goes to the parent by a cable made for it. For the others
 * the ports and the cable are made the first time that something is connected
 * here, see connect_forward().
 */
class forward_node : public ossia::nonowning_graph_node
{
public:
  forward_node()
  {
    m_inlets.push_back(&audio_in);
    m_outlets.push_back(&audio_out);
  }

  [[nodiscard]] std::string label() const noexcept override { return "forward_node"; }

  void begin_execution() noexcept override
  {
    m_forwarded = false;
    if(more)
    {
      [[unlikely]];
      forward_more();
    }
  }

  void run(const token_request& t, exec_state_facade) noexcept override
  {
    // The whole buffer goes through with the first of its tokens: a further
    // one would undo what was done to the output since, as a fade.
    if(requested_tokens.size() > 1 && std::exchange(m_forwarded, true)) [[unlikely]]
      return;

    // OPTIMIZEME : we copy the ins & outs of the token more
    // than necessary
    // Gain and pan are applied by audio_outlet::post_process, after run().
    *audio_out = *audio_in;
  }

  [[nodiscard]] const ossia::inlet*
  forwarded_inlet(const ossia::outlet& out) const noexcept override
  {
    return inlet_of(out.which());
  }

  //! The inlet and the outlet of a kind (audio_port::which...), null when the
  //! node has none.
  [[nodiscard]] const ossia::inlet* inlet_of(std::size_t which) const noexcept
  {
    if(which == ossia::audio_port::which)
      return &audio_in;
    return more ? inlet_of(*more, which) : nullptr;
  }
  [[nodiscard]] ossia::inlet* inlet_of(std::size_t which) noexcept
  {
    return const_cast<ossia::inlet*>(std::as_const(*this).inlet_of(which));
  }
  [[nodiscard]] ossia::outlet* outlet_of(std::size_t which) noexcept
  {
    if(which == ossia::audio_port::which)
      return &audio_out;
    return more ? outlet_of(*more, which) : nullptr;
  }

  [[nodiscard]] static ossia::inlet*
  inlet_of(forward_ports& p, std::size_t which) noexcept
  {
    switch(which)
    {
      case ossia::midi_port::which:
        return &p.midi_in;
      case ossia::texture_port::which:
        return &p.texture_in;
      case ossia::geometry_port::which:
        return &p.geometry_in;
      default:
        return nullptr;
    }
  }
  [[nodiscard]] static ossia::outlet*
  outlet_of(forward_ports& p, std::size_t which) noexcept
  {
    switch(which)
    {
      case ossia::midi_port::which:
        return &p.midi_out;
      case ossia::texture_port::which:
        return &p.texture_out;
      case ossia::geometry_port::which:
        return &p.geometry_out;
      default:
        return nullptr;
    }
  }

  //! Whether a kind has ports only once it is used
  [[nodiscard]] static constexpr bool is_lazy(std::size_t which) noexcept
  {
    return which == ossia::midi_port::which || which == ossia::texture_port::which
           || which == ossia::geometry_port::which;
  }

  //! Execution thread. Gives the node its ports out of \p stock. False if it
  //! has none and there is nothing left there: none are made here.
  [[nodiscard]] bool add_ports(std::unique_ptr<forward_ports>& stock) noexcept
  {
    if(more)
      return true;
    if(!stock)
      return false;

    more = std::move(stock);
    stock = std::move(more->next);

    auto& ins = more->inlets;
    ins.assign(m_inlets.begin(), m_inlets.end());
    ins.push_back(&more->midi_in);
    ins.push_back(&more->texture_in);
    ins.push_back(&more->geometry_in);
    std::swap(ins, m_inlets);

    auto& outs = more->outlets;
    outs.assign(m_outlets.begin(), m_outlets.end());
    outs.push_back(&more->midi_out);
    outs.push_back(&more->texture_out);
    outs.push_back(&more->geometry_out);
    std::swap(outs, m_outlets);
    return true;
  }

  //! Execution thread. These ports in particular, instead of those the node
  //! may have already, which are given back: their cables move to the new ones.
  //! Those that are off are only known by \p graph.
  [[nodiscard]] std::unique_ptr<forward_ports>
  set_ports(std::unique_ptr<forward_ports> ports, const graph_interface* graph = nullptr)
  {
    auto old = std::move(more);
    if(old)
    {
      ossia::remove_erase_if(m_inlets, [&](const ossia::inlet* i) {
        return i == &old->midi_in || i == &old->texture_in || i == &old->geometry_in;
      });
      ossia::remove_erase_if(m_outlets, [&](const ossia::outlet* o) {
        return o == &old->midi_out || o == &old->texture_out || o == &old->geometry_out;
      });
    }
    if(!add_ports(ports))
    {
      more = std::move(old);
      return {};
    }
    if(old)
    {
      ossia::small_vector<graph_edge*, 8> off;
      if(graph)
        off = graph->edges_off(*this);
      for(auto which :
          {ossia::midi_port::which, ossia::texture_port::which,
           ossia::geometry_port::which})
      {
        auto from = inlet_of(*old, which);
        auto to = inlet_of(*more, which);
        std::swap(from->sources, to->sources);
        std::swap(from->stopping, to->stopping);
        for(auto e : to->sources)
          e->in = to;

        auto out_from = outlet_of(*old, which);
        auto out_to = outlet_of(*more, which);
        std::swap(out_from->targets, out_to->targets);
        std::swap(out_from->stopping, out_to->stopping);
        std::swap(out_from->fallback, out_to->fallback);
        for(auto e : out_to->targets)
          e->out = out_to;

        for(auto e : off)
        {
          if(e->in == from)
            e->in = to;
          if(e->out == out_from)
            e->out = out_to;
        }
      }
      std::swap(old->midi_in.merge, more->midi_in.merge);
      std::swap(old->midi_in.data.messages, more->midi_in.data.messages);
      std::swap(old->midi_out.held, more->midi_out.held);
      more->next = std::move(old->next);
    }
    return old;
  }

  ossia::audio_inlet audio_in;
  ossia::audio_outlet audio_out;

  //! Null for a node that only audio goes through
  std::unique_ptr<forward_ports> more;

  //! Execution thread. Where MIDI, textures and geometries go from here.
  //! @{
  std::weak_ptr<forward_node> parent;
  //! Among what the parent receives, from bottom to top
  int32_t parent_order{};
  //! Kinds that stay here, as bits (1 << midi_port::which...). For the audio,
  //! whoever makes its cable looks at it.
  uint8_t stays{};
  //! @}

private:
  void forward_more() noexcept
  {
    auto& p = *more;
    if(auto& in = p.midi_in->messages; !in.empty())
    {
      p.midi_out->messages.insert(p.midi_out->messages.end(), in.begin(), in.end());
      in.clear();
    }

    if(p.graphics)
    {
      if(p.texture_out.address)
        p.graphics->forward(*this, p.texture_out);
      if(p.geometry_out.address)
        p.graphics->forward(*this, p.geometry_out);
    }
  }

  bool m_forwarded{};
};

//! Execution thread. The cable from \p out to the inlet of its kind of
//! \p parent, then from there to the parent of the latter, and so on.
//! Does nothing for what is connected already but give it its order.
//!
//! The nodes which have no port of this kind yet take them from \p stock. What
//! is left of it waits in the node where the way up ends, for when that one
//! gets a parent. False if there was not enough of it: the way up then stops
//! below the node that has no ports.
//! \p alone: only while no other cable of \p out is on, see outlet::fallback.
inline bool connect_forward(
    graph_interface& g, const node_ptr& node, ossia::outlet& out,
    const std::shared_ptr<forward_node>& parent, int32_t order,
    std::unique_ptr<forward_ports>& stock, bool alone = false)
{
  if(!parent)
    return true;
  const auto which = out.which();
  const bool lazy = forward_node::is_lazy(which);
  if(lazy && !parent->add_ports(stock))
    return false;
  auto in = parent->inlet_of(which);
  if(!in)
    return true;

  auto it = ossia::find_if(
      out.targets, [&](const graph_edge* e) { return e->in_node == parent; });
  if(out.fallback && out.fallback->in_node == parent)
  {
    out.fallback->set_order(order);
  }
  else if(it != out.targets.end())
  {
    (*it)->set_order(order);
    if(alone)
    {
      out.fallback = *it;
      out.update_fallback();
    }
  }
  else
  {
    auto edge = g.allocate_edge(immediate_glutton_connection{}, &out, in, node, parent);
    edge->order = order;
    if(alone)
      out.fallback = edge.get();
    g.connect(edge);
    out.update_fallback();
  }

  if(!lazy)
    return true;

  if(auto next = parent->parent.lock(); next && !(parent->stays & (1 << which)))
    return connect_forward(
        g, parent, *parent->outlet_of(which), next, parent->parent_order, stock);
  if(!parent->more->next)
    parent->more->next = std::move(stock);
  return true;
}

inline void connect_forward(
    graph_interface& g, const node_ptr& node, ossia::audio_outlet& out,
    const std::shared_ptr<forward_node>& parent)
{
  std::unique_ptr<forward_ports> none;
  connect_forward(g, node, out, parent, 0, none);
}

inline void disconnect_forward(
    graph_interface& g, ossia::outlet& out, const forward_node& parent)
{
  if(out.fallback && out.fallback->in_node.get() == &parent)
  {
    g.disconnect(out.fallback);
    return;
  }
  auto it = ossia::find_if(
      out.targets, [&](const graph_edge* e) { return e->in_node.get() == &parent; });
  if(it != out.targets.end())
    g.disconnect(*it);
}

//! Execution thread. What waits in \p node for its parents goes first, then
//! \p stock.
inline bool connect_forward_kinds(
    graph_interface& g, const std::shared_ptr<forward_node>& node,
    const std::shared_ptr<forward_node>& parent, uint8_t kinds,
    std::unique_ptr<forward_ports>& stock)
{
  auto waiting = std::move(node->more->next);
  bool ok = true;
  for(std::size_t which :
      {ossia::midi_port::which, ossia::texture_port::which, ossia::geometry_port::which})
  {
    if(!(kinds & (1 << which)) || node->inlet_of(which)->sources.empty())
      continue;
    auto& ports = waiting ? waiting : stock;
    auto connect = [&](std::unique_ptr<forward_ports>& p) {
      return connect_forward(
          g, node, *node->outlet_of(which), parent, node->parent_order, p);
    };
    if(!connect(ports))
      ok &= connect(stock);
  }
  if(waiting)
    node->more->next = std::move(waiting);
  return ok;
}

//! Execution thread. What reaches \p node goes to \p parent, whose ports, and
//! those of its parents, come from \p stock when they have none. False if
//! some were missing: see connect_forward.
inline bool set_forward_parent(
    graph_interface& g, const std::shared_ptr<forward_node>& node,
    const std::shared_ptr<forward_node>& parent, int32_t order,
    std::unique_ptr<forward_ports>& stock)
{
  static constexpr std::size_t kinds[]{
      ossia::midi_port::which, ossia::texture_port::which, ossia::geometry_port::which};

  if(node->more)
    if(auto old = node->parent.lock(); old && old != parent)
      for(auto which : kinds)
        disconnect_forward(g, *node->outlet_of(which), *old);

  node->parent = parent;
  node->parent_order = order;
  if(!node->more || !parent)
    return true;
  return connect_forward_kinds(g, node, parent, uint8_t(~node->stays), stock);
}

//! With what waits in \p node only
inline bool set_forward_parent(
    graph_interface& g, const std::shared_ptr<forward_node>& node,
    const std::shared_ptr<forward_node>& parent, int32_t order)
{
  std::unique_ptr<forward_ports> none;
  return set_forward_parent(g, node, parent, order, none);
}

//! Execution thread. Whether what reaches \p node goes to its parent. \p stock
//! and the result: as for set_forward_parent.
inline bool set_forwards(
    graph_interface& g, const std::shared_ptr<forward_node>& node, std::size_t which,
    bool forwards, std::unique_ptr<forward_ports>& stock, bool alone = false)
{
  const uint8_t bit = 1 << which;
  node->stays = forwards ? (node->stays & ~bit) : (node->stays | bit);
  auto parent = node->parent.lock();
  if(parent && which == ossia::audio_port::which)
  {
    if(!forwards)
      disconnect_forward(g, node->audio_out, *parent);
    else
      return connect_forward(g, node, node->audio_out, parent, 0, stock, alone);
  }
  if(!parent || !node->more)
    return true;
  if(forwards)
    return connect_forward_kinds(g, node, parent, bit, stock);
  disconnect_forward(g, *node->outlet_of(which), *parent);
  return true;
}

/**
 * @brief Any number of inlets, each one handed over to the outlet of the same
 * index, which is of the same kind.
 */
class port_forward_node final : public ossia::graph_node
{
public:
  [[nodiscard]] std::string label() const noexcept override { return "Ports"; }

  void add(ossia::inlet* in, ossia::outlet* out)
  {
    m_inlets.push_back(in);
    m_outlets.push_back(out);
  }

  void begin_execution() noexcept override
  {
    // While it is bypassed, or fades, only when it is asked to run
    m_waits = bypass_state().engaged;
    if(!m_waits)
      forward();
  }

  void run(const token_request&, exec_state_facade) noexcept override
  {
    if(m_waits)
    {
      [[unlikely]];
      m_waits = false;
      forward();
    }
  }

  void run_pass_through(
      const token_request&, bypass_route, exec_state_facade) noexcept override
  {
    if(graphics)
      forward_addresses(*this, *graphics);
  }

  void forward() noexcept
  {
    for(std::size_t i = 0, n = std::min(m_inlets.size(), m_outlets.size()); i < n; i++)
    {
      auto& in = *m_inlets[i];
      auto& out = *m_outlets[i];
      switch(in.which())
      {
        case ossia::audio_port::which: {
          using std::swap;
          swap(in.cast<ossia::audio_port>().get(), out.cast<ossia::audio_port>().get());
          break;
        }
        case ossia::midi_port::which: {
          auto& from = in.cast<ossia::midi_port>().messages;
          auto& to = out.cast<ossia::midi_port>().messages;
          to.insert(to.end(), from.begin(), from.end());
          break;
        }
        case ossia::value_port::which:
          forward_values(in, out.cast<ossia::value_port>());
          break;
        case ossia::texture_port::which:
        case ossia::geometry_port::which:
          if(graphics && out.address)
            graphics->forward(*this, out);
          break;
      }
    }
  }

  [[nodiscard]] const ossia::inlet*
  forwarded_inlet(const ossia::outlet& out) const noexcept override
  {
    for(std::size_t i = 0, n = std::min(m_inlets.size(), m_outlets.size()); i < n; i++)
      if(m_outlets[i] == &out)
        return m_inlets[i];
    return nullptr;
  }

  //! Outlives the node
  graphics_forward* graphics{};

private:
  bool m_waits{};

  // What the values mean goes through with them: the next inlet converts them
  // as if the cable came straight from where they were made.
  static void forward_values(ossia::inlet& in, ossia::value_port& to) noexcept
  {
    if(!in.sources.empty() && in.sources[0]->out)
    {
      if(auto src = in.sources[0]->out->target<ossia::value_port>())
      {
        if(to.domain != src->domain)
          to.domain = src->domain;
        if(to.type != src->type)
          to.type = src->type;
        if(to.address_unit != src->address_unit)
          to.address_unit = src->address_unit;
      }
    }

    auto& from = in.cast<ossia::value_port>().get_data();
    auto& data = to.get_data();
    data.reserve(data.size() + from.size());
    for(auto& v : from)
      data.push_back(std::move(v));
    from.clear();
  }
};

class interval final : public forward_node
{
public:
  interval() { m_next_fades.reserve(split_requests); }

  [[nodiscard]] std::string label() const noexcept override { return "Interval"; }

  //! A gain ramp on what the interval plays: g0 until its date `from`, then
  //! towards g1 over the `to - from` it plays next, held after. Once begun
  //! it follows what is played, not the dates: a loop or a seek of the
  //! interval does not move it.
  struct fade_t
  {
    int64_t from{};
    int64_t length{1};
    double g0{1.};
    double g1{1.};
    //! How much of the ramp was played: negative before it.
    int64_t pos{};
    //! The ramp that this one cut, played up to there, and where in it.
    int64_t cut_length{1};
    double cut_g0{1.};
    double cut_g1{1.};
    int64_t cut_pos{};
    bool active{};
    bool begun{};
    bool cuts{};
  };
  //!
  //! A run may end and another start inside a buffer, and the tokens of the
  //! first are yet to run: a ramp applies to the tokens requested after it.
  void set_fade(time_value from, time_value to, double g0, double g1) noexcept
  {
    replace_fade(
        {.from = from.impl,
         .length = std::max<int64_t>(to.impl - from.impl, 1),
         .g0 = g0,
         .g1 = g1,
         .active = true});
  }
  //! Fades out over `length` once `more` is played from now on, in this run or
  //! the next ones. Up to there `cut`, a ramp in progress, goes on; `at` is where
  //! it is then.
  void fade_out_after(int64_t more, int64_t length, const fade_t& cut, int64_t at) noexcept
  {
    replace_fade(
        {.length = std::max<int64_t>(length, 1),
         .g0 = gain_at_pos(cut, double(at)),
         .g1 = 0.,
         .pos = -more,
         .cut_length = cut.length,
         .cut_g0 = cut.g0,
         .cut_g1 = cut.g1,
         .cut_pos = at,
         .active = true,
         .begun = true,
         .cuts = true});
  }
  void clear_fade() noexcept
  {
    if(!m_hold_fade && fade().active)
      replace_fade({});
  }
  //! While held, start() does not end the ramp: the run it starts carries on
  //! from the one before.
  void hold_fade(bool b) noexcept { m_hold_fade = b; }
  [[nodiscard]] bool fading() const noexcept { return fade().active; }

  //! The ramp of the current run.
  [[nodiscard]] const fade_t& fade() const noexcept
  {
    return m_next_fades.empty() ? m_fade : m_next_fades.back().fade;
  }

  //! The same once what is requested so far in this buffer has run.
  [[nodiscard]] fade_t played_fade() const noexcept
  {
    auto f = fade();
    if(f.active)
      for(std::size_t i = m_next_fades.empty() ? 0 : m_next_fades.back().token;
          i < requested_tokens.size(); i++)
        advance_fade(f, requested_tokens[i]);
    return f;
  }

  [[nodiscard]] bool fade_goes_on() const noexcept
  {
    if(!fade().active)
      return false;
    const auto f = played_fade();
    return !f.begun || f.pos < f.length;
  }

  //! A run ends at `date` with the ramp not begun: it begins as far into the
  //! run that carries on.
  void fade_run_ended(time_value date) noexcept
  {
    fade_t f = played_fade();
    if(f.active && !f.begun && f.from >= date.impl)
    {
      f.from -= date.impl;
      replace_fade(f);
    }
  }

  //! The gain once the interval has played `more` from where it is.
  [[nodiscard]] double fade_gain(int64_t more = 0) const noexcept
  {
    const auto f = played_fade();
    if(!f.active)
      return 1.;
    if(!f.begun)
      return f.g0;
    return gain_at_pos(f, double(f.pos + more));
  }

  //! The same at a date of a run whose ramp may be yet to begin.
  [[nodiscard]] double fade_gain_at(time_value date, int64_t more) const noexcept
  {
    const auto f = played_fade();
    if(f.active && !f.begun)
      return gain_at_pos(f, double(std::abs(date.impl - f.from)));
    return fade_gain(more);
  }

  //! The gains at both ends of a buffer of the interval, which is then
  //! counted as played.
  std::pair<double, double> fade_span(const token_request& t) noexcept
  {
    apply_next_fades();
    std::pair<double, double> res{1., 1.};
    if(m_fade.active)
    {
      const auto [p0, p1] = advance_fade(m_fade, t);
      res = {gain_at_pos(m_fade, p0), gain_at_pos(m_fade, p1)};
    }
    next_token();
    return res;
  }

  //! The gain of a clip over its window: `length` is negative when the window
  //! does not end. In the dates given to play_envelope().
  struct envelope_t
  {
    int64_t length{-1};
    int64_t fade_in{};
    int64_t fade_out{};
    //! See clip_settings
    int64_t fade_in_done{};
    int64_t fade_out_left{};
    double fade_in_power{1.};
    double fade_out_power{1.};
    double gain{1.};
    //! It ends before the buffer does: another one is there at the date of the image.
    bool ended{};

    [[nodiscard]] bool flat() const noexcept
    {
      return fade_in <= 0 && (fade_out <= 0 || length < 0);
    }
    [[nodiscard]] static double bent(double ratio, double power) noexcept
    {
      ratio = std::clamp(ratio, 0., 1.);
      return power == 1. || ratio >= 1. ? ratio : std::pow(ratio, power);
    }
    [[nodiscard]] double at(double date) const noexcept
    {
      double g = gain;
      if(fade_in > 0)
        g *= bent(
            (double(fade_in_done) + date) / double(fade_in_done + fade_in),
            fade_in_power);
      if(fade_out > 0 && length >= 0)
        g *= bent(
            (double(length + fade_out_left) - date) / double(fade_out + fade_out_left),
            fade_out_power);
      return g;
    }
    //! What the fades alone make of it, from 0 to 1.
    [[nodiscard]] double level(double date) const noexcept
    {
      auto fades = *this;
      fades.gain = 1.;
      return fades.at(date);
    }
  };
  //! For the content of a clip, before it plays: other intervals only have a
  //! null pointer to look at.
  void enable_envelope()
  {
    m_envelope = std::make_unique<envelope_state>();
    m_envelope->spans.reserve(64);
  }
  struct envelope_span
  {
    int request{};
    int64_t from{}, to{};
    envelope_t shape;
  };
  //! For a content that loops many times in a buffer, see clip::passes_in().
  //! Off the audio thread, before it plays.
  void reserve_envelope(std::size_t passes) { m_envelope->spans.reserve(passes); }
  //! Between two buffers: the room it had is left in the argument.
  void swap_envelope_room(std::vector<envelope_span>& room) noexcept
  {
    if(!m_envelope || room.capacity() <= m_envelope->spans.capacity())
      return;
    room.assign(m_envelope->spans.begin(), m_envelope->spans.end());
    std::swap(room, m_envelope->spans);
  }
  void set_envelope(const envelope_t& e) noexcept { m_envelope->shape = e; }
  [[nodiscard]] const envelope_t& envelope() const noexcept { return m_envelope->shape; }

  //! Between two buffers. The textures follow the envelope and the ramps through
  //! it; without one they are handed over as they are. The one it had is left in
  //! the argument.
  void swap_opacity(std::shared_ptr<graphics_opacity>& o) noexcept
  {
    std::swap(m_opacity, o);
    m_draws = m_opacity && m_envelope;
  }
  //! What draws the textures in this buffer, null when they are handed over.
  [[nodiscard]] const graphics_opacity* opacity() const noexcept
  {
    return m_draws ? m_opacity.get() : nullptr;
  }

  //! The next request covers these dates of the envelope: the interval can
  //! loop or be offset in the window.
  void play_envelope(int64_t from, int64_t to)
  {
    auto& e = *m_envelope;
    if(requested_tokens.empty())
    {
      e.spans.clear();
      e.run_index = 0;
      e.next_span = 0;
    }
    e.spans.push_back({int(requested_tokens.size()), from, to, e.shape});
  }

  void run(const token_request& t, exec_state_facade f) noexcept override
  {
    forward_node::run(t, f);
    if(m_envelope)
      apply_envelope(t, f);
    apply_next_fades();
    const double faded = m_fade.active ? apply_fade(t, f) : 1.;
    if(m_opacity) [[unlikely]]
      apply_opacity(t, f, faded);
    next_token();
    if(clock_in)
    {
      {
        ossia::value_port& vp = *clock_in->tempo;
        if(auto& data = vp.get_data(); !data.empty())
        {
          const float t = ossia::convert<float>(data.back().value);
          if(ossia::safe_isfinite(t))
            tempo = t;
        }
      }
      {
        ossia::value_port& vp = *clock_in->speed;
        if(auto& data = vp.get_data(); !data.empty())
        {
          const float s = ossia::convert<float>(data.back().value);
          if(ossia::safe_isfinite(s) && s > no_speed && s < -no_speed)
            speed_override = s;
        }
      }
      {
        ossia::value_port& vp = *clock_in->position;
        if(auto& data = vp.get_data(); !data.empty())
        {
          float seek_ms = ossia::convert<float>(data.back().value);
          seek = ossia::flicks_per_millisecond<double> * seek_ms;
        }
      }
    }
  }

  //! Drive the interval's clock. Made with its tempo curve.
  struct clock_inlets
  {
    clock_inlets() { position->is_event = true; }
    ossia::value_inlet tempo;
    ossia::value_inlet speed;
    ossia::value_inlet position;
  };
  std::unique_ptr<clock_inlets> clock_in;

  void add_clock_inlets()
  {
    if(clock_in)
      return;
    clock_in = std::make_unique<clock_inlets>();
    m_inlets.push_back(&clock_in->tempo);
    m_inlets.push_back(&clock_in->speed);
    m_inlets.push_back(&clock_in->position);
  }

  static const constexpr float no_tempo = -1000.f;
  static const constexpr float no_speed = -1000.f;
  float tempo{no_tempo};

private:
  fade_t m_fade;
  std::shared_ptr<graphics_opacity> m_opacity;

  struct envelope_state
  {
    envelope_t shape;
    std::vector<envelope_span> spans;
    int run_index{};
    //! The first span that the requests run so far did not reach.
    std::size_t next_span{};
  };
  std::unique_ptr<envelope_state> m_envelope;

  //! An image is of one date, which is where the buffer ends. `faded`: the gain of
  //! the ramp there.
  void apply_opacity(const token_request& t, exec_state_facade f, double faded) noexcept
  {
    double shown = faded;
    if(m_envelope)
    {
      const auto& spans = m_envelope->spans;
      if(m_envelope->run_index != std::ssize(requested_tokens) || spans.empty())
        return;
      const auto& last = spans.back();
      // One level for the sound and the picture. A message for the gain is applied
      // after this node runs: the picture gets it in the next buffer.
      shown *= last.shape.ended ? 0.
                                : last.shape.at(double(last.to)) * audio_out.gain;
    }
    else if(m_draws = faded < 1.; !m_draws)
    {
      return;
    }
    m_opacity->run(*this, t, f, float(std::clamp(shown, 0., 1.)));
  }

  //! On the part of the output that is the token's.
  void apply_envelope(const token_request& t, exec_state_facade f) noexcept
  {
    const int index = m_envelope->run_index++;
    const auto& spans = m_envelope->spans;
    auto& next = m_envelope->next_span;
    while(next < spans.size() && spans[next].request < index)
      next++;
    if(next == spans.size() || spans[next].request != index)
      return;

    const double ratio = f.modelToSamples();
    const int64_t start = t.physical_start(ratio);
    const int64_t count = t.physical_write_duration(ratio);
    if(count <= 0)
      return;
    for(; next < spans.size() && spans[next].request == index; next++)
    {
      const auto& span = spans[next];
      const auto& shape = span.shape;
      if(shape.flat() && shape.gain == 1.)
        continue;
      const double by_sample = double(span.to - span.from) / double(count);
      for(auto& chan : audio_out->get())
      {
        const int64_t end = std::min<int64_t>(start + count, int64_t(chan.size()));
        if(shape.flat())
          for(int64_t i = start; i < end; i++)
            chan[i] *= shape.gain;
        else
          for(int64_t i = start; i < end; i++)
            chan[i] *= shape.at(double(span.from) + by_sample * double(i - start));
      }
    }
  }

  struct next_fade
  {
    fade_t fade;
    uint32_t token{};
  };
  //! The ramps of the runs started in this buffer, each with the first token
  //! it applies to.
  std::vector<next_fade> m_next_fades;
  //! The next token to run, counted while there are such ramps
  uint32_t m_token{};

  bool m_hold_fade{};
  //! Whether m_opacity draws in this buffer
  bool m_draws{};

  void replace_fade(const fade_t& f) noexcept
  {
    const auto at = uint32_t(requested_tokens.size());
    // Left by a buffer that did not run
    if(at == 0 || (!m_next_fades.empty() && m_next_fades.back().token > at))
      m_next_fades.clear();
    if(at == 0)
      m_fade = f;
    else if(!m_next_fades.empty() && m_next_fades.back().token == at)
      m_next_fades.back().fade = f;
    else
    {
      if(m_next_fades.empty())
        m_token = 0;
      // Without room, the last run gives its ramp up.
      if(m_next_fades.size() < m_next_fades.capacity())
        m_next_fades.push_back({f, at});
      else
        m_next_fades.back() = {f, at};
    }
  }

  void apply_next_fades() noexcept
  {
    while(!m_next_fades.empty() && m_next_fades.front().token <= m_token) [[unlikely]]
    {
      m_fade = m_next_fades.front().fade;
      m_next_fades.erase(m_next_fades.begin());
    }
  }

  void next_token() noexcept
  {
    if(m_next_fades.empty()) [[likely]]
      return;
    // Those set after the last token are for the next buffer.
    if(++m_token >= requested_tokens.size())
    {
      m_fade = m_next_fades.back().fade;
      m_next_fades.clear();
    }
  }

  [[nodiscard]] static double gain_at_pos(const fade_t& f, double pos) noexcept
  {
    if(pos <= 0. && f.cuts)
      return ramp(
          f.cut_g0, f.cut_g1, double(f.cut_pos) + pos, double(f.cut_length));
    return ramp(f.g0, f.g1, pos, double(f.length));
  }

  [[nodiscard]] static double
  ramp(double g0, double g1, double pos, double length) noexcept
  {
    if(pos <= 0.)
      return g0;
    if(pos >= length)
      return g1;
    return g0 + (g1 - g0) * pos / length;
  }

  //! Where in the ramp a buffer of the interval starts and ends; the buffer
  //! is then counted as played.
  static std::pair<double, double>
  advance_fade(fade_t& f, const token_request& t) noexcept
  {
    const int64_t d0 = t.prev_date.impl;
    const int64_t d1 = t.date.impl;
    if(!f.begun)
    {
      if((d0 <= f.from && f.from < d1)
         || (d1 < f.from && f.from <= d0))
      {
        f.begun = true;
        f.pos = -std::abs(d0 - f.from);
      }
      else
      {
        // Another run of the interval, or a buffer before the ramp.
        const double p = (d0 >= f.from + f.length) ? double(f.length) : 0.;
        return {p, p};
      }
    }
    const int64_t p0 = f.pos;
    f.pos += d1 >= d0 ? d1 - d0 : d0 - d1;
    return {double(p0), double(f.pos)};
  }

  //! The gain at the end of the token.
  double apply_fade(const token_request& t, exec_state_facade f) noexcept
  {
    const double ratio = f.modelToSamples();
    const int64_t start = t.physical_start(ratio);
    const int64_t n = t.physical_write_duration(ratio);
    const auto [p0, p1] = advance_fade(m_fade, t);
    const double last = gain_at_pos(m_fade, p1);
    if(n <= 0)
      return last;
    for(auto& chan : audio_out->get())
    {
      const int64_t end = std::min<int64_t>(start + n, int64_t(chan.size()));
      for(int64_t i = start; i < end; i++)
        chan[i] *= gain_at_pos(
            m_fade, p0 + (p1 - p0) * double(i - start) / double(n));
    }
    return last;
  }

public:

  //! Dimensionless rate multiplier written into clock_in->speed.
  //! Latched like tempo: the last value written stays in effect.
  //! Consumed by time_interval::speed_override() as a multiplier on top of
  //! m_speed, so a phase-locked follower can trim the rate without touching
  //! BPM semantics.
  float speed_override{no_speed};
  int64_t seek{std::numeric_limits<int64_t>::min()};
};
/**
 * @brief The level of the fades of a clip, for what plays in it.
 *
 * One value by buffer, from 0 to 1: the one at the end of what the clip plays of
 * it, as for its images.
 */
class fade_level_node final : public ossia::nonowning_graph_node
{
public:
  fade_level_node() { m_outlets.push_back(&level_out); }
  [[nodiscard]] std::string label() const noexcept override { return "Fade"; }

  void play(const token_request& t, double level) noexcept
  {
    m_level = float(level);
    request(t);
  }

  void begin_execution() noexcept override { m_runs = 0; }
  void run(const token_request& t, exec_state_facade f) noexcept override
  {
    if(++m_runs == requested_tokens.size())
      level_out->write_value(m_level, t.physical_start(f.modelToSamples()));
  }

  ossia::value_outlet level_out;

private:
  std::size_t m_runs{};
  float m_level{1.f};
};
class loop final : public forward_node
{
public:
  using forward_node::forward_node;
  [[nodiscard]] std::string label() const noexcept override { return "Loop"; }
};
class scenario final : public forward_node
{
public:
  using forward_node::forward_node;
  [[nodiscard]] std::string label() const noexcept override { return "Scenario"; }
};
}
