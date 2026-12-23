#pragma once
#include <ossia/sync/endpoint.hpp>

namespace ossia::sync
{
//! An endpoint whose clock its owner sets: a process that reads a clock.
class clock_endpoint final : public endpoint
{
public:
  void set(const source_sample& s) noexcept { publish(s); }
};
}
