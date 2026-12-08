#include "artnet_endpoint.hpp"

#include <ossia/network/common/raw_listener.hpp>
#include <ossia/protocols/artnet/artnet_protocol.hpp>

#include <cmath>

namespace ossia::sync
{
struct artnet_endpoint::listener final : ossia::net::raw_message_listener
{
  artnet_endpoint& self;
  explicit listener(artnet_endpoint& s)
      : self{s}
  {
  }
  void on_raw_message(std::span<const uint8_t> bytes, int64_t host_ns) noexcept override
  {
    self.receive(bytes, host_ns);
  }
};

artnet_endpoint::artnet_endpoint(
    ossia::net::artnet_input_protocol* in, ossia::net::artnet_protocol* out,
    artnet_endpoint_options opts)
    : m_opts{opts}
    , m_in{in}
    , m_out{out}
{
  if(m_in && (opts.timecode_in || opts.trigger_in))
  {
    m_listener = std::make_shared<listener>(*this);
    m_in->listeners.add(m_listener);
  }
}

artnet_endpoint::artnet_endpoint(sink out, artnet_endpoint_options opts)
    : m_opts{opts}
    , m_sink{std::move(out)}
{
}

artnet_endpoint::~artnet_endpoint()
{
  if(m_in && m_listener)
    m_in->listeners.remove(m_listener.get());
}

void artnet_endpoint::receive(std::span<const uint8_t> p, int64_t host_ns) noexcept
{
  const auto op = artnet_opcode(p);
  if(!op)
    return;
  if(*op == artnet_op_timecode && m_opts.timecode_in)
  {
    if(auto t = decode_artnet_timecode(p))
    {
      const auto frame = to_frame_count(*t);
      source_sample s;
      s.valid = true;
      s.running = m_last_frame >= 0 && frame != m_last_frame;
      s.domain = time_domain::seconds;
      s.rate = t->rate;
      s.position = to_seconds(*t);
      s.host_ns = host_ns;
      if(s.running)
        s.speed = m_speed.update(s.position, host_ns);
      else
        m_speed.restart();
      m_last_frame = frame;
      publish(s);
    }
  }
  else if(*op == artnet_op_trigger && m_opts.trigger_in)
  {
    if(auto t = decode_artnet_trigger(p))
      if(auto m = trigger_message(*t))
        push_command({0x7F, *m});
  }
}

void artnet_endpoint::write(std::span<const uint8_t> packet) noexcept
{
  if(m_sink)
    m_sink(packet);
  else if(m_out)
    m_out->try_send_raw(packet);
}

void artnet_endpoint::write_frame(double seconds) noexcept
{
  const auto packet
      = encode_artnet_timecode(from_seconds(seconds, m_opts.rate), m_opts.stream_id);
  write(packet);
}

void artnet_endpoint::send(
    const tick_info&, const timeline_state& before, const timeline_state& after) noexcept
{
  if(!m_opts.timecode_out || !after.running)
    return;
  const double fps = exact_fps(m_opts.rate);
  const double from = before.seconds + m_opts.offset;
  const double to = after.seconds + m_opts.offset;
  auto k = int64_t(std::ceil(from * fps - 1e-9));
  for(;; k++)
  {
    const double at = double(k) / fps;
    if(at >= to)
      break;
    write_frame(at);
  }
}

void artnet_endpoint::transport(
    const tick_info&, transport_event, const timeline_state& at) noexcept
{
  if(m_opts.timecode_out)
    write_frame(at.seconds + m_opts.offset);
}

bool artnet_endpoint::send_command(const addressed_message& m) noexcept
{
  if(!m_opts.trigger_out)
    return false;
  std::array<uint8_t, artnet_trigger_size> p;
  if(!encode_artnet_trigger(m.msg, p, m_opts.oem))
    return false;
  write(p);
  return true;
}
}
