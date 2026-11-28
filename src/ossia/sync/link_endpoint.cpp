#include "link_endpoint.hpp"

#include <ossia/detail/config.hpp>

#include <ableton/LinkAudio.hpp>

#include <ossia/audio/audio_bridge.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>

namespace ossia::sync
{
struct link_session::impl
{
  ableton::LinkAudio link{120., "ossia score"};
  std::atomic<bool> channels_changed{};
  int64_t created_ns{host_now_ns()};
};

namespace
{
std::mutex g_session_mutex;
std::weak_ptr<link_session> g_session;

using us = std::chrono::microseconds;

//! Link's clock, at the steady_clock time `host_ns`
us link_time(const ableton::LinkAudio& link, int64_t host_ns) noexcept
{
  const auto link_now = link.clock().micros();
  const auto host_now = host_now_ns();
  return link_now + us{(host_ns - host_now) / 1000};
}

//! The steady_clock time of Link's `t`
int64_t host_time(const ableton::LinkAudio& link, us t) noexcept
{
  const auto link_now = link.clock().micros();
  return host_now_ns() + (t - link_now).count() * 1000;
}
}

link_session::link_session()
    : m_impl{std::make_unique<impl>()}
{
  auto i = m_impl.get();
  m_impl->link.setChannelsChangedCallback([i] { i->channels_changed = true; });
  m_impl->link.enable(true);
}

link_session::~link_session()
{
  m_impl->link.enable(false);
}

std::shared_ptr<link_session> link_session::instance()
{
  std::lock_guard lock{g_session_mutex};
  if(auto s = g_session.lock())
    return s;
  std::shared_ptr<link_session> s{new link_session};
  g_session = s;
  return s;
}

double link_session::tempo() const noexcept
{
  return m_impl->link.captureAppSessionState().tempo();
}

void link_session::set_tempo(double bpm) noexcept
{
  auto& link = m_impl->link;
  auto st = link.captureAppSessionState();
  st.setTempo(bpm, link.clock().micros());
  link.commitAppSessionState(st);
}

bool link_session::playing() const noexcept
{
  return m_impl->link.captureAppSessionState().isPlaying();
}

void link_session::set_playing(bool b, int64_t at_host_ns) noexcept
{
  auto& link = m_impl->link;
  auto st = link.captureAppSessionState();
  st.setIsPlaying(b, at_host_ns ? link_time(link, at_host_ns) : link.clock().micros());
  link.commitAppSessionState(st);
}

std::size_t link_session::peers() const noexcept
{
  return m_impl->link.numPeers();
}

double link_session::beat(double quantum) const noexcept
{
  auto& link = m_impl->link;
  return link.captureAppSessionState().beatAtTime(link.clock().micros(), quantum);
}

double link_session::phase(double quantum) const noexcept
{
  auto& link = m_impl->link;
  return link.captureAppSessionState().phaseAtTime(link.clock().micros(), quantum);
}

bool link_session::settled() const noexcept
{
  return host_now_ns() - m_impl->created_ns > 200'000'000;
}

void link_session::set_start_stop_sync(bool b) noexcept
{
  m_impl->link.enableStartStopSync(b);
}

link_endpoint::link_endpoint(std::shared_ptr<link_session> session, const link_options& opts)
    : m_session{std::move(session)}
    , m_opts{opts}
{
}

link_endpoint::~link_endpoint() = default;

void link_endpoint::audio_in(const ossia::audio_tick_state&, const tick_info& tick) noexcept
{
  if(!m_opts.receive)
    return;
  auto& link = m_session->m_impl->link;
  const auto st = link.captureAudioSessionState();
  // What is heard now was computed for a little later
  const int64_t heard_ns = tick.host_ns + int64_t(m_opts.latency_ms * 1e6);
  const auto t = link_time(link, heard_ns);

  const bool start_stop = link.isStartStopSyncEnabled();
  const bool playing = !start_stop || (st.isPlaying() && t >= st.timeForIsPlaying());
  if(start_stop && st.isPlaying() && !m_was_playing)
  {
    const auto at = host_time(link, st.timeForIsPlaying());
    if(at > tick.host_ns)
      m_scheduled.store(at - int64_t(m_opts.latency_ms * 1e6), std::memory_order_release);
  }
  m_was_playing = start_stop && st.isPlaying();

  source_sample s;
  s.valid = true;
  s.running = playing;
  s.domain = time_domain::quarters;
  s.position = st.beatAtTime(t, m_opts.quantum);
  s.tempo = st.tempo();
  s.host_ns = tick.host_ns;
  s.wrap = m_opts.quantum;
  publish(s);
}

void link_endpoint::send(
    const tick_info& tick, const timeline_state&, const timeline_state& after) noexcept
{
  if(!m_opts.send || !after.running)
    return;
  auto& link = m_session->m_impl->link;
  if(m_resend && m_session->settled())
  {
    m_resend = false;
    auto st = link.captureAudioSessionState();
    const auto t = link_time(link, tick.host_ns + int64_t(m_opts.latency_ms * 1e6));
    st.setTempo(after.tempo, t);
    st.requestBeatAtTime(after.quarters, t, m_opts.quantum);
    link.commitAudioSessionState(st);
    m_last_tempo_ns = tick.host_ns;
    return;
  }
  // Each change goes over the network: not more than 20 a second
  if(tick.host_ns - m_last_tempo_ns < 50'000'000)
    return;
  auto st = link.captureAudioSessionState();
  if(std::abs(st.tempo() - after.tempo) < 0.01)
    return;
  st.setTempo(after.tempo, link_time(link, tick.host_ns));
  link.commitAudioSessionState(st);
  m_last_tempo_ns = tick.host_ns;
}

void link_endpoint::transport(
    const tick_info& tick, transport_event ev, const timeline_state& at) noexcept
{
  if(!m_opts.send)
    return;
  auto& link = m_session->m_impl->link;
  auto st = link.captureAudioSessionState();
  const auto t = link_time(link, tick.host_ns + int64_t(m_opts.latency_ms * 1e6));
  const bool start_stop = link.isStartStopSyncEnabled();
  switch(ev)
  {
    case transport_event::started:
    case transport_event::located:
      st.setTempo(at.tempo, t);
      st.requestBeatAtTime(at.quarters, t, m_opts.quantum);
      if(start_stop && ev == transport_event::started)
        st.setIsPlaying(true, t);
      m_resend = !m_session->settled();
      break;
    case transport_event::stopped:
      if(start_stop)
        st.setIsPlaying(false, t);
      break;
  }
  link.commitAudioSessionState(st);
  m_last_tempo_ns = tick.host_ns;
}

namespace
{
std::string to_string(const ableton::link_audio::Id& id)
{
  std::string s;
  char buf[3];
  for(auto b : id)
  {
    std::snprintf(buf, 3, "%02x", b);
    s += buf;
  }
  return s;
}
}

void link_session::enable_audio(bool b) noexcept
{
  m_impl->link.enableLinkAudio(b);
}

std::vector<link_channel> link_session::channels() const
{
  std::vector<link_channel> res;
  for(const auto& c : m_impl->link.channels())
    res.push_back({to_string(c.id), c.name, c.peerName});
  return res;
}

bool link_session::take_channels_changed() noexcept
{
  return m_impl->channels_changed.exchange(false);
}

struct link_audio_receiver::impl
{
  std::shared_ptr<link_session> session;
  std::shared_ptr<audio_bridge> bridge;
  std::optional<ableton::LinkAudioSource> source;
  std::optional<decltype(ableton::LinkAudio::Channel::id)> channel;

