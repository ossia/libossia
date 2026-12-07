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
      if(!addr->callbacks_empty())
      {
        proto.observe_quietly(*addr, true);
      }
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
  std::vector<protocol_base*> protocols;
  {
    lock_guard guard(m_protocols_mutex);
    ++m_stopping;
    protocols.reserve(m_protocols.size());
    for(auto& proto : m_protocols)
      protocols.push_back(proto.get());
  }
  for(auto* proto : protocols)
    proto->stop();

  std::vector<std::unique_ptr<protocol_base>> retired;
  lock_guard guard(m_protocols_mutex);
  if(--m_stopping == 0)
    retired.swap(m_retired);
}

void multiplex_protocol::set_device(device_base& dev)
{
  m_device = &dev;
  lock_guard guard(m_protocols_mutex);
  for(auto& p : m_protocols_to_register)
  {
    p->set_device(*m_device);

    // Expose all the addresses with callbacks
    observe_rec(*p, m_device->get_root_node());

    m_protocols.push_back(std::move(p));
  }
  m_protocols_to_register.clear();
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

    lock_guard guard(m_protocols_mutex);
    if(m_device)
    {
      p->set_device(*m_device);

      // Expose all the addresses with callbacks
      observe_rec(*p, m_device->get_root_node());

      m_protocols.push_back(std::move(p));
    }
    else
    {
      m_protocols_to_register.push_back(std::move(p));
    }
  }
}

void multiplex_protocol::stop_expose_to(const protocol_base& p)
{
  std::vector<std::unique_ptr<protocol_base>> removed;
  auto take = [&](auto& protocols) {
    for(auto it = protocols.begin(); it != protocols.end();)
    {
      if(it->get() == &p)
      {
        removed.push_back(std::move(*it));
        it = protocols.erase(it);
      }
      else
      {
        ++it;
      }
    }
  };
  lock_guard guard(m_protocols_mutex);
  take(m_protocols_to_register);
  take(m_protocols);
  retire(removed);
}

void ossia::net::multiplex_protocol::clear()
{
  std::vector<std::unique_ptr<protocol_base>> removed;
  lock_guard guard(m_protocols_mutex);
  removed.swap(m_protocols);
  retire(removed);
}

void multiplex_protocol::retire(std::vector<std::unique_ptr<protocol_base>>& removed)
{
  if(m_stopping > 0)
    for(auto& p : removed)
      m_retired.push_back(std::move(p));
}
}
