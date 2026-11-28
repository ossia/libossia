#pragma once
#include <ossia/sync/smpte.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

namespace ossia::sync
{

//! The data byte of the MTC quarter frame `piece` (0-7) describing t.
OSSIA_EXPORT uint8_t mtc_quarter_frame(const smpte_time& t, int piece) noexcept;

//! F0 7F dev 01 01 hh mm ss ff F7
OSSIA_EXPORT std::array<uint8_t, 10>
mtc_full_frame(const smpte_time& t, uint8_t device = 0x7F) noexcept;

//! The time of an MTC full frame message, if it is one.
OSSIA_EXPORT std::optional<smpte_time>
parse_mtc_full_frame(std::span<const uint8_t> sysex) noexcept;

/**
 * Generates the quarter frames of a timeline that runs from `from` to `to`
 * seconds, at the rate's real speed: emit(seconds, data_byte) for each quarter
 * frame whose time falls in [from, to). The eight pieces describing a frame
 * start on it, so that a receiver adding two frames on the last piece is right.
 * Rates that MTC cannot carry are sent as their nominal MTC rate.
 */
template <typename F>
void generate_mtc(double from, double to, frame_rate rate, F&& emit)
{
  const double qf_per_second = 4. * exact_fps(rate);
  if(!(to > from))
    return;
  auto q = int64_t(std::ceil(from * qf_per_second - 1e-9));
  if(q < 0)
    q = 0;
  for(;; q++)
  {
    const double at = double(q) / qf_per_second;
    if(at >= to)
      break;
    const int piece = int(q % 8);
    const auto t = from_frame_count((q - piece) / 4, rate);
    emit(at, mtc_quarter_frame(t, piece));
  }
}

class OSSIA_EXPORT mtc_decoder
{
public:
  //! The data byte of a quarter frame (after F1). True when it completed a
  //! position, available from position() then.
  bool quarter_frame(uint8_t data) noexcept;

  //! An MTC full frame sysex. True if it was one.
  bool full_frame(std::span<const uint8_t> sysex) noexcept;

  smpte_time position() const noexcept { return m_position; }
  bool forward() const noexcept { return m_forward; }
  bool has_position() const noexcept { return m_valid; }

  //! The last position came from a full frame (a locate) rather than running code
  bool from_full_frame() const noexcept { return m_from_full_frame; }

  void reset() noexcept;

private:
  uint8_t m_pieces[8]{};
  uint8_t m_received{};
  int m_last_piece{-1};
  bool m_forward{true};
  bool m_valid{};
  bool m_from_full_frame{};
  smpte_time m_position{};
};

}
