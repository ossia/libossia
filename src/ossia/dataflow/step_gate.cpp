#include <ossia/dataflow/execution_state.hpp>
#include <ossia/dataflow/for_each_port.hpp>
#include <ossia/dataflow/graph/graph_utils.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/step_gate.hpp>
#include <ossia/dataflow/step_messages.hpp>

#include <algorithm>
#include <utility>

namespace ossia
{
static std::atomic<uint64_t> gate_executions{};

step_gate::step_gate()
    : m_waiting{known()}
{
  m_changes.reserve(max_changes);
}

step_gate::~step_gate() = default;

void step_gate::begin() noexcept
{
  m_before = on();
  m_level_before = level();
  m_changes.clear();
  m_execution = 1 + gate_executions.fetch_add(1, std::memory_order_relaxed);
  m_waiting.store(nullptr, std::memory_order_release);
}

void step_gate::set(int64_t sample, bool on, float level) noexcept
{
  if(!m_changes.empty() && m_changes.back().sample >= sample)
  {
    sample = m_changes.back().sample;
    m_changes.pop_back();
  }
  const auto same = [&] { return on == this->on() && (!on || level == this->level()); };
  if(same())
    return;
  if(m_changes.size() == max_changes)
    m_changes.pop_back();
  if(!same())
    m_changes.push_back({sample, on, on ? level : this->level()});
}

void step_gate::reset(bool on) noexcept
{
  m_changes.clear();
  m_before = on;
  m_level_before = 1.f;
}

step_gate* step_gate::unknown() noexcept
{
  for(auto g = this; g; g = g->parent)
    if(g->m_waiting.load(std::memory_order_acquire) != g->known())
      return g;
  return nullptr;
}

bool step_gate::open_at(int64_t sample) const noexcept
{
  for(auto g = this; g; g = g->parent)
    if(!g->on_at(sample))
      return false;
  return true;
}

bool step_gate::always_open() const noexcept
{
  for(auto g = this; g; g = g->parent)
    if(!g->m_before || !g->m_changes.empty())
      return false;
  return true;
}

void step_gate::finish(execution_state& e) noexcept
{
  // Nothing is added from here on: a node that ends now sees the gate known.
  const graph_node* n = m_waiting.exchange(known(), std::memory_order_acq_rel);
  if(n == known())
    return;

  const graph_node* first{};
  while(n)
  {
    const auto next = std::exchange(n->next_waiting, first);
    first = std::exchange(n, next);
  }
  while(first)
  {
    // It may have to wait for the gate above.
    const graph_node& waited = *std::exchange(first, first->next_waiting);
    if(auto g = waited.address_gate)
      g->write(waited, e);
  }
}

bool step_gate::wait(const graph_node& n) noexcept
{
  auto last = m_waiting.load(std::memory_order_acquire);
  if(last == known())
    return false;
  // Twice in the list, it would never end.
  if(std::exchange(n.waits_since, m_execution) == m_execution)
    return true;
  do
  {
    if(last == known())
      return false;
    n.next_waiting = last;
  } while(!m_waiting.compare_exchange_weak(
      last, &n, std::memory_order_acq_rel, std::memory_order_acquire));
  return true;
}

void step_gate::write(const graph_node& n, execution_state& e) noexcept
{
  while(auto g = unknown())
    if(g->wait(n))
      return;
  write_known(n, e);
}

void step_gate::write_known(const graph_node& n, execution_state& e) const noexcept
{
  const bool open = always_open();
  for_each_outlet(n, [&](outlet& out) {
    if(!graph_util::writes_to_address(out))
      return;
    if(!open)
    {
      if(auto v = out.target<value_port>())
      {
        auto& data = v->get_data();
        data.erase(
            std::remove_if(
                data.begin(), data.end(),
                [&](const timed_value& t) { return !open_at(t.timestamp); }),
            data.end());
        if(data.empty())
          return;
      }
      else if(auto m = out.target<midi_port>())
      {
        // The end of a note or of a pedal always goes through: it may have
        // started while the gate was open.
        auto& data = m->messages;
        data.erase(
            std::remove_if(
                data.begin(), data.end(),
                [&](const libremidi::ump& t) {
          return !open_at(t.timestamp) && !step_detail::note_message{t}.ends();
        }),
            data.end());
        if(data.empty())
          return;
      }
      else if(auto a = out.target<audio_port>())
      {
        bool any = false;
        for(auto& chan : *a)
          for(std::size_t i = 0; i < chan.size(); i++)
          {
            if(!open_at(int64_t(i)))
              chan[i] = 0.;
            else
              any = true;
          }
        if(!any)
          return;
      }
      else if(!open_at(0))
      {
        return;
      }
    }
    out.write(e);
  });
}

static thread_local step_gate* current_request_gate{};
std::atomic<int> request_gate::s_alive{};

request_gate::request_gate(step_gate& g) noexcept
    : m_previous{current_request_gate}
{
  if(m_previous != &g)
    g.parent = m_previous;
  current_request_gate = &g;
  s_alive.fetch_add(1, std::memory_order_relaxed);
}

request_gate::request_gate(resumed g) noexcept
    : m_previous{std::exchange(current_request_gate, g.gate)}
{
  s_alive.fetch_add(1, std::memory_order_relaxed);
}

request_gate::~request_gate()
{
  s_alive.fetch_sub(1, std::memory_order_relaxed);
  current_request_gate = m_previous;
}

step_gate* request_gate::current() noexcept
{
  return current_request_gate;
}
}
