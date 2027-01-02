#pragma once
#include <ossia/dataflow/dataflow_fwd.hpp>
#include <ossia/network/value/value.hpp>

#include <cstdint>
#include <memory>

namespace ossia
{
struct value_inlet;
struct execution_state;
namespace net
{
class parameter_base;
}

//! A control of a running process, written from the temporal pass: the value
//! is in the inlet before the node runs, at a sample of the current buffer.
struct OSSIA_EXPORT inlet_target
{
  std::shared_ptr<ossia::graph_node> node;
  ossia::value_inlet* inlet{};
  //! The address the control is published at, if any: it takes the value too,
  //! without telling its listeners.
  ossia::net::parameter_base* parameter{};

  //! Audio thread. Does not allocate if copying the value does not.
  //! A value the node did not read in an earlier buffer is dropped.
  //! Returns false if the node does not have the inlet anymore.
  //! \p exact: the sample was chosen, see value_port::set_exact.
  bool write(
      const ossia::value& v, int32_t sample, const execution_state& st,
      bool exact = false) const noexcept;
  //! The same without the address
  bool write_inlet(
      const ossia::value& v, int32_t sample, const execution_state& st,
      bool exact = false) const noexcept;
  [[nodiscard]] bool valid() const noexcept;
};

//! Something else of the running score that takes values in the temporal pass.
struct OSSIA_EXPORT direct_target
{
  virtual ~direct_target();
  //! Audio thread, at a sample of the current buffer
  virtual void write(const ossia::value& v, int32_t sample) noexcept = 0;
};
}
