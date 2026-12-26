#pragma once
#include <ossia/audio/audio_parameter.hpp>
#include <ossia/audio/audio_tick.hpp>
#include <ossia/detail/lockfree_queue.hpp>

#include <smallfun.hpp>

#include <atomic>
#include <functional>

#include <ossia-config.hpp>

namespace ossia
{
class OSSIA_EXPORT audio_engine
{
public:
  explicit audio_engine();
  virtual ~audio_engine();

  virtual bool running() const = 0;
  //! True once the stream died on its own, e.g. the device was unplugged.
  virtual bool failed() const noexcept { return false; }
  virtual void wait(int milliseconds);
  virtual void stop();

  void gc();
  //! Waits for the audio thread to pick up everything set_tick() sent it.
  //! False when it did not in time (or, on WASM, cannot be waited for): the
  //! previous tick may still be running.
  bool sync();

  //! Runs f on the audio thread at the start of the next callback, before
  //! its tick, and returns once it ran: f may change what the tick reads, such
  //! as the audio protocol's ports. The audio does not stop; the caller waits
  //! for about one buffer. f must neither allocate nor free, nor block.
  //! When no callback comes, f runs on the calling thread, never while a tick
  //! is running: a callback that comes meanwhile is silent. Never call it from
  //! the audio thread, nor from two threads at once.
  void run_between_ticks(const std::function<void()>& f);

  using fun_type = smallfun::function<void(const ossia::audio_tick_state&), 256>;
  //! The audio thread runs `t` from its next buffer on; true once it does.
  bool set_tick(fun_type&& t);
  void load_audio_tick();

  // From main thread to audio thread
  ossia::spsc_queue<fun_type> tick_funlist;

  // From audio thread to main thread
  ossia::spsc_queue<fun_type> tick_gc;

  fun_type audio_tick;

  std::atomic_bool stop_processing{};
  std::atomic_bool stop_received{};

  int effective_sample_rate{};
  int effective_buffer_size{};
  //! The rate the audio thread last saw the device run at, for backends whose
  //! rate can change under a running engine (another PipeWire client forcing
  //! its own, an ASIO control panel); zero when the backend does not report it.
  //! Once it differs from effective_sample_rate, the engine plays at the wrong
  //! speed until the host restarts it at that rate.
  std::atomic_int observed_sample_rate{};
  int effective_inputs{};
  int effective_outputs{};
  //! Frames from the hardware's input to the engine and from the engine to the
  //! hardware's output, as the backend reports them; zero when it does not.
  //! A backend may update them from its own thread when the device or the
  //! connections change (JACK does), so they are read with a load.
  std::atomic_int effective_input_latency{};
  std::atomic_int effective_output_latency{};

  //! Buffer over- and underruns the driver reported since the engine started.
  std::atomic_int64_t xruns{};

  void tick_start();
  //! After tick_start: whether to output silence rather than run the tick.
  [[nodiscard]] bool tick_skipped() const noexcept
  {
    return m_skipped || stop_processing;
  }
  //! Ends a callback that did not run the tick.
  void tick_clear();
  void tick_end();

private:
  std::shared_ptr<audio_engine> self;
  std::atomic_int64_t request{-1};
  std::atomic_int64_t reply{-1};

  // What run_between_ticks hands to the callback, and whether it ran.
  std::atomic<const std::function<void()>*> m_between{};
  std::atomic_bool m_betweenDone{};

  //! Who may touch what the tick reads.
  enum class access : uint8_t
  {
    none,
    tick,  //!< the callback, from tick_start to tick_end or tick_clear
    change //!< run_between_ticks, on its own thread
  };
  std::atomic<access> m_access{access::none};
  //! Audio thread only: the callback came during a change.
  bool m_skipped{};
};

OSSIA_EXPORT
ossia::audio_engine* make_audio_engine(
    std::string proto, std::string name, std::string req_in, std::string req_out,
    int& inputs, int& outputs, int& rate, int& bs);
}
