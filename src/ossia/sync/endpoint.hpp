#pragma once
#include <atomic>
#include <ossia/audio/audio_tick.hpp>
#include <ossia/detail/lockfree_queue.hpp>
#include <ossia/editor/scenario/time_signature.hpp>
#include <ossia/sync/messages.hpp>
#include <ossia/sync/source.hpp>

#include <ossia_export.h>

#include <cstdint>

namespace ossia::sync
{
//! The audio tick an endpoint is sending for.
struct tick_info
{
  int64_t host_ns{};
  int frames{};
  double rate{48000.};
  //! The engine is not executing: nothing reads the devices' bridges
  bool paused{};
};

//! Where a timeline is, as the endpoints that send it see it.
struct timeline_state
{
  bool running{};
  double seconds{};
  double quarters{};
  //! Quarter notes per minute
  double tempo{120.};
  ossia::time_signature signature{4, 4};
};

enum class transport_event : uint8_t
{
  started,
  stopped,
  located
};

/**
 * One device's participation in sync: what it receives (a clock to follow,
 * commands), what it sends (where a timeline is). Receiving happens on the
 * device's own thread; sending on the audio thread.
 */
class OSSIA_EXPORT endpoint
{
public:
  virtual ~endpoint();

  //! Any thread: the external clock, as last received.
  source_sample source() const noexcept { return m_source.load(); }

  //! One consumer thread: the commands received since the last call.
  bool pop_command(addressed_message& m) noexcept { return m_commands.try_dequeue(m); }

  //! Audio thread: the timeline went from `before` to `after` during the tick.
  virtual void send(
      const tick_info& tick, const timeline_state& before,
      const timeline_state& after) noexcept;

  //! Audio thread: the timeline started, stopped, or jumped to `at`.
  virtual void
  transport(const tick_info& tick, transport_event ev, const timeline_state& at) noexcept;

  //! Any thread: sends a command, e.g. a cue, if the protocol can carry it.
  virtual bool send_command(const addressed_message& m) noexcept;

  //! Any thread, as a command this endpoint received is carried out: the
  //! transport event it causes, within a second, is not sent back to it
  void expect_echo(transport_event ev, int64_t now_ns) noexcept
  {
    m_echo_until.store(now_ns + 1'000'000'000, std::memory_order_relaxed);
    m_echo.fetch_or(uint8_t(1u << uint8_t(ev)), std::memory_order_release);
  }
  //! Audio thread: whether `ev` is such an echo; it is then consumed
  bool take_echo(transport_event ev, int64_t now_ns) noexcept
  {
    const auto bit = uint8_t(1u << uint8_t(ev));
    if(!(m_echo.load(std::memory_order_acquire) & bit))
      return false;
    m_echo.fetch_and(uint8_t(~bit), std::memory_order_relaxed);
    return now_ns < m_echo_until.load(std::memory_order_relaxed);
  }

  //! GUI thread: a steady_clock time a following timeline should start at, if
  //! the source announced one (a quantized Link start). 0 otherwise.
  virtual int64_t take_scheduled_start() noexcept { return 0; }

  //! Whether its clock starting and stopping is a transport to start and stop
  //! with; Link without start/stop sync always runs
  virtual bool carries_transport() const noexcept { return true; }

  //! Audio thread, for a peer: the timeline's own tempo changed
  virtual void share_tempo(const tick_info& tick, double bpm) noexcept { }
  //! Audio thread, for a peer: the timeline started or stopped by itself
  virtual void share_running(const tick_info& tick, bool running) noexcept { }

  //! Off the audio thread, when it is released: it stops being called by
  //! anything but the hub before the hub lets it go.
  virtual void detach() noexcept { }

  //! Whether audio_in and audio_out are to be called: LTC and the like
  virtual bool uses_audio() const noexcept { return false; }
  //! Audio thread, every tick, before the timelines run: the engine's inputs
  virtual void audio_in(const ossia::audio_tick_state& st, const tick_info& tick) noexcept;
  //! Audio thread, every tick, after send / transport: the engine's outputs
  virtual void audio_out(const ossia::audio_tick_state& st, const tick_info& tick) noexcept;

protected:
  void publish(const source_sample& s) noexcept { m_source.store(s); }
  void push_command(const addressed_message& m) noexcept { m_commands.try_enqueue(m); }

private:
  seqlock<source_sample> m_source;
  ossia::spsc_queue<addressed_message> m_commands{512};
  std::atomic<uint8_t> m_echo{};
  std::atomic<int64_t> m_echo_until{};
};

//! steady_clock nanoseconds
OSSIA_EXPORT int64_t host_now_ns() noexcept;

//! What a leading timeline last told its endpoint
struct lead_state
{
  timeline_state last{};
  bool started{};
};

//! Audio thread: tells `ep` where the timeline is now, after a tick of `dt` s
//! at `speed`: a start, a jump, a stop, or the span it played.
OSSIA_EXPORT void lead_tick(
    endpoint& ep, lead_state& st, const timeline_state& now, const tick_info& tick,
    double speed) noexcept;

//! Audio thread: the timeline is gone; tells `ep` it stopped, if it was told
//! it started.
OSSIA_EXPORT void lead_stop(endpoint& ep, lead_state& st, const tick_info& tick) noexcept;
}
