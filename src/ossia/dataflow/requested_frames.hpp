#pragma once
#include <ossia/dataflow/exec_state_facade.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/step_messages.hpp>
#include <ossia/dataflow/token_request.hpp>

#include <algorithm>
#include <cstdint>

namespace ossia
{
/**
 * The samples of a buffer that a node is asked for: those of its requests, which
 * can leave holes between them.
 */
class requested_frames
{
public:
  requested_frames(const graph_node& n, exec_state_facade st) noexcept
      : m_tokens{n.requested_tokens}
      , m_state{st}
      , m_size{std::max(0, st.bufferSize())}
  {
    for_each([this](int64_t begin, int64_t end) {
      if(m_first < 0)
        m_first = begin;
      m_whole |= begin == 0 && end == m_size;
    });
  }

  //! -1 if there are none.
  [[nodiscard]] int64_t first() const noexcept { return m_first; }
  [[nodiscard]] bool empty() const noexcept { return m_first < 0; }
  //! All of the buffer at once
  [[nodiscard]] bool whole() const noexcept { return m_whole; }

  struct place
  {
    int64_t sample{};
    bool inside{};
  };
  //! Not in one of them: the last sample before it, or else the first one.
  [[nodiscard]] place place_of(int64_t sample) const noexcept
  {
    place res{std::max<int64_t>(m_first, 0), false};
    bool before = false;
    for_each([&](int64_t begin, int64_t end) {
      if(sample >= begin && sample < end)
        res = {sample, true};
      else if(!res.inside && end <= sample && (!before || end - 1 > res.sample))
      {
        res.sample = end - 1;
        before = true;
      }
    });
    return res;
  }

  //! No note starts in the holes. What else is there moves out of them, so that
  //! nothing stays held.
  void keep_inside(value_vector<libremidi::ump>& messages) const noexcept
  {
    if(m_whole)
      return;
    auto out = messages.begin();
    for(auto it = messages.begin(); it != messages.end(); ++it)
    {
      const auto [sample, inside] = place_of(it->timestamp);
      if(!inside
         && step_detail::note_message{*it}.kind == step_detail::note_message::start)
        continue;
      if(out != it)
        *out = *it;
      out->timestamp = sample;
      ++out;
    }
    messages.erase(out, messages.end());
  }

private:
  template <typename F>
  void for_each(F&& f) const noexcept
  {
    for(const auto& tk : m_tokens)
    {
      const auto [start, length] = m_state.timings(tk);
      const int64_t begin = std::clamp<int64_t>(start, 0, m_size);
      const int64_t end = std::clamp<int64_t>(begin + length, begin, m_size);
      if(begin < end)
        f(begin, end);
    }
  }

  const token_request_vec& m_tokens;
  exec_state_facade m_state;
  int64_t m_size{};
  int64_t m_first{-1};
  bool m_whole{};
};
}
