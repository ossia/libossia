#pragma once
#include <ossia/detail/config.hpp>

#include <ossia/detail/triple_buffer.hpp>
#include <ossia/network/value/value.hpp>

#include <array>
#include <string_view>
#include <vector>

namespace ossia
{
struct graph_edge;
struct value_port;

/**
 * Tells another thread what each source of a value inlet brought last, and which
 * one gave the value the inlet has now.
 *
 * Made with the sources to follow. The execution thread fills it without
 * allocating; it costs nothing to the inlets that have none.
 */
struct OSSIA_EXPORT inlet_watch
{
  enum kind : uint8_t
  {
    cable,
    address,
    //! What is written directly in the inlet: by the scenes, or by a state
    direct
  };

  struct source
  {
    const graph_edge* edge{};
    //! What it brought last, when that owns no memory
    ossia::value value;
    //! else the start of a text, or the count of the elements in size
    std::array<char, 40> text{};
    uint32_t size{};
    kind what{};
    bool any{};

    void set(const ossia::value& v) noexcept;
    [[nodiscard]] std::string_view short_text() const noexcept;
  };

  struct state
  {
    std::vector<source> sources;
    //! In sources, or -1
    int32_t current{-1};
  };

  explicit inlet_watch(std::vector<source> sources);

  //! Execution thread
  void begin() noexcept;
  //! The values of the port from \p first on are of that source.
  void
  add(kind what, const graph_edge* edge, const value_port& port,
      std::size_t first) noexcept;
  void end() noexcept;

  //! The other one. False if nothing changed.
  bool read(state& s) noexcept { return m_shown.consume(s); }

private:
  state m_state, m_next;
  int64_t m_date{};
  bool m_changed{}, m_dated{};
  ossia::triple_buffer<state> m_shown;
};
}
