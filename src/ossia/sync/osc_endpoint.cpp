#include "osc_endpoint.hpp"

#include <ossia/network/base/device.hpp>
#include <ossia/network/base/node.hpp>
#include <ossia/network/base/parameter.hpp>
#include <ossia/network/base/protocol.hpp>
#include <ossia/network/value/value_conversion.hpp>

#include <cmath>
#include <string>

namespace ossia::sync
{
osc_endpoint::osc_endpoint(ossia::net::device_base& dev, osc_endpoint_options opts)
    : m_dev{&dev}
    , m_opts{std::move(opts)}
{
  while(m_opts.prefix.ends_with('/'))
    m_opts.prefix.pop_back();
  if(!m_opts.prefix.empty() && !m_opts.prefix.starts_with('/'))
    m_opts.prefix.insert(0, 1, '/');
  const auto& p = m_opts.prefix;
  m_position[0] = {p + "/position", 0.f};
  m_position[1] = {p + "/smpte", to_string(smpte_time{.rate = m_opts.rate})};
  m_position[2] = {p + "/playing", false};
  m_position[3] = {p + "/tempo", 0.f};
  if(m_opts.command_map)
  {
    m_play = m_opts.command_map->format(msg::play{}, m_opts.rate);
    m_stop = m_opts.command_map->format(msg::stop{}, m_opts.rate);
    m_locate = m_opts.command_map->format(
        msg::locate{smpte_time{.rate = m_opts.rate}}, m_opts.rate);
  }
  if(m_opts.receive)
  {
    dev.on_unhandled_message.connect<&osc_endpoint::on_unhandled>(*this);
    dev.on_message.connect<&osc_endpoint::on_message>(*this);
  }
}

osc_endpoint::~osc_endpoint()
{
  detach();
}

void osc_endpoint::detach() noexcept
{
  std::lock_guard lock{m_receive_mutex};
  auto dev = m_dev.exchange(nullptr);
  if(dev && m_opts.receive)
  {
    dev->on_unhandled_message.disconnect<&osc_endpoint::on_unhandled>(*this);
    dev->on_message.disconnect<&osc_endpoint::on_message>(*this);
  }
}

void osc_endpoint::on_unhandled(std::string address, const ossia::value& v)
{
  receive(address, v, host_now_ns());
}

void osc_endpoint::on_message(const ossia::net::parameter_base& p)
{
  receive(p.get_node().osc_address(), p.value(), host_now_ns());
}

void osc_endpoint::receive(
    std::string_view address, const ossia::value& v, int64_t host_ns) noexcept
{
  std::lock_guard lock{m_receive_mutex};
  if(m_opts.commands && m_opts.command_map)
  {
    try
    {
      if(auto m = m_opts.command_map->parse(address, v, m_opts.rate))
        push_command({0x7F, *m});
    }
    catch(...)
    {
    }
  }

  if(!m_opts.position || !address.starts_with(m_opts.prefix))
    return;
  const auto leaf = address.substr(m_opts.prefix.size());
  if(leaf == "/playing")
  {
    m_playing = ossia::convert<bool>(v);
    auto s = source();
    if(s.valid)
    {
      s.position += s.running ? double(host_ns - s.host_ns) * 1e-9 * s.speed : 0.;
      s.host_ns = host_ns;
      s.running = m_playing;
      publish(s);
    }
  }
  else if(leaf == "/position")
  {
    source_sample s;
    s.valid = true;
    s.running = m_playing;
    s.domain = time_domain::seconds;
    s.rate = m_opts.rate;
    s.position = ossia::convert<double>(v);
    s.host_ns = host_ns;
    if(m_playing)
      s.speed = m_speed.update(s.position, host_ns);
    else
      m_speed.restart();
    publish(s);
  }
}

namespace
{
//! The timecode as text, short enough for std::string to keep inline
ossia::value text(const smpte_time& t) noexcept
{
  char buf[32];
  return std::string(buf, to_chars(t, buf));
}
}

void osc_endpoint::push(const ossia::net::full_parameter_data& d) noexcept
try
{
  if(auto dev = m_dev.load(std::memory_order_acquire))
    dev->get_protocol().push_raw(d);
}
catch(...)
{
}

void osc_endpoint::send_position(const timeline_state& at) noexcept
{
  const double seconds = at.seconds + m_opts.offset;
  m_position[0].set_value(float(seconds));
  m_position[1].set_value(text(from_seconds(seconds, m_opts.rate)));
  m_position[2].set_value(at.running);
  m_position[3].set_value(float(at.tempo));
  for(const auto& d : m_position)
    push(d);
}

void osc_endpoint::send_prepared(
    std::optional<ossia::net::full_parameter_data>& d, const smpte_time* t) noexcept
{
  if(!d)
    return;
  if(t && d->value().target<std::string>())
    d->set_value(text(*t));
  push(*d);
}

void osc_endpoint::send(
    const tick_info& tick, const timeline_state&, const timeline_state& after) noexcept
{
  if(!m_opts.send || !m_opts.position || m_opts.position_rate <= 0.)
    return;
  if(tick.host_ns < m_next_position_ns)
    return;
  const auto period = int64_t(1e9 / m_opts.position_rate);
  m_next_position_ns += period;
  if(m_next_position_ns <= tick.host_ns)
    m_next_position_ns = tick.host_ns + period;
  send_position(after);
}

void osc_endpoint::transport(
    const tick_info& tick, transport_event ev, const timeline_state& at) noexcept
{
  if(!m_opts.send)
    return;
  if(m_opts.position)
  {
    m_next_position_ns = tick.host_ns + int64_t(1e9 / m_opts.position_rate);
    send_position(at);
  }
  if(!m_opts.commands)
    return;
  switch(ev)
  {
    case transport_event::started:
      send_prepared(m_play, nullptr);
      break;
    case transport_event::stopped:
      send_prepared(m_stop, nullptr);
      break;
    case transport_event::located: {
      const auto t = from_seconds(at.seconds + m_opts.offset, m_opts.rate);
      send_prepared(m_locate, &t);
      break;
    }
  }
}

bool osc_endpoint::send_command(const addressed_message& m) noexcept
try
{
  if(!m_opts.send || !m_opts.commands || !m_opts.command_map)
    return false;
  auto d = m_opts.command_map->format(m.msg, m_opts.rate);
  if(!d)
    return false;
  push(*d);
  return true;
}
catch(...)
{
  return false;
}
}
