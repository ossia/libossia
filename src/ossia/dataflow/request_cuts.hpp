#pragma once
#include <ossia/detail/small_vector.hpp>
#include <ossia/editor/scenario/time_value.hpp>

#include <cstdint>

namespace ossia
{
//! Where a request is cut.
struct request_cut
{
  //! From its start
  time_value at{};
  //! In the buffer
  int64_t sample{};
};
//! A node has room for more requests than that in a buffer, see
//! graph_node::split_requests.
using request_cuts = ossia::static_vector<request_cut, 6>;

}
