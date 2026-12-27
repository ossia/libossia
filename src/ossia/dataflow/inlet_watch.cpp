#include <ossia/dataflow/inlet_watch.hpp>
#include <ossia/dataflow/value_port.hpp>

#include <ossia/detail/algorithms.hpp>

#include <algorithm>

namespace ossia
{
void inlet_watch::source::set(const ossia::value& v) noexcept
{
  any = true;
  size = 0;
  value = ossia::value{};
  if(auto str = v.target<std::string>())
  {
    size = uint32_t(str->size());
    std::copy_n(str->data(), std::min(str->size(), text.size()), text.data());
    value = ossia::value{std::string{}};
  }
  else if(auto l = v.target<std::vector<ossia::value>>())
  {
    size = uint32_t(l->size());
    value = ossia::value{std::vector<ossia::value>{}};
  }
  else if(auto m = v.target<ossia::value_map_type>())
  {
    size = uint32_t(m->size());
    value = ossia::value{ossia::value_map_type{}};
  }
  else
  {
    value = v;
  }
}

std::string_view inlet_watch::source::short_text() const noexcept
{
  return {text.data(), std::min<std::size_t>(size, text.size())};
}

inlet_watch::inlet_watch(std::vector<source> sources)
    : m_state{std::move(sources), -1}
    , m_next{m_state}
    , m_shown{m_state}
{
}

void inlet_watch::begin() noexcept
{
  m_changed = m_dated = false;
}

void inlet_watch::add(
    kind what, const graph_edge* edge, const value_port& port,
    std::size_t first) noexcept
{
  const auto& data = port.get_data();
  if(first >= data.size())
    return;
  const auto it = ossia::find_if(m_state.sources, [&](const source& s) {
    return s.what == what && s.edge == edge;
  });
  const ossia::timed_value* last = &data[first];
  for(std::size_t i = first + 1; i < data.size(); i++)
    if(data[i].timestamp >= last->timestamp)
      last = &data[i];

  m_changed = true;
  if(it != m_state.sources.end())
    it->set(last->value);
  if(!m_dated || last->timestamp >= m_date)
  {
    m_dated = true;
    m_date = last->timestamp;
    m_state.current
        = it != m_state.sources.end() ? int32_t(it - m_state.sources.begin()) : -1;
  }
}

void inlet_watch::end() noexcept
{
  if(!m_changed)
    return;
  m_next.sources.assign(m_state.sources.begin(), m_state.sources.end());
  m_next.current = m_state.current;
  m_shown.produce(m_next);
}
}
