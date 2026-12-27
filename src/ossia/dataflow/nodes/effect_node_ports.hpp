#pragma once
#include <ossia/dataflow/exec_state_facade.hpp>
#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/nodes/effect_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/token_request.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>

namespace ossia::step_detail
{
template <typename In, typename Out, int Inlets>
class effect_node_ports : public effect_node
{
public:
  effect_node_ports()
  {
    for(auto& i : in)
      m_inlets.push_back(&i);
    m_outlets.push_back(&out);
  }

  std::array<In, Inlets> in;
  Out out;
};

constexpr int64_t never = std::numeric_limits<int64_t>::max();

struct window
{
  int64_t from{};
  int64_t to{};
  window(const token_request& tk, exec_state_facade st) noexcept
  {
    const auto [start, length] = st.timings(tk);
    from = std::clamp<int64_t>(start, 0, st.bufferSize());
    to = std::clamp<int64_t>(start + length, from, st.bufferSize());
  }
};

//! One channel goes to all.
inline const audio_channel*
source(const audio_port& p, std::size_t c, int64_t to) noexcept
{
  if(p.channels() == 1)
    c = 0;
  if(c >= p.channels() || std::ssize(p.channel(c)) < to)
    return nullptr;
  return &p.channel(c);
}

inline void make_channels(audio_port& p, std::size_t channels, int frames) noexcept
{
  p.set_channels(channels);
  for(auto& c : p)
    if(std::ssize(c) != frames)
      c.resize(frames);
}
}
