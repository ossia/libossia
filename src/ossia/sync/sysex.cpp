#include "sysex.hpp"

#include <algorithm>

namespace ossia::sync
{
namespace
{
int rate_bits(frame_rate r) noexcept
{
  if(auto c = mtc_rate_code(r))
    return *c;
  return is_drop_frame(r) ? 2 : 3;
}

void write_cue_id(sysex_buffer& out, const cue_id& c) noexcept
{
  for(char ch : c.view())
    out.push(uint8_t(ch) & 0x7F);
}

//! The 00-separated Q_number, Q_list and Q_path; the trailing empty ones omitted
void write_cue_fields(
    sysex_buffer& out, const cue_id& number, const cue_id& list,
    const cue_id& path) noexcept
{
  if(number.empty() && list.empty() && path.empty())
    return;
  write_cue_id(out, number);
  if(list.empty() && path.empty())
    return;
  out.push(0);
  write_cue_id(out, list);
  if(path.empty())
    return;
  out.push(0);
  write_cue_id(out, path);
}

void read_cue_fields(
    std::span<const uint8_t> data, cue_id& number, cue_id& list, cue_id& path) noexcept
{
  cue_id* fields[3]{&number, &list, &path};
  int idx = 0;
  std::size_t start = 0;
  for(std::size_t i = 0; i <= data.size() && idx < 3; i++)
  {
    if(i == data.size() || data[i] == 0)
    {
      *fields[idx] = cue_id{std::string_view{
          reinterpret_cast<const char*>(data.data()) + start, i - start}};
      idx++;
      start = i + 1;
    }
  }
}
}

void write_standard_time(sysex_buffer& out, const smpte_time& t) noexcept
{
  out.push(uint8_t((rate_bits(t.rate) << 5) | (t.hours & 0x1F)));
  out.push(uint8_t(t.minutes & 0x3F));
  out.push(uint8_t(t.seconds & 0x3F));
  out.push(uint8_t(t.frames & 0x1F));
  out.push(uint8_t(std::clamp(t.subframes, 0, 99)));
}

std::optional<smpte_time> read_standard_time(std::span<const uint8_t> b) noexcept
{
  if(b.size() < 5)
    return std::nullopt;
  smpte_time t;
  t.rate = rate_from_mtc_code((b[0] >> 5) & 3);
  t.hours = b[0] & 0x1F;
  t.minutes = b[1] & 0x3F;
  t.seconds = b[2] & 0x3F;
  t.frames = b[3] & 0x1F;
  // Bit 5 of the frames byte: the last byte is a status, not subframes
  t.subframes = (b[3] & 0x20) ? 0 : (b[4] & 0x7F);
  return t;
}

int decode_mmc_command(std::span<const uint8_t> c, message& out) noexcept
{
  switch(c[0])
  {
    case 0x01:
      out = msg::stop{};
      return 1;
    case 0x02:
      out = msg::play{};
      return 1;
    case 0x03:
      out = msg::deferred_play{};
      return 1;
    case 0x04:
      out = msg::fast_forward{};
      return 1;
    case 0x05:
      out = msg::rewind{};
      return 1;
    case 0x06:
      out = msg::record_start{};
      return 1;
    case 0x07:
      out = msg::record_stop{};
      return 1;
    case 0x08:
      out = msg::record_pause{};
      return 1;
    case 0x09:
      out = msg::pause{};
      return 1;
    case 0x0A:
      out = msg::eject{};
      return 1;
    case 0x0B:
      out = msg::chase{true};
      return 1;
    case 0x0D:
      out = msg::reset{};
      return 1;
    case 0x44: {
      // 44 06 01 hr mn sc fr ff: locate to a target
      if(c.size() < 2 || c.size() < std::size_t(2 + c[1]))
        return 0;
      const int len = c[1];
      if(len == 6 && c[2] == 0x01)
      {
        if(auto t = read_standard_time(c.subspan(3, 5)))
        {
          out = msg::locate{*t};
          return 2 + len;
        }
      }
      return 0;
    }
    default:
      return 0;
  }
}

bool encode_mmc(const message& m, uint8_t device, sysex_buffer& out) noexcept
{
  out.size = 0;
  out.push(0xF0);
  out.push(0x7F);
  out.push(device & 0x7F);
  out.push(0x06);
  const bool ok = std::visit(
      [&](const auto& v) -> bool {
    using T = std::decay_t<decltype(v)>;
    if constexpr(std::is_same_v<T, msg::stop>)
      return out.push(0x01);
    else if constexpr(std::is_same_v<T, msg::play>)
      return out.push(0x02);
    else if constexpr(std::is_same_v<T, msg::deferred_play>)
      return out.push(0x03);
    else if constexpr(std::is_same_v<T, msg::fast_forward>)
      return out.push(0x04);
    else if constexpr(std::is_same_v<T, msg::rewind>)
      return out.push(0x05);
    else if constexpr(std::is_same_v<T, msg::record_start>)
      return out.push(0x06);
    else if constexpr(std::is_same_v<T, msg::record_stop>)
      return out.push(0x07);
    else if constexpr(std::is_same_v<T, msg::record_pause>)
      return out.push(0x08);
    else if constexpr(std::is_same_v<T, msg::pause>)
      return out.push(0x09);
    else if constexpr(std::is_same_v<T, msg::eject>)
      return out.push(0x0A);
    else if constexpr(std::is_same_v<T, msg::chase>)
      return v.enable && out.push(0x0B);
    else if constexpr(std::is_same_v<T, msg::reset>)
      return out.push(0x0D);
    else if constexpr(std::is_same_v<T, msg::locate>)
    {
      out.push(0x44);
      out.push(0x06);
      out.push(0x01);
      write_standard_time(out, v.time);
      return true;
    }
    else
      return false;
  },
      m);
  if(!ok)
  {
    out.size = 0;
    return false;
  }
  return out.push(0xF7);
}

std::optional<msc_message> decode_msc(std::span<const uint8_t> m) noexcept
{
  if(m.size() < 7 || m[0] != 0xF0 || m[1] != 0x7F || m[3] != 0x02 || m.back() != 0xF7)
    return std::nullopt;
  msc_message res;
  res.device = m[2];
  res.command_format = m[4];
  const uint8_t command = m[5];
  auto data = m.subspan(6, m.size() - 7);

  auto cue_command = [&](msg::cue_action a) {
    msg::cue c;
    c.action = a;
    read_cue_fields(data, c.number, c.list, c.path);
    res.msg = c;
  };
  auto show_command = [&](msg::show_action a) {
    msg::show s;
    s.action = a;
    cue_id unused1, unused2;
    read_cue_fields(data, s.list, unused1, unused2);
    res.msg = s;
  };
  auto clock_command = [&](msg::clock_action a, bool with_time) {
    msg::clock c;
    c.action = a;
    auto rest = data;
    if(with_time)
    {
      auto t = read_standard_time(data);
      if(!t)
        return false;
      c.time = *t;
      rest = data.subspan(5);
    }
    cue_id unused1, unused2;
    read_cue_fields(rest, c.list, unused1, unused2);
    res.msg = c;
    return true;
  };

  switch(command)
  {
    case 0x01:
      cue_command(msg::cue_action::go);
      break;
    case 0x02:
      cue_command(msg::cue_action::stop);
      break;
    case 0x03:
      cue_command(msg::cue_action::resume);
      break;
    case 0x04: {
      auto t = read_standard_time(data);
      if(!t)
        return std::nullopt;
      msg::cue c;
      c.action = msg::cue_action::timed_go;
      c.time = to_seconds(*t);
      read_cue_fields(data.subspan(5), c.number, c.list, c.path);
      res.msg = c;
      break;
    }
    case 0x05:
      cue_command(msg::cue_action::load);
      break;
    case 0x06: {
      if(data.size() < 4)
        return std::nullopt;
      msg::set s;
      s.control = (data[0] & 0x7F) | ((data[1] & 0x7F) << 7);
      s.value = (data[2] & 0x7F) | ((data[3] & 0x7F) << 7);
      if(auto t = read_standard_time(data.subspan(4)))
        s.time = to_seconds(*t);
      res.msg = s;
      break;
    }
    case 0x07:
      if(data.empty())
        return std::nullopt;
      res.msg = msg::macro{data[0] & 0x7F};
      break;
    case 0x08:
      res.msg = msg::show{msg::show_action::all_off, {}};
      break;
    case 0x09:
      res.msg = msg::show{msg::show_action::restore, {}};
      break;
    case 0x0A:
      res.msg = msg::show{msg::show_action::reset, {}};
      break;
    case 0x0B:
      cue_command(msg::cue_action::release);
      break;
    case 0x10:
      cue_command(msg::cue_action::go_jam_clock);
      break;
    case 0x11:
      show_command(msg::show_action::standby_next);
      break;
    case 0x12:
      show_command(msg::show_action::standby_previous);
      break;
    case 0x13:
      show_command(msg::show_action::sequence_next);
      break;
    case 0x14:
      show_command(msg::show_action::sequence_previous);
      break;
    case 0x15:
      clock_command(msg::clock_action::start, false);
      break;
    case 0x16:
      clock_command(msg::clock_action::stop, false);
      break;
    case 0x17:
      clock_command(msg::clock_action::zero, false);
      break;
    case 0x18:
      if(!clock_command(msg::clock_action::set, true))
        return std::nullopt;
      break;
    case 0x19:
      clock_command(msg::clock_action::chase_on, false);
      break;
    case 0x1A:
      clock_command(msg::clock_action::chase_off, false);
      break;
    case 0x1B:
      show_command(msg::show_action::open_list);
      break;
    case 0x1C:
      show_command(msg::show_action::close_list);
      break;
    case 0x1D:
      show_command(msg::show_action::open_path);
      break;
    case 0x1E:
      show_command(msg::show_action::close_path);
      break;
    default:
      return std::nullopt;
  }
  return res;
}

bool encode_msc(const msc_message& m, sysex_buffer& out) noexcept
{
  out.size = 0;
  out.push(0xF0);
  out.push(0x7F);
  out.push(m.device & 0x7F);
  out.push(0x02);
  out.push(m.command_format & 0x7F);

  const bool ok = std::visit(
      [&](const auto& v) -> bool {
    using T = std::decay_t<decltype(v)>;
    if constexpr(std::is_same_v<T, msg::cue>)
    {
      switch(v.action)
      {
        case msg::cue_action::go:
          out.push(0x01);
          break;
        case msg::cue_action::stop:
          out.push(0x02);
          break;
        case msg::cue_action::resume:
          out.push(0x03);
          break;
        case msg::cue_action::timed_go:
          out.push(0x04);
          write_standard_time(out, from_seconds(v.time, frame_rate::fps_30));
          break;
        case msg::cue_action::load:
          if(v.number.empty())
            return false;
          out.push(0x05);
          break;
        case msg::cue_action::release:
          out.push(0x0B);
          break;
        case msg::cue_action::go_jam_clock:
          out.push(0x10);
          break;
      }
      write_cue_fields(out, v.number, v.list, v.path);
      return true;
    }
    else if constexpr(std::is_same_v<T, msg::set>)
    {
      out.push(0x06);
      out.push(uint8_t(v.control & 0x7F));
      out.push(uint8_t((v.control >> 7) & 0x7F));
      out.push(uint8_t(v.value & 0x7F));
      out.push(uint8_t((v.value >> 7) & 0x7F));
      if(v.time > 0.)
        write_standard_time(out, from_seconds(v.time, frame_rate::fps_30));
      return true;
    }
    else if constexpr(std::is_same_v<T, msg::macro>)
    {
      out.push(0x07);
      out.push(uint8_t(v.number & 0x7F));
      return true;
    }
    else if constexpr(std::is_same_v<T, msg::show>)
    {
      static constexpr uint8_t codes[] = {0x08, 0x09, 0x0A, 0x11, 0x12, 0x13,
                                          0x14, 0x1B, 0x1C, 0x1D, 0x1E};
      out.push(codes[int(v.action)]);
      if(v.action != msg::show_action::all_off && v.action != msg::show_action::restore
         && v.action != msg::show_action::reset)
        write_cue_id(out, v.list);
      return true;
    }
    else if constexpr(std::is_same_v<T, msg::clock>)
    {
      static constexpr uint8_t codes[] = {0x15, 0x16, 0x17, 0x18, 0x19, 0x1A};
      out.push(codes[int(v.action)]);
      if(v.action == msg::clock_action::set)
        write_standard_time(out, v.time);
      write_cue_id(out, v.list);
      return true;
    }
    else
      return false;
  },
      m.msg);
  if(!ok)
  {
    out.size = 0;
    return false;
  }
  return out.push(0xF7);
}

}
