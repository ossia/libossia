#include "mtc.hpp"

namespace ossia::sync
{
namespace
{
int mtc_code_or_nominal(frame_rate r) noexcept
{
  if(auto c = mtc_rate_code(r))
    return *c;
  switch(nominal_fps(r))
  {
    case 24:
    case 48:
      return 0;
    case 25:
    case 50:
      return 1;
    default:
      return is_drop_frame(r) ? 2 : 3;
  }
}
}

uint8_t mtc_quarter_frame(const smpte_time& t, int piece) noexcept
{
  int value = 0;
  switch(piece & 7)
  {
    case 0:
      value = t.frames & 0xF;
      break;
    case 1:
      value = (t.frames >> 4) & 0x1;
      break;
    case 2:
      value = t.seconds & 0xF;
      break;
    case 3:
      value = (t.seconds >> 4) & 0x3;
      break;
    case 4:
      value = t.minutes & 0xF;
      break;
    case 5:
      value = (t.minutes >> 4) & 0x3;
      break;
    case 6:
      value = t.hours & 0xF;
      break;
    case 7:
      value = ((t.hours >> 4) & 0x1) | (mtc_code_or_nominal(t.rate) << 1);
      break;
  }
  return uint8_t(((piece & 7) << 4) | value);
}

std::array<uint8_t, 10> mtc_full_frame(const smpte_time& t, uint8_t device) noexcept
{
  return {
      0xF0,
      0x7F,
      uint8_t(device & 0x7F),
      0x01,
      0x01,
      uint8_t((mtc_code_or_nominal(t.rate) << 5) | (t.hours & 0x1F)),
      uint8_t(t.minutes & 0x3F),
      uint8_t(t.seconds & 0x3F),
      uint8_t(t.frames & 0x1F),
      0xF7};
}

std::optional<smpte_time> parse_mtc_full_frame(std::span<const uint8_t> m) noexcept
{
  if(m.size() != 10 || m[0] != 0xF0 || m[1] != 0x7F || m[3] != 0x01 || m[4] != 0x01
     || m[9] != 0xF7)
    return std::nullopt;
  smpte_time t;
  t.rate = rate_from_mtc_code((m[5] >> 5) & 3);
  t.hours = m[5] & 0x1F;
  t.minutes = m[6] & 0x3F;
  t.seconds = m[7] & 0x3F;
  t.frames = m[8] & 0x1F;
  return t;
}

void mtc_decoder::reset() noexcept
{
  *this = mtc_decoder{};
}

bool mtc_decoder::quarter_frame(uint8_t data) noexcept
{
  const int piece = (data >> 4) & 7;
  const int value = data & 0xF;

  if(m_last_piece >= 0)
  {
    if(piece == (m_last_piece + 1) % 8)
      m_forward = true;
    else if(piece == (m_last_piece + 7) % 8)
      m_forward = false;
    else
      m_received = 0;
  }
  m_last_piece = piece;

  const int first = m_forward ? 0 : 7;
  const int last = m_forward ? 7 : 0;
  if(piece == first)
    m_received = 0;
  m_pieces[piece] = uint8_t(value);
  m_received |= uint8_t(1 << piece);

  if(piece != last || m_received != 0xFF)
    return false;

  smpte_time t;
  t.frames = m_pieces[0] | ((m_pieces[1] & 0x1) << 4);
  t.seconds = m_pieces[2] | ((m_pieces[3] & 0x3) << 4);
  t.minutes = m_pieces[4] | ((m_pieces[5] & 0x3) << 4);
  t.hours = m_pieces[6] | ((m_pieces[7] & 0x1) << 4);
  t.rate = rate_from_mtc_code((m_pieces[7] >> 1) & 3);

  // The eight pieces took two frames to arrive
  const int64_t n = to_frame_count(t) + (m_forward ? 2 : -2);
  m_position = from_frame_count(n, t.rate);
  m_valid = true;
  m_from_full_frame = false;
  m_received = 0;
  return true;
}

bool mtc_decoder::full_frame(std::span<const uint8_t> sysex) noexcept
{
  auto t = parse_mtc_full_frame(sysex);
  if(!t)
    return false;
  m_position = *t;
  m_valid = true;
  m_from_full_frame = true;
  m_received = 0;
  m_last_piece = -1;
  return true;
}

}
