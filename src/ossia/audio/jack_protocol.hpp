#pragma once
#include <ossia/detail/config.hpp>

#if defined(OSSIA_ENABLE_JACK)
#if __has_include(<jack/jack.h>) && !defined(__EMSCRIPTEN__)

#include <ossia/audio/audio_engine.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/detail/thread.hpp>

#include <weak_libjack.h>
#if defined(_WIN32)
#include <TlHelp32.h>
#else
#include <pthread.h>
#if defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>
#endif
#endif

#include <algorithm>
#include <string_view>

#define USE_WEAK_JACK 1
#define NO_JACK_METADATA 1
#define OSSIA_AUDIO_JACK 1

namespace ossia
{

#if defined(_WIN32)
inline bool has_jackd_process()
{
  auto plist = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if(plist == INVALID_HANDLE_VALUE)
    return false;

  PROCESSENTRY32 entry;
  entry.dwSize = sizeof(PROCESSENTRY32);

  if(!Process32First(plist, &entry))
  {
    CloseHandle(plist);
    return false;
  }

  do
  {
    using namespace std::literals;

    const auto* name = entry.szExeFile;
#if !defined(UNICODE)
    if(name == std::string("jackd.exe"))
      return true;
#else
    if(name == std::wstring(L"jackd.exe"))
      return true;
#endif
  } while(Process32Next(plist, &entry));

  CloseHandle(plist);
  return false;
}
#endif

#if !defined(_WIN32)
namespace detail
{
struct jack_thread_start
{
  void* (*fun)(void*);
  void* arg;
};

inline void* jack_thread_entry(void* p)
{
  const jack_thread_start s = *static_cast<jack_thread_start*>(p);
  delete static_cast<jack_thread_start*>(p);
  ossia::warm_up_thread_allocator();
  return s.fun(s.arg);
}

//! Whether a new mapping is faulted in and locked as soon as it is created,
//! i.e. mlockall(MCL_FUTURE) without MCL_ONFAULT is on. jack1 does that before
//! it creates its threads, and a 16 MiB stack would then be committed and
//! locked whole (ms to create, 16 MiB of locked memory per thread).
inline bool new_mappings_are_locked() noexcept
{
#if defined(__linux__)
  const auto page = (std::size_t)sysconf(_SC_PAGESIZE);
  void* p = mmap(nullptr, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if(p == MAP_FAILED)
    return false;
  unsigned char resident = 0;
  const bool locked = mincore(p, page, &resident) == 0 && (resident & 1);
  munmap(p, page);
  return locked;
#else
  return false;
#endif
}

//! The stack jack_thread_creator gives a thread libjack asks for with attr:
//! the one of the other libossia threads, unless that would lock it whole.
inline std::size_t jack_thread_stack_size(const pthread_attr_t* attr) noexcept
{
  std::size_t requested{};
  if(attr)
    pthread_attr_getstacksize(attr, &requested);
  if(new_mappings_are_locked())
    return requested;
  return std::max(requested, ossia::thread::stack_size);
}

// libjack creates the process thread, which runs our audio callback, with a
// fixed 512 KiB stack (jack2's THREAD_STACK); give it the stack of the other
// libossia threads, keeping libjack's scheduling.
inline int jack_thread_creator(
    pthread_t* thread, const pthread_attr_t* attr, void* (*fun)(void*), void* arg)
{
  auto* start = new jack_thread_start{fun, arg};

  pthread_attr_t a;
  pthread_attr_init(&a);
  if(attr)
  {
    int v{};
    sched_param param{};
    if(pthread_attr_getdetachstate(attr, &v) == 0)
      pthread_attr_setdetachstate(&a, v);
    if(pthread_attr_getinheritsched(attr, &v) == 0)
      pthread_attr_setinheritsched(&a, v);
    if(pthread_attr_getschedpolicy(attr, &v) == 0)
      pthread_attr_setschedpolicy(&a, v);
    if(pthread_attr_getschedparam(attr, &param) == 0)
      pthread_attr_setschedparam(&a, &param);
    if(pthread_attr_getscope(attr, &v) == 0)
      pthread_attr_setscope(&a, v);
  }
  if(const auto size = jack_thread_stack_size(attr); size > 0)
    pthread_attr_setstacksize(&a, size);
  int err = pthread_create(thread, &a, jack_thread_entry, start);
  pthread_attr_destroy(&a);

  if(err != 0)
    err = pthread_create(thread, attr, jack_thread_entry, start);
  if(err != 0)
    delete start;
  return err;
}
}
#endif

struct jack_client
{
  // The creator is process-wide: every libjack user in the process (e.g.
  // PortAudio's JACK host API) gets it while a client is open, and it is
  // taken back when the client closes, so that libjack never calls into this
  // image once it may be unloaded (a Pd or Max external).
  jack_client(std::string name) noexcept
  {
#if !defined(_WIN32)
    jack_set_thread_creator(&detail::jack_thread_creator);
#endif
    client = jack_client_open(name.c_str(), JackNoStartServer, nullptr);
  }

