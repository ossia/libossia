#pragma once
#include <ossia/dataflow/audio_port.hpp>
#include <ossia/dataflow/dataflow_fwd.hpp>
#include <ossia/dataflow/geometry_port.hpp>
#include <ossia/dataflow/inlet_watch.hpp>
#include <ossia/dataflow/midi_merge.hpp>
#include <ossia/dataflow/midi_note_tracker.hpp>
#include <ossia/dataflow/midi_port.hpp>
#include <ossia/dataflow/texture_port.hpp>
#include <ossia/dataflow/value_port.hpp>
#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/pod_vector.hpp>
#include <ossia/network/common/path.hpp>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace ossia
{
struct OSSIA_EXPORT port
{
  enum scope_t : uint8_t
  {
    none = 1 << 0,
    local = 1 << 1,
    global = 1 << 2,
    both = local | global
  };

  scope_t scope{scope_t::both};

protected:
  port() = default;
  port(const port&) = delete;
  port(port&&) = delete;
  port& operator=(const port&) = delete;
  port& operator=(port&&) = delete;
};

struct value_inlet;
struct inlet_watch;
struct OSSIA_EXPORT inlet : public port
{
protected:
  inlet() noexcept = default;

  inlet(destination_t dest) noexcept
      : address{std::move(dest)}
  {
  }

  inlet(ossia::net::parameter_base& addr) noexcept
      : address{&addr}
  {
  }

  inlet(graph_edge& edge) noexcept { sources.push_back(&edge); }

public:
  virtual ~inlet();

  void connect(graph_edge* e) noexcept
  {
    auto it = ossia::find(sources, e);
    if(it == sources.end())
      sources.push_back(e);
  }

  void disconnect(graph_edge* e) noexcept { ossia::remove_erase(sources, e); }

  [[nodiscard]] virtual std::size_t which() const noexcept = 0;

  template <typename T>
  T* target() noexcept;
  template <typename T>
  const T* target() const noexcept;
  template <typename T>
  T& cast() noexcept;
  template <typename T>
  const T& cast() const noexcept;
  template <typename T>
  auto visit(const T& t);
  template <typename T>
  auto visit(const T& t) const;

  auto& cables() noexcept { return sources; }
  [[nodiscard]] auto& cables() const noexcept { return sources; }

  virtual void pre_process();
  virtual void post_process();

  enum source_flags : uint8_t
  {
    //! Read when no cable brings anything
    address_default = 0,
    //! Kept, but not read
    address_off = 1 << 0,
    //! Read along with the cables and what the scenes write: for values, only
    //! what the address receives, or its value when the node starts to run.
    address_mixed = 1 << 1,
    //! What a value inlet that is not of events needs for address_mixed. Not for
    //! the hot path: stays while the address is turned off and on.
    address_listened = 1 << 2,
    watched = 1 << 3
  };

  //! Changed with execution_state::set_address_use
  uint8_t flags{address_default};
  //! In mixed_buffer another node wrote to the address
  bool mixed_local{};
  //! Its cables that are off and stop the node, see graph_edge::set_enabled
  uint16_t stopping{};

  destination_t address;
  ossia::small_vector<graph_edge*, 2> sources;
  ossia::small_vector<value_inlet*, 2> child_inlets;

  //! See inlet_watch. With the flag, set by watch().
  std::shared_ptr<inlet_watch> watcher;
  //! The last buffer where the address was read with address_mixed
  int64_t mixed_buffer{-1};

  //! \p w gets the previous one, so that it is not freed here.
  void watch(std::shared_ptr<inlet_watch>& w) noexcept
  {
    std::swap(watcher, w);
    flags = watcher ? (flags | watched) : (flags & ~watched);
  }

  friend struct audio_inlet;
  friend struct value_inlet;
  friend struct midi_inlet;
};

struct OSSIA_EXPORT outlet : public port
{
protected:
  outlet() noexcept = default;
  outlet(destination_t dest) noexcept
      : address{std::move(dest)}
  {
  }

  outlet(ossia::net::parameter_base& addr) noexcept
      : address{&addr}
  {
  }

  outlet(graph_edge& edge) noexcept { targets.push_back(&edge); }

public:
  virtual ~outlet();

  void connect(graph_edge* e) noexcept
  {
    auto it = ossia::find(targets, e);
    if(it == targets.end())
      targets.push_back(e);
  }

  void disconnect(graph_edge* e) noexcept { ossia::remove_erase(targets, e); }

  void write(execution_state& e);

  [[nodiscard]] virtual std::size_t which() const noexcept = 0;

  template <typename T>
  T* target() noexcept;
  template <typename T>
  const T* target() const noexcept;
  template <typename T>
  T& cast() noexcept;
  template <typename T>
  const T& cast() const noexcept;
  template <typename T>
  auto visit(const T& t);
  template <typename T>
  auto visit(const T& t) const;

  virtual void pre_process();
  virtual void post_process();

  auto& cables() noexcept { return targets; }
  [[nodiscard]] auto& cables() const noexcept { return targets; }

  //! As for the inlets
  uint16_t stopping{};

  destination_t address;
  ossia::small_vector<graph_edge*, 2> targets;
  ossia::small_vector<value_inlet*, 2> child_inlets;

  //! The cable to the parent of the node, if it is only on while no other is:
  //! the graph always has it, for that not to be an edit.
  graph_edge* fallback{};
  //! Execution thread. Turns it on or off; does not allocate.
  void update_fallback() noexcept;

  friend struct audio_outlet;
  friend struct value_outlet;
  friend struct midi_outlet;
};

class audio_parameter;
namespace telemetry
{
struct meter_tap;
}

struct OSSIA_EXPORT audio_inlet : public ossia::inlet
{
  audio_inlet() noexcept = default;

  audio_inlet(destination_t dest) noexcept
      : inlet{std::move(dest)}
  {
  }

  audio_inlet(ossia::net::parameter_base& addr) noexcept
      : inlet{&addr}
  {
  }

  audio_inlet(graph_edge& edge) noexcept { sources.push_back(&edge); }

  ~audio_inlet();

  const ossia::audio_port& operator*() const noexcept { return data; }
  const ossia::audio_port* operator->() const noexcept { return &data; }
  ossia::audio_port& operator*() noexcept { return data; }
  ossia::audio_port* operator->() noexcept { return &data; }

  [[nodiscard]] std::size_t which() const noexcept final override
  {
    return audio_port::which;
  }

  ossia::audio_port data;

  //! Those of the buses it reads that a node which runs after it writes to, in
  //! a loop: they give it what that one wrote before. Set when the graph is
  //! sorted.
  ossia::small_vector<const ossia::audio_parameter*, 2> feedback_buses;
};

struct OSSIA_EXPORT midi_inlet : public ossia::inlet
{
  midi_inlet() noexcept = default;

  midi_inlet(destination_t dest) noexcept
      : inlet{std::move(dest)}
  {
  }

  midi_inlet(ossia::net::parameter_base& addr) noexcept
      : inlet{&addr}
  {
  }

  midi_inlet(graph_edge& edge) noexcept { sources.push_back(&edge); }

  ~midi_inlet();

  const ossia::midi_port& operator*() const noexcept { return data; }
  const ossia::midi_port* operator->() const noexcept { return &data; }
  ossia::midi_port& operator*() noexcept { return data; }
  ossia::midi_port* operator->() noexcept { return &data; }

  [[nodiscard]] std::size_t which() const noexcept final override
  {
    return midi_port::which;
  }

  //! The merge of the cables, as they are now: for an inlet that several feed.
  //! With \p address, the last source is the address: what it holds.
  midi_merge& begin_merge(const midi_note_tracker* address = nullptr);
  //! When a cable is connected: the room for the merge of that many.
  void prepare_merge(std::size_t cables);

  //! What \p edge brought and still holds is stopped here, unless another
  //! cable holds it.
  void release_source(const graph_edge& edge, const midi_note_tracker& held);

  //! \p edge is not there any more, or the address if it is null.
  void forget_source(const graph_edge* edge) noexcept;

  ossia::midi_port data;

  //! Only once several cables were connected
  std::unique_ptr<midi_merge> merge;
};

struct OSSIA_EXPORT value_inlet : public ossia::inlet
{
  value_inlet() noexcept = default;

  value_inlet(destination_t dest) noexcept
      : inlet{std::move(dest)}
  {
  }

  value_inlet(ossia::net::parameter_base& addr) noexcept
      : inlet{&addr}
  {
  }

  value_inlet(graph_edge& edge) noexcept { sources.push_back(&edge); }

  ~value_inlet();

  const ossia::value_port& operator*() const noexcept { return data; }
  const ossia::value_port* operator->() const noexcept { return &data; }
  ossia::value_port& operator*() noexcept { return data; }
  ossia::value_port* operator->() noexcept { return &data; }

  [[nodiscard]] std::size_t which() const noexcept final override
  {
    return value_port::which;
  }

  ossia::value_port data;
};

struct audio_outlet;
struct OSSIA_EXPORT audio_outlet : public ossia::outlet
{
  audio_outlet() noexcept { init(); }

  audio_outlet(destination_t dest) noexcept
      : outlet{std::move(dest)}
  {
    init();
  }

  audio_outlet(ossia::net::parameter_base& addr) noexcept
      : outlet{&addr}
  {
    init();
  }

  audio_outlet(graph_edge& edge) noexcept
  {
    targets.push_back(&edge);
    init();
  }

  ~audio_outlet();

  const ossia::audio_port& operator*() const noexcept { return data; }
  const ossia::audio_port* operator->() const noexcept { return &data; }
  ossia::audio_port& operator*() noexcept { return data; }
  ossia::audio_port* operator->() noexcept { return &data; }

  [[nodiscard]] std::size_t which() const noexcept final override
  {
    return audio_port::which;
  }

  void post_process() override;

  //! Before the node runs, in the tick `index` of the execution.
  void begin_tick(uint64_t index) noexcept
  {
    if(index - m_last_tick > 1)
      m_applied_channels = 0;
    m_last_tick = index;
  }

  //! Linear gain, and per-channel weights: channels past the end of pan
  //! have a weight of 1. A mono signal ignores pan. A change ramps over one
  //! buffer.
  double gain{1.};
  [[nodiscard]] const ossia::double_vector& pan() const noexcept { return m_pan; }
  //! Does not allocate: `weights` gets storage that is to be freed off the audio
  //! thread.
  void swap_pan(ossia::double_vector& weights) noexcept
  {
    if(!m_pan_changed)
      std::swap(m_applied_pan, m_pan);
    m_pan_changed = true;
    std::swap(m_pan, weights);
  }
  void set_pan(ossia::double_vector weights) noexcept { swap_pan(weights); }

  ossia::value_inlet gain_inlet;
  ossia::value_inlet pan_inlet;

  ossia::audio_port data;

  //! When set, post_process feeds it what the outlet carries after gain and
  //! pan. Swap it in and out from the audio thread only.
  std::shared_ptr<ossia::telemetry::meter_tap> meter;

private:
  void init() noexcept
  {
    this->child_inlets.resize(2);
    this->child_inlets[0] = &gain_inlet;
    this->child_inlets[1] = &pan_inlet;
    m_gain_messages.reserve(64);
  }

  struct gain_message
  {
    int64_t at{};
    uint32_t order{};
    float gain{};
  };
  // Those of the tick, by time.
  std::vector<gain_message> m_gain_messages;
  ossia::double_vector m_pan;
  // What post_process last applied, when the weights changed since.
  ossia::double_vector m_applied_pan;
  double m_applied_gain{1.};
  uint64_t m_last_tick{};
  // How many channels the outlet carried in the previous tick: there is a gain
  // to ramp from for those only.
  std::size_t m_applied_channels{};
  bool m_pan_changed{};

public:
  //! How a signal narrower than upmix_channels is widened, before gain and
  //! pan apply.
  enum class upmix_mode : uint8_t
  {
    none,
    repeat, //!< channel c takes input channel c modulo the input width
    pad,    //!< silent channels are added
  };
  upmix_mode upmix{upmix_mode::none};
  uint16_t upmix_channels{};

  //! Those of the buses it writes to that a node which runs before it reads, in
  //! a loop. Set when the graph is sorted.
  ossia::small_vector<const ossia::audio_parameter*, 2> feedback_buses;
};

#if BOOST_VERSION >= 107200
static_assert(noexcept(pan_weight{}));
static_assert(noexcept(value_inlet{}));
static_assert(noexcept(std::allocator<ossia::outlet>{}));
static_assert(noexcept(audio_outlet{}));
#endif

struct OSSIA_EXPORT midi_outlet : public ossia::outlet
{
  midi_outlet() noexcept = default;

  midi_outlet(destination_t dest) noexcept
      : outlet{std::move(dest)}
  {
  }

  midi_outlet(ossia::net::parameter_base& addr) noexcept
      : outlet{&addr}
  {
  }

  midi_outlet(graph_edge& edge) noexcept { targets.push_back(&edge); }
  ~midi_outlet();

  const ossia::midi_port& operator*() const noexcept { return data; }
  const ossia::midi_port* operator->() const noexcept { return &data; }
  ossia::midi_port& operator*() noexcept { return data; }
  ossia::midi_port* operator->() noexcept { return &data; }

  [[nodiscard]] std::size_t which() const noexcept final override
  {
    return midi_port::which;
  }

  void post_process() override;

  //! What the node holds at \p timestamp of the tick being written is to be
  //! stopped there, the node going on playing afterwards. Done once the node
  //! has run, in the outlet's own data: nodes are free to rewrite it on each
  //! run, so nothing can be put in it before.
  void release_held_notes_at(int64_t timestamp) noexcept
  {
    // Without room, what is held at the last one is stopped a bit later.
    if(m_release_at.size() < m_release_at.capacity())
      m_release_at.push_back(timestamp);
    else
      m_release_at.back() = std::max(m_release_at.back(), timestamp);
  }

  ossia::midi_port data;

  //! What the node has started through this outlet and not stopped yet
  ossia::midi_note_tracker held;

private:
  ossia::static_vector<int64_t, 16> m_release_at;
};

struct OSSIA_EXPORT value_outlet : public ossia::outlet
{
  value_outlet() noexcept = default;

  value_outlet(destination_t dest) noexcept
      : outlet{std::move(dest)}
  {
  }

  value_outlet(ossia::net::parameter_base& addr) noexcept
      : outlet{&addr}
  {
  }

  value_outlet(graph_edge& edge) noexcept { targets.push_back(&edge); }
  ~value_outlet();

  const ossia::value_port& operator*() const noexcept { return data; }
  const ossia::value_port* operator->() const noexcept { return &data; }
  ossia::value_port& operator*() noexcept { return data; }
  ossia::value_port* operator->() noexcept { return &data; }

  [[nodiscard]] std::size_t which() const noexcept final override
  {
    return value_port::which;
  }

  ossia::value_port data;
};

struct texture_port
{
  static const constexpr int which = 3;
};

struct OSSIA_EXPORT texture_inlet : public ossia::inlet
{
  texture_inlet() noexcept = default;

  texture_inlet(destination_t dest) noexcept
      : inlet{std::move(dest)}
  {
  }

  texture_inlet(ossia::net::parameter_base& addr) noexcept
      : inlet{&addr}
  {
  }

  texture_inlet(graph_edge& edge) noexcept { sources.push_back(&edge); }

  ~texture_inlet();

  [[nodiscard]] std::size_t which() const noexcept final override
  {
    return texture_port::which;
  }

  render_target_spec data;
};

struct OSSIA_EXPORT texture_outlet : public ossia::outlet
{
  texture_outlet() noexcept = default;

  texture_outlet(destination_t dest) noexcept
      : outlet{std::move(dest)}
  {
  }

  texture_outlet(ossia::net::parameter_base& addr) noexcept
      : outlet{&addr}
  {
  }

  texture_outlet(graph_edge& edge) noexcept { targets.push_back(&edge); }
  ~texture_outlet();

  [[nodiscard]] std::size_t which() const noexcept final override
  {
    return texture_port::which;
  }

  //! Among the outlets that have the address of the same window, from bottom to
  //! top
  int32_t stacking{};
};

struct OSSIA_EXPORT geometry_inlet : public ossia::inlet
{
  geometry_inlet() noexcept = default;

  geometry_inlet(destination_t dest) noexcept
      : inlet{std::move(dest)}
  {
  }

  geometry_inlet(ossia::net::parameter_base& addr) noexcept
      : inlet{&addr}
  {
  }

  geometry_inlet(graph_edge& edge) noexcept { sources.push_back(&edge); }

  ~geometry_inlet();

  [[nodiscard]] std::size_t which() const noexcept final override
  {
    return geometry_port::which;
  }

  geometry_port data;
};

struct OSSIA_EXPORT geometry_outlet : public ossia::outlet
{
  geometry_outlet() noexcept = default;

  geometry_outlet(destination_t dest) noexcept
      : outlet{std::move(dest)}
  {
  }

  geometry_outlet(ossia::net::parameter_base& addr) noexcept
      : outlet{&addr}
  {
  }

  geometry_outlet(graph_edge& edge) noexcept { targets.push_back(&edge); }
  ~geometry_outlet();

  [[nodiscard]] std::size_t which() const noexcept final override
  {
    return geometry_port::which;
  }

  geometry_port data;
};

template <typename T>
inline T* inlet::target() noexcept
{
  if constexpr(std::is_same_v<T, audio_port>)
  {
    if(which() == 0)
    {
      return &static_cast<audio_inlet*>(this)->data;
    }
    else
    {
      return (audio_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, midi_port>)
  {
    if(which() == 1)
    {
      return &static_cast<midi_inlet*>(this)->data;
    }
    else
    {
      return (midi_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, value_port>)
  {
    if(which() == 2)
    {
      return &static_cast<value_inlet*>(this)->data;
    }
    else
    {
      return (value_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, texture_inlet>)
  {
    if(which() == 3)
    {
      return static_cast<texture_inlet*>(this);
    }
    else
    {
      return (texture_inlet*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, geometry_port>)
  {
    if(which() == 4)
    {
      return &static_cast<geometry_inlet*>(this)->data;
    }
    else
    {
      return (geometry_port*)nullptr;
    }
  }
  else
  {
    static_assert(std::is_same_v<T, struct _>, "Invalid type requested");
  }
}

template <typename T>
inline T* outlet::target() noexcept
{
  if constexpr(std::is_same_v<T, audio_port>)
  {
    if(which() == 0)
    {
      return &static_cast<audio_outlet*>(this)->data;
    }
    else
    {
      return (audio_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, midi_port>)
  {
    if(which() == 1)
    {
      return &static_cast<midi_outlet*>(this)->data;
    }
    else
    {
      return (midi_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, value_port>)
  {
    if(which() == 2)
    {
      return &static_cast<value_outlet*>(this)->data;
    }
    else
    {
      return (value_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, texture_outlet>)
  {
    if(which() == 3)
    {
      return static_cast<texture_outlet*>(this);
    }
    else
    {
      return (texture_outlet*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, geometry_port>)
  {
    if(which() == 4)
    {
      return &static_cast<geometry_outlet*>(this)->data;
    }
    else
    {
      return (geometry_port*)nullptr;
    }
  }
  else
  {
    static_assert(std::is_same_v<T, struct _>, "Invalid type requested");
  }
}
template <typename T>
inline const T* inlet::target() const noexcept
{
  if constexpr(std::is_same_v<T, audio_port>)
  {
    if(which() == 0)
    {
      return &static_cast<const audio_inlet*>(this)->data;
    }
    else
    {
      return (const audio_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, midi_port>)
  {
    if(which() == 1)
    {
      return &static_cast<const midi_inlet*>(this)->data;
    }
    else
    {
      return (const midi_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, value_port>)
  {
    if(which() == 2)
    {
      return &static_cast<const value_inlet*>(this)->data;
    }
    else
    {
      return (const value_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, texture_inlet>)
  {
    if(which() == 3)
    {
      return static_cast<const texture_inlet*>(this);
    }
    else
    {
      return (const texture_inlet*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, geometry_port>)
  {
    if(which() == 4)
    {
      return &static_cast<const geometry_inlet*>(this)->data;
    }
    else
    {
      return (const geometry_port*)nullptr;
    }
  }
  else
  {
    static_assert(std::is_same_v<T, struct _>, "Invalid type requested");
  }
}

template <typename T>
inline const T* outlet::target() const noexcept
{
  if constexpr(std::is_same_v<T, audio_port>)
  {
    if(which() == 0)
    {
      return &static_cast<const audio_outlet*>(this)->data;
    }
    else
    {
      return (const audio_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, midi_port>)
  {
    if(which() == 1)
    {
      return &static_cast<const midi_outlet*>(this)->data;
    }
    else
    {
      return (const midi_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, value_port>)
  {
    if(which() == 2)
    {
      return &static_cast<const value_outlet*>(this)->data;
    }
    else
    {
      return (const value_port*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, texture_outlet>)
  {
    if(which() == 3)
    {
      return static_cast<const texture_outlet*>(this);
    }
    else
    {
      return (const texture_outlet*)nullptr;
    }
  }
  else if constexpr(std::is_same_v<T, geometry_port>)
  {
    if(which() == 4)
    {
      return &static_cast<const geometry_outlet*>(this)->data;
    }
    else
    {
      return (const geometry_port*)nullptr;
    }
  }
  else
  {
    static_assert(std::is_same_v<T, struct _>, "Invalid type requested");
  }
}

template <typename T>
inline T& inlet::cast() noexcept
{
  if constexpr(std::is_same_v<T, audio_port>)
  {
    return static_cast<audio_inlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, midi_port>)
  {
    return static_cast<midi_inlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, value_port>)
  {
    return static_cast<value_inlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, texture_inlet>)
  {
    return static_cast<texture_inlet&>(*this);
  }
  else if constexpr(std::is_same_v<T, geometry_port>)
  {
    return static_cast<geometry_inlet*>(this)->data;
  }
  else
  {
    static_assert(std::is_same_v<T, struct _>, "Invalid type requested");
  }
}

template <typename T>
inline T& outlet::cast() noexcept
{
  if constexpr(std::is_same_v<T, audio_port>)
  {
    return static_cast<audio_outlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, midi_port>)
  {
    return static_cast<midi_outlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, value_port>)
  {
    return static_cast<value_outlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, texture_outlet>)
  {
    return static_cast<texture_outlet&>(*this);
  }
  else if constexpr(std::is_same_v<T, geometry_port>)
  {
    return static_cast<geometry_outlet*>(this)->data;
  }
  else
  {
    static_assert(std::is_same_v<T, struct _>, "Invalid type requested");
  }
}
template <typename T>
inline const T& inlet::cast() const noexcept
{
  if constexpr(std::is_same_v<T, audio_port>)
  {
    return static_cast<const audio_inlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, midi_port>)
  {
    return static_cast<const midi_inlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, value_port>)
  {
    return static_cast<const value_inlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, texture_inlet>)
  {
    return static_cast<const texture_inlet&>(*this);
  }
  else if constexpr(std::is_same_v<T, geometry_port>)
  {
    return static_cast<const geometry_inlet*>(this)->data;
  }
  else
  {
    static_assert(std::is_same_v<T, struct _>, "Invalid type requested");
  }
}

template <typename T>
inline const T& outlet::cast() const noexcept
{
  if constexpr(std::is_same_v<T, audio_port>)
  {
    return static_cast<const audio_outlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, midi_port>)
  {
    return static_cast<const midi_outlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, value_port>)
  {
    return static_cast<const value_outlet*>(this)->data;
  }
  else if constexpr(std::is_same_v<T, texture_outlet>)
  {
    return static_cast<const texture_outlet&>(*this);
  }
  else if constexpr(std::is_same_v<T, geometry_port>)
  {
    return static_cast<const geometry_outlet*>(this)->data;
  }
  else
  {
    static_assert(std::is_same_v<T, struct _>, "Invalid type requested");
  }
}

template <typename T>
inline auto inlet::visit(const T& t)
{
  switch(which())
  {
    case 0:
      return t(static_cast<audio_inlet*>(this)->data);
    case 1:
      return t(static_cast<midi_inlet*>(this)->data);
    case 2:
      return t(static_cast<value_inlet*>(this)->data);
    // case 3: return t(static_cast<texture_inlet&>(*this));
    // case 4: return t(static_cast<geometry_inlet*>(this)->data);
  }

  if constexpr(std::is_invocable_v<T>)
    return t();
}

template <typename T>
inline auto outlet::visit(const T& t)
{
  switch(which())
  {
    case 0:
      return t(static_cast<audio_outlet*>(this)->data);
    case 1:
      return t(static_cast<midi_outlet*>(this)->data);
    case 2:
      return t(static_cast<value_outlet*>(this)->data);
    // case 3: return t(static_cast<texture_outlet&>(*this));
    // case 4: return t(static_cast<geometry_outlet*>(this)->data);
  }

  if constexpr(std::is_invocable_v<T>)
    return t();
}
template <typename T>
inline auto inlet::visit(const T& t) const
{
  switch(which())
  {
    case 0:
      return t(static_cast<const audio_inlet*>(this)->data);
    case 1:
      return t(static_cast<const midi_inlet*>(this)->data);
    case 2:
      return t(static_cast<const value_inlet*>(this)->data);
    // case 3: return t(static_cast<const texture_inlet&>(*this));
    case 4:
      return t(static_cast<const geometry_inlet*>(this)->data);
  }

  if constexpr(std::is_invocable_v<T>)
    return t();
}
template <typename T>
inline auto outlet::visit(const T& t) const
{
  switch(which())
  {
    case 0:
      return t(static_cast<const audio_outlet*>(this)->data);
    case 1:
      return t(static_cast<const midi_outlet*>(this)->data);
    case 2:
      return t(static_cast<const value_outlet*>(this)->data);
    // case 3: return t(static_cast<const texture_outlet&>(*this));
    case 4:
      return t(static_cast<const geometry_outlet*>(this)->data);
  }

  if constexpr(std::is_invocable_v<T>)
    return t();
}

}
