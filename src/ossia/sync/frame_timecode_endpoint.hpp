#pragma once
#include <ossia/sync/endpoint.hpp>
#include <ossia/sync/smpte.hpp>

#include <atomic>
#include <optional>

namespace ossia::sync
{
/**
 * The timecode video frames carry: SDI RP188 / VITC, NDI... An input
 * publishes the label of each frame it captures; an output asks which label
 * to stamp on the frame it is about to send, when a timeline leads it.
 */
class OSSIA_EXPORT frame_timecode_endpoint final : public endpoint
{
public:
  //! Capture thread: a frame labelled `t` was received completely at host_ns
  void received(const smpte_time& t, int64_t host_ns) noexcept;

  //! Output thread: the label of a frame that starts at host_ns, if a
  //! timeline leads this endpoint
  std::optional<smpte_time> label_at(int64_t host_ns, frame_rate rate) const noexcept;

  //! Seconds added to where the timeline is
  void set_offset(double seconds) noexcept { m_offset.store(seconds); }

  void send(
      const tick_info& tick, const timeline_state& before,
      const timeline_state& after) noexcept override;
  void
  transport(const tick_info& tick, transport_event ev, const timeline_state& at) noexcept override;

private:
  struct lead_point
  {
    bool running{};
    double seconds{};
    int64_t host_ns{};
  };
  void lead(const tick_info& tick, const timeline_state& s) noexcept;

  // Capture thread
  int64_t m_last_frame{-1};

  seqlock<lead_point> m_lead;
  std::atomic<double> m_offset{};
};
}