  ~jack_client()
  {
    if(client)
      jack_client_close(client);
#if !defined(_WIN32)
    // Not nullptr: jack1 calls whatever it was given.
    jack_set_thread_creator(&pthread_create);
#endif
  }
  operator jack_client_t*() const noexcept { return client; }

  jack_client_t* client{};
};

using transport_timebase_function = smallfun::function<void(int, jack_position_t&), 16>;
using transport_sync_function
    = smallfun::function<int(jack_transport_state_t, jack_position_t*), 16>;
struct jack_settings
{
  std::vector<std::string> inputs;
  std::vector<std::string> outputs;
  bool autoconnect{};
  transport_mode transport{};
  transport_sync_function sync_function;
  transport_timebase_function timebase_function;
};

class jack_engine final : public audio_engine
{
public:
  jack_engine(
      std::shared_ptr<jack_client> clt, int inputs, int outputs,
      std::optional<jack_settings> settings = {})
      : m_client{clt}
  {
    if(!m_client || !(*m_client))
    {
      std::cerr << "JACK server not running?" << std::endl;
      throw std::runtime_error("Audio error: no JACK server");
    }

    jack_client_t* client = *m_client;
    jack_set_process_callback(client, process, this);
    jack_set_sample_rate_callback(
        client, [](jack_nframes_t nframes, void* arg) -> int { return 0; }, this);
    jack_on_shutdown(client, JackShutdownCallback{}, this);
    jack_set_latency_callback(client, latency_callback, this);
    for(int i = 0; i < inputs; i++)
    {
      std::string name;
      if(settings)
        name = settings->inputs[i];
      else
        name = "in_" + std::to_string(i + 1);

      auto in = jack_port_register(
          client, name.c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0);
      if(!in)
      {
        jack_deactivate(client);
        throw std::runtime_error("Audio error: cannot register JACK input");
      }
      input_ports.push_back(in);
    }
    for(int i = 0; i < outputs; i++)
    {
      std::string name;
      if(settings)
        name = settings->outputs[i];
      else
        name = "out_" + std::to_string(i + 1);

      auto out = jack_port_register(
          client, name.c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
      if(!out)
      {
        jack_deactivate(client);
        throw std::runtime_error("Audio error: cannot register JACK output");
      }
      output_ports.push_back(out);
    }

    int err = jack_activate(client);
    this->effective_sample_rate = jack_get_sample_rate(client);
    this->effective_buffer_size = jack_get_buffer_size(client);
    this->effective_inputs = inputs;
    this->effective_outputs = outputs;
    if(err != 0)
    {
      jack_deactivate(client);
      std::cerr << "JACK error: " << err << std::endl;
      throw std::runtime_error("Audio error: JACK cannot activate");
    }

    if(settings ? settings->autoconnect : true)
    {
      {
        auto ports = jack_get_ports(
            client, nullptr, JACK_DEFAULT_AUDIO_TYPE,
            JackPortIsPhysical | JackPortIsOutput);
        if(ports)
        {
          for(std::size_t i = 0; i < input_ports.size(); i++)
          {
            if(!ports[i])
              break;

            jack_connect(client, ports[i], jack_port_name(input_ports[i]));
          }

          jack_free(ports);
        }
      }
      {
        auto ports = jack_get_ports(
            client, nullptr, JACK_DEFAULT_AUDIO_TYPE,
            JackPortIsPhysical | JackPortIsInput);
        if(ports)
        {
          for(std::size_t i = 0; i < output_ports.size(); i++)
          {
            if(!ports[i])
              break;

            jack_connect(client, jack_port_name(output_ports[i]), ports[i]);
          }

          jack_free(ports);
        }
      }
    }

    // Once connected to the hardware, the ports have its latency. JACK
    // recomputes it later, on its own thread, whenever the graph changes:
    // latency_callback keeps the values current.
    update_latencies();
    ossia::logger().info(
        "JACK: capture latency {} frames, playback latency {} frames",
        this->effective_input_latency.load(), this->effective_output_latency.load());

    if(settings && settings->transport != transport_mode::none)
    {
      transport = settings->transport;
      if(settings->timebase_function.allocated())
      {
        if(transport == transport_mode::master)
        {
          this->timebase_function = std::move(settings->timebase_function);
          jack_set_timebase_callback(
              client, 0,
              [](jack_transport_state_t state, jack_nframes_t nframes,
                 jack_position_t* pos, int new_pos, void* s) {
            auto& self = (*(jack_engine*)s);
            self.timebase_function(nframes, *pos);
              },
              this);
        }
      }

      if(settings->sync_function.allocated())
      {
        this->sync_function = std::move(settings->sync_function);
        jack_set_sync_callback(
            client,
            [](jack_transport_state_t st, jack_position_t* pos, void* s) -> int {
              auto& self = (*(jack_engine*)s);
              return self.sync_function(st, pos);
            },
            this);
      }
    }

    activated = true;
  }

  ~jack_engine() override { stop(); }

  bool running() const override
  {
    if(!m_client)
      return false;
    return activated;
  }

  void stop() override
  {
    audio_engine::stop();

    if(m_client)
    {
      jack_client_t* client = *m_client;
      activated = false;
      // Deactivated: JACK calls process no more
      if(jack_deactivate(client) == 0)
        stop_received = true;
      for(auto port : this->input_ports)
        jack_port_unregister(client, port);
      for(auto port : this->output_ports)
        jack_port_unregister(client, port);
      m_client.reset();
    }
  }

private:
  void update_latencies() noexcept
  {
    if(!input_ports.empty())
    {
      jack_latency_range_t range{};
      jack_port_get_latency_range(input_ports[0], JackCaptureLatency, &range);
      this->effective_input_latency.store(int(range.max), std::memory_order_relaxed);
    }
    if(!output_ports.empty())
    {
      jack_latency_range_t range{};
      jack_port_get_latency_range(output_ports[0], JackPlaybackLatency, &range);
      this->effective_output_latency.store(int(range.max), std::memory_order_relaxed);
    }
  }

  // Called by JACK when the latencies of the graph change. A client with a
  // latency callback has to propagate the latencies through itself: every
  // input feeds every output without adding any, which is what JACK assumes
  // for a client without one.
  static void latency_callback(jack_latency_callback_mode_t mode, void* arg)
  {
    auto& self = *static_cast<jack_engine*>(arg);
    const auto& from
        = mode == JackCaptureLatency ? self.input_ports : self.output_ports;
    const auto& to = mode == JackCaptureLatency ? self.output_ports : self.input_ports;

    if(!from.empty())
    {
      jack_latency_range_t range{};
      jack_port_get_latency_range(from[0], mode, &range);
      for(std::size_t i = 1; i < from.size(); i++)
      {
        jack_latency_range_t r{};
        jack_port_get_latency_range(from[i], mode, &r);
        range.min = std::min(range.min, r.min);
        range.max = std::max(range.max, r.max);
      }
      for(auto port : to)
        jack_port_set_latency_range(port, mode, &range);
    }

    self.update_latencies();
  }

  static int
  clear_buffers(jack_engine& self, jack_nframes_t nframes, std::size_t outputs)
  {
    for(std::size_t i = 0; i < outputs; i++)
    {
      auto chan = (jack_default_audio_sample_t*)jack_port_get_buffer(
          self.output_ports[i], nframes);
      for(std::size_t j = 0; j < nframes; j++)
        chan[j] = 0.f;
    }

    return 0;
  }

  static int process(jack_nframes_t nframes, void* arg)
  {
    [[maybe_unused]]
    static const thread_local auto _
        = [] {
      ossia::set_thread_name("ossia audio 0");
      ossia::set_thread_pinned(thread_type::Audio, 0);
      return 0;
    }();

    auto& self = *static_cast<jack_engine*>(arg);
    // Warmed up by jack_thread_creator, except on Windows.
    if(ossia::warm_up_thread_allocator()) [[unlikely]]
      return clear_buffers(self, nframes, self.output_ports.size());

    self.tick_start();

    const auto inputs = self.input_ports.size();
    const auto outputs = self.output_ports.size();
    if(self.tick_skipped())
    {
      self.tick_clear();
      return clear_buffers(self, nframes, outputs);
    }

    auto float_input = (float**)alloca(sizeof(float*) * inputs);
    auto float_output = (float**)alloca(sizeof(float*) * outputs);
    for(std::size_t i = 0; i < inputs; i++)
    {
      float_input[i] = (jack_default_audio_sample_t*)jack_port_get_buffer(
          self.input_ports[i], nframes);
    }
    for(std::size_t i = 0; i < outputs; i++)
    {
      float_output[i] = (jack_default_audio_sample_t*)jack_port_get_buffer(
          self.output_ports[i], nframes);
    }

    // Transport
    jack_position_t pos{};
    std::optional<transport_status> st;
    std::optional<uint64_t> transport_frames;
    auto transport_state = jack_transport_query(self.m_client->client, &pos);
    if(self.transport != transport_mode::none)
    {
      switch(transport_state)
      {
        case JackTransportStopped:
          st = transport_status::stopped;
          break;
        case JackTransportStarting:
        default: // case JackTransportNetStarting:  because not yet supported
                 // in Debian
          st = transport_status::starting;
          break;
        case JackTransportRolling:
        case JackTransportLooping:
          st = transport_status::playing;
          break;
      }
      transport_frames = jack_nframes_t(pos.frame);
    }

    // std::cerr << pos.beats_per_minute << std::endl;

    // Actual execution
    ossia::audio_tick_state ts{
        float_input, float_output,    (int)inputs,      (int)outputs,
        nframes,     pos.usecs / 1e6, transport_frames, st};
    self.audio_tick(ts);

    self.tick_end();
    return 0;
  }

  std::shared_ptr<jack_client> m_client{};
  std::vector<jack_port_t*> input_ports;
  std::vector<jack_port_t*> output_ports;

  bool activated{};
  transport_mode transport{};
  transport_sync_function sync_function;
  transport_timebase_function timebase_function;
};
}

#endif
#endif
