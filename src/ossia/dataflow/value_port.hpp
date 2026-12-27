#pragma once
#include <ossia/dataflow/timed_value.hpp>
#include <ossia/dataflow/typed_value.hpp>
#include <ossia/dataflow/value_vector.hpp>
#include <ossia/editor/scenario/time_value.hpp>
#include <ossia/network/common/complex_type.hpp>
#include <ossia/network/domain/domain_base.hpp>

#include <array>
#include <memory>
#include <optional>
#include <vector>

namespace ossia
{
enum data_mix_method : int8_t
{
  mix_append,
  mix_replace,
  mix_merge
};

/**
 * Copies of values that own memory (text, lists, maps), made ahead of time.
 *
 * A port is lent one instead of copying the value when it is written, and gives
 * it back when it is cleared: neither allocates nor frees. A copy that the node
 * moved out of the port is made again the next time.
 */
struct OSSIA_EXPORT value_loans
{
  //! In one buffer, for each value. Beyond, the value is copied.
  static constexpr int copies_per_value = 2;

  //! \p v has to outlive this.
  void add(const ossia::value& v);

  //! Moves a copy of \p v in \p to.
  bool lend(const ossia::value& v, ossia::value& to) noexcept;

  //! False if \p v is not one of ours.
  bool take_back(ossia::value& v) noexcept;

  void take_back(value_vector<ossia::timed_value>& data) noexcept;

  //! The memory that a value owns: null for numbers, short strings...
  [[nodiscard]] static const void* memory(const ossia::value& v) noexcept;

private:
  struct loan
  {
    const ossia::value* source{};
    //! Of the copy, while it is lent
    const void* lent{};
    ossia::value copy;
  };
  std::vector<loan> m_loans;
};

struct OSSIA_EXPORT value_port
{
  static const constexpr int which = 2;
  //! Use this function to write from a node to an output port
  void write_value(const ossia::value& v, int64_t timestamp);

  void write_value(ossia::value&& v, int64_t timestamp);

  //! From outside of the graph, before the node runs: what the node has not read
  //! from an earlier buffer is dropped, and the address of the port is not read
  //! in this buffer.
  void write_direct(const ossia::value& v, int64_t timestamp, int64_t buffer);
  [[nodiscard]] bool written_directly(int64_t buffer) const noexcept
  {
    return m_direct_buffer == buffer;
  }
  //! Counts write_direct, whoever calls it.
  [[nodiscard]] uint16_t direct_writes() const noexcept { return m_direct_writes; }
  //! What was just written at this sample comes from a scene, which chose when:
  //! it is not quantized again.
  void set_exact(int64_t timestamp) noexcept;
  [[nodiscard]] bool is_exact(int64_t timestamp) const noexcept;
  //! In the order of their timestamps; those at the same one do not move.
  void sort_by_time() noexcept;

  void add_local_value(const ossia::typed_value& other);

  void add_port_values(const ossia::value_port& other);

  void add_global_values(
      const ossia::net::parameter_base& param, const value_vector<ossia::value>& vec);

  void add_global_value(const ossia::net::parameter_base& other, ossia::value v);

  void set_data(const value_vector<ossia::timed_value>& vec);

  void clear();

  //! For write_direct. The previous ones are put in \p loans, so that they are
  //! not freed here.
  void swap_loans(std::shared_ptr<value_loans>& loans) noexcept;

  //! The values from \p first on were added after the others: puts the whole in
  //! order of date, those of the same date staying in the order they came.
  void merge_from(std::size_t first) noexcept;

  [[nodiscard]] const value_vector<ossia::timed_value>& get_data() const noexcept
  {
    return data;
  }
  value_vector<ossia::timed_value>& get_data() noexcept { return data; }

  ossia::domain domain;

  //! What the node declares its values are. Set when the node is built.
  ossia::complex_type type;

  //! The @[unit] of the port's address, and what the parameter at the other end
  //! speaks. Goes away with the address.
  ossia::unit_t address_unit;

  //! What values on this port are actually expressed in.
  //!
  //! A port that says what it is comes first. `type` is what its owner reads --
  //! a colour control that works in rgba, a slider in decibels -- and a value
  //! reaching it is converted into that. The address only says what is spoken at
  //! the far end, which is where a value is converted *from*; letting it decide
  //! here left the value in the remote unit while everything reading the port
  //! went on believing the declared one, so an argb colour arrived through a
  //! port that meant rgba and came out with its channels one place along. It
  //! answers for ports that declare nothing of their own, which is what it is
  //! for.
  [[nodiscard]] ossia::complex_type effective_type() const noexcept
  {
    if(type)
      return type;
    if(address_unit)
      return address_unit;
    return {};
  }

  //! Cheaper than building the effective type just to test it.
  [[nodiscard]] bool has_effective_type() const noexcept
  {
    return bool(address_unit) || bool(type);
  }

  //! Same, for the callers that only need the unit.
  [[nodiscard]] const ossia::unit_t* effective_unit() const noexcept
  {
    if(auto u = type.target<ossia::unit_t>(); u && bool(*u))
      return u;
    if(address_unit)
      return &address_unit;
    return type.target<ossia::unit_t>();
  }

  ossia::destination_index index;
  // std::optional<ossia::time_value> tween_date;

  bool is_event{};
  data_mix_method mix_method{};

private:
  value_vector<ossia::timed_value> data;
  std::shared_ptr<value_loans> m_loans;
  int64_t m_direct_buffer{-1};
  //! The last samples given to set_exact, until clear()
  std::array<int32_t, 4> m_exact{};
  uint8_t m_exact_count{};
  uint16_t m_direct_writes{};
};

struct value_delay_line
{
  std::vector<value_vector<ossia::typed_value>> data;
};

OSSIA_EXPORT
void process_control_value(
    ossia::value& v, const ossia::domain& source_domain,
    const ossia::domain& sink_domain) noexcept;
OSSIA_EXPORT
void process_control_value(
    ossia::value& v, const ossia::complex_type& source_type,
    const ossia::complex_type& sink_type) noexcept;
OSSIA_EXPORT
void process_control_value(
    ossia::value& v, const ossia::domain& source_domain,
    const ossia::domain& sink_domain, const ossia::complex_type& source_type,
    const ossia::complex_type& sink_type) noexcept;
}
