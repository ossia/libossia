// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/detail/logger.hpp>
#include <ossia/network/generic/generic_device.hpp>
#include <ossia/network/generic/generic_parameter.hpp>
#include <ossia/network/local/local.hpp>

using lock_guard = std::lock_guard<ossia::audio_spin_mutex>;

namespace ossia::net
{
static void observe_rec(protocol_base& proto, ossia::net::node_base& n)
{
  for(auto& cld : n.children())
  {
    if(auto addr = cld->get_parameter())
    {
      std::lock_guard lck{addr->m_mutx};
      if(!addr->m_callbacks.empty())
        proto.observe_quietly(*addr, true);
    }
    observe_rec(proto, *cld);
  }
}

multiplex_protocol::multiplex_protocol()
    : protocol_base{}
{
}

multiplex_protocol::~multiplex_protocol()
{

}

bool multiplex_protocol::pull(ossia::net::parameter_base& address)
{
  return false;
}

bool multiplex_protocol::push(
    const ossia::net::parameter_base& address, const ossia::value& v)
{
  bool b = true;
  lock_guard guard(m_protocols_mutex);
  for(auto& proto : m_protocols)
    b &= proto->push(address, v);

  return b;
}

bool multiplex_protocol::push_raw(const full_parameter_data& dat)
{
  bool b = true;
  lock_guard guard(m_protocols_mutex);
  for(auto& proto : m_protocols)
    b &= proto->push_raw(dat);

  return b;
}

bool multiplex_protocol::observe(ossia::net::parameter_base& address, bool enable)
{
  bool b = true;
  lock_guard guard(m_protocols_mutex);
  for(auto& proto : m_protocols)
    b &= proto->observe_quietly(address, enable);

  return b;
}

bool multiplex_protocol::update(ossia::net::node_base& node)
{
  return false;
}

bool multiplex_protocol::echo_incoming_message(
    const message_origin_identifier& id, const parameter_base& param, const value& v)
{
  bool b = true;
  lock_guard guard(m_protocols_mutex);
  for(auto& proto : m_protocols)
    b &= proto->echo_incoming_message(id, param, v);
  return b;
}

// A protocol that stops, or goes, waits for what its network thread is doing:
// a message being applied, which may come back here to be forwarded to the
// other protocols. It is stopped and destroyed outside the lock of the
// protocols, or the two threads would wait for each other.
void multiplex_protocol::stop()
{
  protocol_list stopping;
  uint64_t clears{};
  {
    std::lock_guard lifecycle{m_lifecycle_mutex};
    {
      lock_guard guard(m_protocols_mutex);
      stopping.swap(m_protocols);
    }
    if(stopping.empty())
      return;
    m_stopping++;
    clears = m_clears;
  }

  for(auto& proto : stopping)
    proto->stop();

  // Back where they were, stopped and still exposed until removed, unless
  // they were removed meanwhile
  protocol_list removed;
  {
    std::lock_guard lifecycle{m_lifecycle_mutex};
    if(m_clears != clears)
    {
      removed.swap(stopping);
    }
    else
    {
      for(auto it = stopping.begin(); it != stopping.end();)
      {
        auto r = ossia::find(m_removed_while_stopping, it->get());
        if(r != m_removed_while_stopping.end())
        {
          m_removed_while_stopping.erase(r);
          removed.push_back(std::move(*it));
          it = stopping.erase(it);
        }
        else
        {
          ++it;
        }
      }
      protocol_list added;
      {
        lock_guard guard(m_protocols_mutex);
        added.swap(m_protocols);
      }
      append(m_protocols, stopping);
      append(m_protocols, added);
    }
    if(--m_stopping == 0)
      m_removed_while_stopping.clear();
    retire(removed);
  }
  // Destroyed here, outside the locks
}

// Grows the list outside the lock: only the moves happen under it
void multiplex_protocol::append(protocol_list& list, protocol_list& added)
{
  std::size_t size{};
  {
    lock_guard guard(m_protocols_mutex);
    if(list.capacity() >= list.size() + added.size())
    {
      for(auto& p : added)
        list.push_back(std::move(p));
      added.clear();
      return;
    }
    size = list.size();
  }

  protocol_list grown;
  grown.reserve(std::max(2 * size, size + added.size()));
  {
    lock_guard guard(m_protocols_mutex);
    for(auto& p : list)
      grown.push_back(std::move(p));
    for(auto& p : added)
      grown.push_back(std::move(p));
    list.swap(grown);
  }
  added.clear();
}

void multiplex_protocol::set_device(device_base& dev)
{
  protocol_list pending;
  {
    std::lock_guard lifecycle{m_lifecycle_mutex};
    m_device = &dev;
    {
      lock_guard guard(m_protocols_mutex);
      pending.swap(m_protocols_to_register);
    }
    if(pending.empty())
      return;
    m_exposing++;
  }
  const exposing_scope exposing{*this};
  std::vector<protocol_base*> exposed;
  exposed.reserve(pending.size());
  std::size_t set = 0;
  try
  {
    for(; set < pending.size(); set++)
    {
      pending[set]->set_device(dev);
      exposed.push_back(pending[set].get());
    }
  }
  catch(...)
  {
    protocol_list unset;
    for(std::size_t i = set; i < pending.size(); i++)
      unset.push_back(std::move(pending[i]));
    pending.resize(set);
    {
      std::lock_guard lifecycle{m_lifecycle_mutex};
      append(m_protocols, pending);
      append(m_protocols_to_register, unset);
    }
    for(auto* p : exposed)
      observe_rec(*p, dev.get_root_node());
    throw;
  }
  {
    std::lock_guard lifecycle{m_lifecycle_mutex};
    append(m_protocols, pending);
  }
  for(auto* p : exposed)
    observe_rec(*p, dev.get_root_node());
}

void multiplex_protocol::end_exposing()
{
  protocol_list retired;
  {
    std::lock_guard lifecycle{m_lifecycle_mutex};
    if(--m_exposing == 0)
      retired.swap(m_retired);
  }
}

void multiplex_protocol::retire(protocol_list& removed)
{
  if(m_exposing > 0)
  {
    for(auto& p : removed)
      if(p)
        m_retired.push_back(std::move(p));
    removed.clear();
  }
}

void multiplex_protocol::expose_to(std::unique_ptr<protocol_base> p)
{
  if(p)
  {
    if(!p->test_flag(SupportsMultiplex))
    {
      auto& proto = *p;
#if defined(__cpp_rtti)
      ossia::logger().error(
          "Cannot multiplex a protocol of type: {}", typeid(proto).name());
#endif
      return;
    }

    protocol_list added;
    device_base* dev{};
    {
      std::lock_guard lifecycle{m_lifecycle_mutex};
      dev = m_device;
      if(!dev)
      {
        added.push_back(std::move(p));
        append(m_protocols_to_register, added);
        return;
      }
      m_exposing++;
    }
    const exposing_scope exposing{*this};

    auto& exposed = *p;
    exposed.set_device(*dev);

    added.push_back(std::move(p));
    {
      std::lock_guard lifecycle{m_lifecycle_mutex};
      append(m_protocols, added);
    }

    observe_rec(exposed, dev->get_root_node());
  }
}

void multiplex_protocol::stop_expose_to(const protocol_base& p)
{
  std::unique_ptr<protocol_base> removed[2];
  {
    std::lock_guard lifecycle{m_lifecycle_mutex};
    {
      lock_guard guard(m_protocols_mutex);
      int i = 0;
      for(auto* list : {&m_protocols_to_register, &m_protocols})
      {
        auto it
            = ossia::find_if(*list, [&](const auto& ptr) { return ptr.get() == &p; });
        if(it != list->end())
        {
          removed[i] = std::move(*it);
          list->erase(it);
        }
        i++;
      }
    }
    // Being stopped: removed once stopped
    if(!removed[0] && !removed[1] && m_stopping > 0)
      m_removed_while_stopping.push_back(&p);
    if(m_exposing > 0)
      for(auto& r : removed)
        if(r)
          m_retired.push_back(std::move(r));
  }
  // Destroyed here, outside the locks
}

void ossia::net::multiplex_protocol::clear()
{
  protocol_list removed;
  {
    std::lock_guard lifecycle{m_lifecycle_mutex};
    {
      lock_guard guard(m_protocols_mutex);
      removed.swap(m_protocols);
    }
    m_clears++;
    retire(removed);
  }
  // Destroyed here, outside the locks
}
}
