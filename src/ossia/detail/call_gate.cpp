#include <ossia/detail/call_gate.hpp>

#include <thread>

namespace ossia
{
namespace
{
thread_local call_gate::scope* t_innermost{};
}

call_gate::scope::scope(call_gate& g) noexcept
{
  g.m_inside.fetch_add(1, std::memory_order_seq_cst);
  if(g.m_closed.load(std::memory_order_seq_cst))
  {
    g.m_inside.fetch_sub(1, std::memory_order_seq_cst);
    return;
  }
  m_gate = &g;
  m_outer = t_innermost;
  t_innermost = this;
}

call_gate::scope::~scope()
{
  if(!m_gate)
    return;
  t_innermost = m_outer;
  m_gate->m_inside.fetch_sub(1, std::memory_order_seq_cst);
}

int call_gate::inside_on_this_thread() const noexcept
{
  int n = 0;
  for(auto* s = t_innermost; s; s = s->m_outer)
    if(s->m_gate == this)
      n++;
  return n;
}

bool call_gate::wait(std::chrono::milliseconds timeout) const noexcept
{
  using clock = std::chrono::steady_clock;
  const int own = inside_on_this_thread();
  const auto start = clock::now();
  for(int spins = 0; m_inside.load(std::memory_order_seq_cst) > own; spins++)
  {
    if(timeout != std::chrono::milliseconds::max() && clock::now() - start > timeout)
      return false;
    if(spins < 64)
      std::this_thread::yield();
    else
      std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  return true;
}
}
