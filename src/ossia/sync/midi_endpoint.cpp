#include "midi_endpoint.hpp"

#include <ossia/network/common/raw_listener.hpp>
#include <ossia/protocols/midi/midi_protocol.hpp>
#include <ossia/sync/sysex.hpp>

#include <cmath>

namespace ossia::sync
{
struct midi_endpoint::listener final : ossia::net::raw_message_listener
{
  midi_endpoint& self;
  explicit listener(midi_endpoint& s)
      : self{s}
  {
  }
  void on_raw_message(std::span<const uint8_t> bytes, int64_t host_ns) noexcept override
  {
    self.receive(bytes, host_ns);
  }
};

midi_endpoint::midi_endpoint(
    ossia::net::midi::midi_protocol& proto, midi_endpoint_options opts)
    : m_opts{opts}
    , m_proto{&proto}
{
  m_clock.window = midi_clock_decoder::max_window;
  if(opts.mtc_in || opts.clock_in || opts.mmc_in || opts.msc_in)
  {
    m_listener = std::make_shared<listener>(*this);
    proto.system_listeners.add(m_listener);
  }
}

midi_endpoint::midi_endpoint(sink out, midi_endpoint_options opts)
    : m_opts{opts}
    , m_sink{std::move(out)}
{
  m_clock.window = midi_clock_decoder::max_window;
}

midi_endpoint::~midi_endpoint()
{
  if(m_proto && m_listener)
    m_proto->system_listeners.remove(m_listener.get());
}

bool midi_endpoint::accepts(uint8_t device) const noexcept
{
  return device == 0x7F || m_opts.device_id == 0x7F || device == m_opts.device_id;
}

void midi_endpoint::publish_mtc(int64_t host_ns, bool running) noexcept
{
  const auto pos = m_mtc.position();
  const double seconds = to_seconds(pos);
  const double direction = m_mtc.forward() ? 1. : -1.;
  if(running)
  {
    if(m_mtc_speed_valid && m_mtc_speed * direction < 0.)
      m_mtc_speed_valid = false;
    if(m_mtc_prev_ns != 0)
    {
      const double dt = double(host_ns - m_mtc_prev_ns) * 1e-9;
      const double dp = seconds - m_mtc_prev_position;
      if(dt > 0. && dt < 0.5 && std::abs(dp) < 1. && dp * direction > 0.)
      {
        const double inst = dp / dt;
        m_mtc_speed = m_mtc_speed_valid ? m_mtc_speed + 0.25 * (inst - m_mtc_speed) : inst;
        m_mtc_speed_valid = true;
      }
    }
    m_mtc_prev_position = seconds;
    m_mtc_prev_ns = host_ns;
  }
  else
  {
    m_mtc_prev_ns = 0;
  }

  source_sample s;
  s.valid = true;
  s.running = running;
  s.domain = time_domain::seconds;
  s.rate = pos.rate;
  s.speed = m_mtc_speed_valid ? m_mtc_speed : direction;
  s.position
      = seconds
        - (running && !m_mtc.from_full_frame() ? direction * 0.25 / exact_fps(pos.rate) : 0.);
  s.host_ns = host_ns;
  publish(s);
}

void midi_endpoint::publish_clock(int64_t host_ns) noexcept
{
  source_sample s;
  s.valid = true;
  s.running = m_clock.playing();
  s.domain = time_domain::quarters;
  s.position = m_clock.quarters();
  s.tempo = m_clock.tempo();
  s.host_ns = host_ns;
  publish(s);
}

void midi_endpoint::receive(std::span<const uint8_t> b, int64_t host_ns) noexcept
{
  if(b.empty())
    return;
  const double seconds = double(host_ns) * 1e-9;
  switch(b[0])
  {
    case 0xF1:
      if(m_opts.mtc_in && b.size() >= 2)
      {
        if(m_last_qf_ns != 0 && host_ns - m_last_qf_ns > int64_t(100'000'000))
        {
          m_mtc_speed_valid = false;
          m_mtc_prev_ns = 0;
        }
        m_last_qf_ns = host_ns;
        if(m_mtc.quarter_frame(b[1]))
          publish_mtc(host_ns, true);
      }
      return;
    case midi_clock_tick:
      if(m_opts.clock_in)
      {
        m_clock.tick(seconds);
        publish_clock(host_ns);
      }
      return;
    case midi_start:
    case midi_continue:
    case midi_stop:
    case midi_song_position:
      if(m_opts.clock_in)
      {
        m_clock.message(b.data(), int(b.size()), seconds);
        publish_clock(host_ns);
        if(b[0] == midi_start)
        {
          push_command({0x7F, msg::locate_quarters{0.}});
          push_command({0x7F, msg::play{}});
        }
        else if(b[0] == midi_continue)
          push_command({0x7F, msg::resume{}});
        else if(b[0] == midi_stop)
          push_command({0x7F, msg::stop{}});
        else if(b.size() >= 3)
          push_command({0x7F, msg::locate_quarters{song_position_quarters(b[1], b[2])}});
      }
      return;
    case 0xF0:
      break;
    default:
      return;
  }

  if(b.size() < 6 || b[1] != 0x7F)
    return;
  const uint8_t sub_id = b[3];
  if(sub_id == 0x01 && m_opts.mtc_in)
  {
    if(m_mtc.full_frame(b))
    {
      publish_mtc(host_ns, false);
      push_command({b[2], msg::locate{m_mtc.position()}});
    }
  }
  else if(sub_id == 0x06 && m_opts.mmc_in && accepts(b[2]))
  {
    decode_mmc(b, [this](const addressed_message& m) { push_command(m); });
  }
  else if(sub_id == 0x02 && m_opts.msc_in && accepts(b[2]))
  {
    if(auto m = decode_msc(b))
    {
      if(m->command_format == 0x7F || m_opts.msc_command_format == 0x7F
         || m->command_format == m_opts.msc_command_format)
        push_command({m->device, m->msg});
    }
  }
}

void midi_endpoint::write(std::span<const uint8_t> bytes) noexcept
{
  std::unique_lock lock{m_write_mutex, std::try_to_lock};
  if(!lock.owns_lock())
    return;
  if(m_sink)
  {
    m_sink(bytes);
  }
  else if(m_proto)
  {
    m_proto->push_bytes(bytes);
  }
}

void midi_endpoint::send(
    const tick_info& tick, const timeline_state& before, const timeline_state& after) noexcept
{
  if(!after.running)
    return;
  if(m_opts.mtc_out)
  {
    generate_mtc(
        before.seconds + m_opts.mtc_offset, after.seconds + m_opts.mtc_offset,
        m_opts.mtc_rate, [this](double, uint8_t data) {
      const uint8_t qf[2]{0xF1, data};
      write(qf);
    });
  }
  if(m_opts.clock_out && after.quarters > before.quarters)
  {
    const int frames = tick.frames > 0 ? tick.frames : 1;
    m_tx_clock.process(
        before.quarters, after.quarters - before.quarters, frames, 60., 1., 0.,
        [this](int64_t) {
      const uint8_t clk[1]{midi_clock_tick};
      write(clk);
    });
  }
}

void midi_endpoint::write_mtc_position(const timeline_state& at) noexcept
{
  const auto t = from_seconds(at.seconds + m_opts.mtc_offset, m_opts.mtc_rate);
  const auto ff = mtc_full_frame(t, 0x7F);
  write(ff);
}

void midi_endpoint::write_song_position(const timeline_state& at) noexcept
{
  const int64_t sixteenths = m_tx_clock.locate(at.quarters, at.quarters, 60., 1.);
  const auto spp = song_position_pointer(double(sixteenths) / 4.);
  write(spp);
}

void midi_endpoint::transport(
    const tick_info&, transport_event ev, const timeline_state& at) noexcept
{
  if(m_opts.mtc_out && ev != transport_event::started)
    write_mtc_position(at);

  if(m_opts.clock_out)
  {
    const uint8_t stop[1]{midi_stop};
    const uint8_t start[1]{midi_start};
    const uint8_t cont[1]{midi_continue};
    switch(ev)
    {
      case transport_event::started:
        if(at.quarters <= 0.)
        {
          m_tx_clock.locate(0., 0., 60., 1.);
          write(start);
        }
        else
        {
          write_song_position(at);
          write(cont);
        }
        break;
      case transport_event::stopped:
        write(stop);
        break;
      case transport_event::located:
        if(at.running)
        {
          write(stop);
          write_song_position(at);
          write(cont);
        }
        else
          write_song_position(at);
        break;
    }
  }

  if(m_opts.mmc_out)
  {
    sysex_buffer buf;
    auto mmc = [&](const message& m) {
      if(encode_mmc(m, m_opts.device_id, buf))
        write(buf.span());
    };
    const auto t = from_seconds(at.seconds + m_opts.mtc_offset, m_opts.mtc_rate);
    switch(ev)
    {
      case transport_event::started:
        mmc(msg::locate{t});
        mmc(msg::play{});
        break;
      case transport_event::stopped:
        mmc(msg::stop{});
        break;
      case transport_event::located:
        mmc(msg::locate{t});
        break;
    }
  }
}

bool midi_endpoint::send_command(const addressed_message& m) noexcept
{
  sysex_buffer buf;
  if(m_opts.msc_out)
  {
    if(encode_msc({m.device, m_opts.msc_command_format, m.msg}, buf))
    {
      write(buf.span());
      return true;
    }
  }
  if(m_opts.mmc_out)
  {
    if(encode_mmc(m.msg, m.device, buf))
    {
      write(buf.span());
      return true;
    }
  }
  return false;
}
}