  void subscribe()
  {
    source.emplace(session->m_impl->link, *channel,
                   [this](ableton::LinkAudioSource::BufferHandle h) { on_buffer(h); });
  }

  void on_buffer(const ableton::LinkAudioSource::BufferHandle& h)
  {
    const auto& info = h.info;
    if(info.numFrames == 0 || info.numChannels == 0 || info.numChannels > 2)
      return;
    if(started && info.count > last_count + 1)
      lost.fetch_add(info.count - last_count - 1, std::memory_order_relaxed);
    last_count = info.count;
    started = true;

    // Mono goes to both sides
    const auto frames = std::min<std::size_t>(info.numFrames, scratch.size() / 2);
    for(std::size_t f = 0; f < frames; f++)
    {
      const float l = h.samples[f * info.numChannels] / 32768.f;
      const float r
          = info.numChannels == 2 ? h.samples[f * info.numChannels + 1] / 32768.f : l;
      scratch[2 * f] = l;
      scratch[2 * f + 1] = r;
    }
    bridge->set_writer_rate(info.sampleRate);
    bridge->write_interleaved(scratch.data(), int(frames), 2);

    if(beat_delay_ns > 0)
    {
      auto& l = session->m_impl->link;
      const auto st = l.captureAppSessionState();
      if(const auto beat = info.beginBeats(st, quantum))
      {
        const int64_t at = host_time(l, st.timeAtBeat(*beat, quantum));
        const double d = double(host_now_ns() - at);
        lag = lags++ == 0 ? d : lag + 0.05 * (d - lag);
        bridge->request_target((double(beat_delay_ns) - lag) * 1e-9);
      }
    }
  }
  std::vector<float> scratch;
  uint64_t last_count{};
  std::atomic<uint64_t> lost{};
  bool started{};
  int64_t beat_delay_ns{};
  double quantum{4.};
  double lag{};
  uint64_t lags{};
};

link_audio_receiver::link_audio_receiver(
    std::shared_ptr<link_session> session, const std::string& channel_id,
    double engine_rate, int engine_max_block, double beat_delay_ms, double quantum)
    : m_impl{std::make_unique<impl>()}
{
  auto& link = session->m_impl->link;
  m_impl->session = session;
  for(const auto& c : link.channels())
  {
    if(to_string(c.id) != channel_id)
      continue;
    auto bridge = std::make_shared<audio_bridge>();
    audio_bridge_config conf;
    if(beat_delay_ms > 0.)
    {
      conf.mode = audio_bridge_mode::fixed;
      conf.latency_ms = beat_delay_ms;
      conf.max_latency_ms = std::max(250., 2. * beat_delay_ms);
    }
    bridge->prepare(2, 48000., engine_rate, 1024, engine_max_block, conf);
    m_impl->beat_delay_ns = int64_t(beat_delay_ms * 1e6);
    m_impl->quantum = quantum;
    m_impl->bridge = bridge;
    m_impl->scratch.resize(8192 * 2);
    m_impl->channel = c.id;
    m_impl->subscribe();
    break;
  }
}

link_audio_receiver::~link_audio_receiver()
{
  m_impl->source.reset();
}

const std::shared_ptr<audio_bridge>& link_audio_receiver::bridge() const noexcept
{
  return m_impl->bridge;
}

uint64_t link_audio_receiver::lost() const noexcept
{
  return m_impl->lost.load(std::memory_order_relaxed);
}

struct link_audio_sender::impl
{
  std::shared_ptr<link_session> session;
  std::optional<ableton::LinkAudioSink> sink;
  int channels{};
};

link_audio_sender::link_audio_sender(
    std::shared_ptr<link_session> session, const std::string& name, int channels,
    int max_frames)
    : m_impl{std::make_unique<impl>()}
{
  m_impl->session = session;
  m_impl->channels = std::clamp(channels, 1, 2);
  m_impl->sink.emplace(
      session->m_impl->link, name, std::size_t(max_frames) * m_impl->channels);
}

link_audio_sender::~link_audio_sender()
{
  m_impl->sink.reset();
}

void link_audio_sender::send(
    std::span<float* const> chans, int frames, double rate, double quantum,
    double latency) noexcept
{
  auto& i = *m_impl;
  if(!i.sink || frames <= 0 || chans.empty())
    return;
  auto& link = i.session->m_impl->link;
  ableton::LinkAudioSink::BufferHandle h{*i.sink};
  if(!h)
    return;
  const int nch = i.channels;
  frames = std::min<int>(frames, int(h.maxNumSamples / nch));
  for(int f = 0; f < frames; f++)
    for(int c = 0; c < nch; c++)
    {
      const float* src = chans[std::min<std::size_t>(c, chans.size() - 1)];
      const float v = std::clamp(src[f], -1.f, 1.f);
      h.samples[f * nch + c] = int16_t(std::lrint(v * 32767.f));
    }
  const auto st = link.captureAudioSessionState();
  const auto begin = link.clock().micros() + us{int64_t(latency * 1e6)};
  h.commit(
      st, st.beatAtTime(begin, quantum), quantum, std::size_t(frames), std::size_t(nch),
      uint32_t(rate));
}

void link_endpoint::share_tempo(const tick_info& tick, double bpm) noexcept
{
  if(bpm < 20. || bpm > 999.)
    return;
  auto& link = m_session->m_impl->link;
  auto st = link.captureAudioSessionState();
  st.setTempo(bpm, link_time(link, tick.host_ns));
  link.commitAudioSessionState(st);
}

void link_endpoint::share_running(const tick_info& tick, bool running) noexcept
{
  auto& link = m_session->m_impl->link;
  if(!link.isStartStopSyncEnabled())
    return;
  auto st = link.captureAudioSessionState();
  if(st.isPlaying() == running)
    return;
  st.setIsPlaying(running, link_time(link, tick.host_ns));
  link.commitAudioSessionState(st);
}

int64_t link_endpoint::take_scheduled_start() noexcept
{
  return m_scheduled.exchange(0, std::memory_order_acq_rel);
}
}
