#include "audio_bridge.hpp"

#include <ossia-config.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
#include <samplerate.h>
#endif

namespace ossia
{
namespace
{
constexpr int fade_frames = 64;
constexpr int pull_frames = 64;
constexpr int ring_chunk_frames = 64;
constexpr double controller_omega = 0.15;
constexpr double controller_kp = 2. * controller_omega;
constexpr double controller_ki = controller_omega * controller_omega;
constexpr double max_correction = 0.005;
constexpr double fill_time_constant = 1.0;
constexpr double shrink_period = 30.;
constexpr double minimum_margin = 0.001;
}

struct audio_bridge::resampler
{
  audio_ring& ring;
  int channels{};
  int max_in{};
  std::vector<float> planar_in;
  std::vector<float> interleaved_in;
  std::vector<float> interleaved_out;
  bool starved{};

#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
  SRC_STATE* state{};

  static long callback(void* self_ptr, float** data)
  {
    auto& self = *static_cast<resampler*>(self_ptr);
    const int nch = std::max(self.channels, 1);
    float* ptrs[audio_ring::max_channels];
    for(int c = 0; c < self.channels; c++)
      ptrs[c] = self.planar_in.data() + c * self.max_in;
    const int n = self.ring.read(
        std::span<float* const>(ptrs, self.channels), std::min(self.max_in, pull_frames));
    if(n == 0)
    {
      self.starved = true;
      *data = self.interleaved_in.data();
      return 0;
    }
    for(int i = 0; i < n; i++)
      for(int c = 0; c < self.channels; c++)
        self.interleaved_in[i * nch + c] = ptrs[c][i];
    *data = self.interleaved_in.data();
    return n;
  }
#else
  double phase{};
  std::vector<float> last;
  std::vector<float> next;
  bool have_next{};
#endif

  resampler(audio_ring& r, int nch, int max_out, audio_bridge_quality q)
      : ring{r}
      , channels{nch}
      , max_in{std::max(r.chunk_frames(), 64)}
  {
    planar_in.resize(std::size_t(std::max(nch, 1)) * max_in);
    interleaved_in.resize(std::size_t(std::max(nch, 1)) * max_in);
    interleaved_out.resize(std::size_t(std::max(nch, 1)) * std::max(max_out, 1));
#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
    int type = SRC_SINC_FASTEST;
    switch(q)
    {
      case audio_bridge_quality::linear:
        type = SRC_LINEAR;
        break;
      case audio_bridge_quality::fastest:
        type = SRC_SINC_FASTEST;
        break;
      case audio_bridge_quality::medium:
        type = SRC_SINC_MEDIUM_QUALITY;
        break;
      case audio_bridge_quality::best:
        type = SRC_SINC_BEST_QUALITY;
        break;
    }
    int err{};
    state = src_callback_new(&resampler::callback, type, std::max(nch, 1), &err, this);
#else
    last.assign(std::max(nch, 1), 0.f);
    next.assign(std::max(nch, 1), 0.f);
#endif
  }

  ~resampler()
  {
#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
    if(state)
      src_delete(state);
#endif
  }

  void reset()
  {
    starved = false;
#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
    if(state)
      src_reset(state);
#else
    phase = 0.;
    have_next = false;
    std::fill(last.begin(), last.end(), 0.f);
#endif
  }

  int process(std::span<float* const> out, int frames, double ratio)
  {
    starved = false;
    const int nch = std::max(channels, 1);
#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
    if(!state)
      return 0;
    ratio = std::clamp(ratio, 1. / 256., 256.);
    const long got = src_callback_read(state, ratio, frames, interleaved_out.data());
    const int n = got > 0 ? int(got) : 0;
    for(int c = 0; c < (int)out.size(); c++)
    {
      if(!out[c])
        continue;
      if(c < channels)
        for(int i = 0; i < n; i++)
          out[c][i] = interleaved_out[i * nch + c];
      else
        std::fill_n(out[c], n, 0.f);
    }
    return n;
#else
    const double step = 1. / ratio;
    int n = 0;
    for(; n < frames; n++)
    {
      while(!have_next || phase >= 1.)
      {
        float tmp[audio_ring::max_channels];
        float* ptrs[audio_ring::max_channels];
        for(int c = 0; c < channels; c++)
          ptrs[c] = &tmp[c];
        if(ring.read(std::span<float* const>(ptrs, channels), 1) == 0)
        {
          starved = true;
          return n;
        }
        if(have_next)
        {
          last = next;
          phase -= 1.;
        }
        for(int c = 0; c < channels; c++)
          next[c] = tmp[c];
        have_next = true;
      }
      for(int c = 0; c < (int)out.size(); c++)
        if(out[c])
          out[c][n] = c < channels ? float(last[c] + (next[c] - last[c]) * phase) : 0.f;
      phase += step;
    }
    return n;
#endif
  }
};

audio_bridge::audio_bridge() = default;
audio_bridge::~audio_bridge() = default;

void audio_bridge::prepare(
    int channels, double writer_rate, double reader_rate, int max_writer_block,
    int max_reader_block, const audio_bridge_config& conf)
{
  m_conf = conf;
  writer_rate = writer_rate > 0. ? writer_rate : 48000.;
  m_writer_rate.store(writer_rate, std::memory_order_relaxed);
  m_reader_writer_rate = writer_rate;
  m_reader_rate = reader_rate > 0. ? reader_rate : 48000.;
  m_nominal = m_reader_rate / writer_rate;
  max_writer_block = std::max(max_writer_block, 1);
  max_reader_block = std::max(max_reader_block, 1);
  m_max_reader_block = max_reader_block;
  m_max_writer_block.store(0, std::memory_order_relaxed);
  m_seen_reader_block = 0;
  m_floor_writer_block = 0;
  m_floor_reader_block = 0;

  const double max_latency
      = std::max(m_conf.max_latency_ms, m_conf.latency_ms) / 1000.;
  const int reader_in_writer_frames
      = int(std::ceil(max_reader_block / m_nominal)) + 8;
  const int capacity = int(std::ceil(max_latency * writer_rate)) * 2
                       + 4 * (max_writer_block + reader_in_writer_frames);

  m_ring.allocate(channels, ring_chunk_frames, 2 * capacity / ring_chunk_frames + 8);

  m_bypass = can_bypass();
  m_src = std::make_unique<resampler>(m_ring, channels, max_reader_block, m_conf.quality);
  m_pump.assign(std::min(channels, audio_ring::max_channels), std::vector<float>(max_reader_block));

  m_floor = minimum_margin;
  switch(m_conf.mode)
  {
    case audio_bridge_mode::automatic:
      m_target = std::max(m_floor * 1.5, 0.005);
      break;
    case audio_bridge_mode::fixed:
    case audio_bridge_mode::locked:
      m_target = std::max(m_conf.latency_ms / 1000., m_floor);
      break;
    case audio_bridge_mode::back_pressure:
      m_target = 0.;
      break;
  }
  m_target = std::min(m_target, max_latency);

  m_stats.underruns = 0;
  m_stats.overruns = 0;
  m_stats.resyncs = 0;
  m_stats.ratio_ppm = 0.f;
  m_stats.target_ms = float(m_target * 1000.);
  m_stats.latency_ms = 0.f;
  m_stats.running = false;

  m_u = 0.;
  m_integral = 0.;
  m_fill_init = false;
  m_fill_avg = 0.;
  m_since_event = 0.;
  m_window = 0.;
  m_window_min = 1e9;
  start_prefill();
}

void audio_bridge::note_writer_block(int frames) noexcept
{
  int cur = m_max_writer_block.load(std::memory_order_relaxed);
  while(frames > cur
        && !m_max_writer_block.compare_exchange_weak(cur, frames, std::memory_order_relaxed))
    ;
}

int audio_bridge::write(std::span<const float* const> ch, int frames, int64_t host_ns)
{
  note_writer_block(frames);
  const uint64_t before = m_ring.dropped_frames();
  const int n = m_ring.write(ch, frames, host_ns);
  if(m_ring.dropped_frames() != before)
    m_stats.overruns.fetch_add(1, std::memory_order_relaxed);
  return n;
}

int audio_bridge::write(
    std::span<const double* const> src, int frames, double gain, int64_t host_ns)
{
  note_writer_block(frames);
  const int nch = m_ring.channels();
  const uint64_t before = m_ring.dropped_frames();
  const int n = m_ring.write_with(
      frames, host_ns, [&](std::span<float* const> dst, int offset, int count) {
    for(int c = 0; c < nch; c++)
    {
      const double* in = c < (int)src.size() ? src[c] : nullptr;
      if(in)
        for(int i = 0; i < count; i++)
          dst[c][i] = float(in[offset + i] * gain);
      else
        std::fill_n(dst[c], count, 0.f);
    }
  });
  if(m_ring.dropped_frames() != before)
    m_stats.overruns.fetch_add(1, std::memory_order_relaxed);
  return n;
}

int audio_bridge::write_interleaved(
    const float* data, int frames, int data_channels, int64_t host_ns)
{
  note_writer_block(frames);
  const int nch = m_ring.channels();
  const uint64_t before = m_ring.dropped_frames();
  const int n = m_ring.write_with(
      frames, host_ns, [&](std::span<float* const> dst, int offset, int count) {
    for(int c = 0; c < nch; c++)
    {
      if(c < data_channels)
        for(int i = 0; i < count; i++)
          dst[c][i] = data[(offset + i) * data_channels + c];
      else
        std::fill_n(dst[c], count, 0.f);
    }
  });
  if(m_ring.dropped_frames() != before)
    m_stats.overruns.fetch_add(1, std::memory_order_relaxed);
  return n;
}

int audio_bridge::write_interleaved(
    const int16_t* data, int frames, int data_channels, int64_t host_ns)
{
  note_writer_block(frames);
  const int nch = m_ring.channels();
  const uint64_t before = m_ring.dropped_frames();
  const int n = m_ring.write_with(
      frames, host_ns, [&](std::span<float* const> dst, int offset, int count) {
    for(int c = 0; c < nch; c++)
    {
      if(c < data_channels)
        for(int i = 0; i < count; i++)
          dst[c][i] = data[(offset + i) * data_channels + c] * (1.f / 32768.f);
      else
        std::fill_n(dst[c], count, 0.f);
    }
  });
  if(m_ring.dropped_frames() != before)
    m_stats.overruns.fetch_add(1, std::memory_order_relaxed);
  return n;
}

int audio_bridge::writable_frames() const noexcept
{
  return m_ring.writable_frames();
}

double audio_bridge::buffered_seconds() const noexcept
{
  return m_ring.available() / m_reader_writer_rate;
}

void audio_bridge::start_prefill() noexcept
{
  m_prefilling = m_conf.mode != audio_bridge_mode::back_pressure;
  m_fade_in = m_prefilling;
  if(m_src)
    m_src->reset();
  m_stats.running.store(!m_prefilling, std::memory_order_relaxed);
}

void audio_bridge::reset()
{
  m_ring.clear();
  m_ring.take_discontinuity();
  m_integral = 0.;
  m_u = 0.;
  m_fill_init = false;
  start_prefill();
}

void audio_bridge::update_controller(double dt) noexcept
{
  const double fill = buffered_seconds();
  if(!m_fill_init)
  {
    m_fill_avg = fill;
    m_fill_init = true;
  }
  else
  {
    const double a = 1. - std::exp(-dt / fill_time_constant);
    m_fill_avg += a * (fill - m_fill_avg);
  }
  m_stats.latency_ms.store(float(m_fill_avg * 1000.), std::memory_order_relaxed);

  if(m_conf.mode != audio_bridge_mode::automatic && m_conf.mode != audio_bridge_mode::fixed)
    return;

  const double e = m_fill_avg - m_target;
  const double u = controller_kp * e + controller_ki * m_integral;
  const double clamped = std::clamp(u, -max_correction, max_correction);
  if(clamped == u || (u > 0. && e < 0.) || (u < 0. && e > 0.))
    m_integral += e * dt;
  m_u = clamped;
  m_stats.ratio_ppm.store(float(m_u * 1e6), std::memory_order_relaxed);

  if(m_conf.mode == audio_bridge_mode::automatic)
  {
    m_since_event += dt;
    m_window += dt;
    m_window_min = std::min(m_window_min, fill);
    if(m_window >= shrink_period)
    {
      if(m_since_event >= shrink_period && m_window_min > 0.5 * m_target
         && m_target > m_floor)
      {
        m_target = std::max(m_floor, m_target * 0.95);
        m_stats.target_ms.store(float(m_target * 1000.), std::memory_order_relaxed);
      }
      m_window = 0.;
      m_window_min = 1e9;
    }
  }
}

int audio_bridge::produce(std::span<float* const> out, int frames) noexcept
{
  if(m_bypass)
    return m_ring.read(out, frames);
  return m_src->process(out, frames, m_nominal / (1. + m_u));
}

void audio_bridge::read(std::span<float* const> out, int frames)
{
  if(frames <= 0)
    return;
  if(const double t = m_requested_target.exchange(-1., std::memory_order_relaxed); t >= 0.)
  {
    const double max_latency = std::max(m_conf.max_latency_ms, m_conf.latency_ms) / 1000.;
    m_target = std::clamp(t, m_floor, std::max(m_floor, max_latency));
    m_stats.target_ms.store(float(m_target * 1000.), std::memory_order_relaxed);
  }
  if(!m_src)
  {
    for(auto p : out)
      if(p)
        std::fill_n(p, frames, 0.f);
    return;
  }
  m_seen_reader_block = std::max(m_seen_reader_block, std::min(frames, m_max_reader_block));
  if(frames <= m_max_reader_block)
  {
    read_block(out, frames);
    return;
  }
  float* ptrs[audio_ring::max_channels];
  const int nch = std::min((int)out.size(), audio_ring::max_channels);
  for(int done = 0; done < frames;)
  {
    const int n = std::min(m_max_reader_block, frames - done);
    for(int c = 0; c < nch; c++)
      ptrs[c] = out[c] ? out[c] + done : nullptr;
    read_block(std::span<float* const>(ptrs, nch), n);
    done += n;
  }
}

void audio_bridge::set_reader_rate(double rate) noexcept
{
  if(rate <= 0. || rate == m_reader_rate)
    return;
  m_reader_rate = rate;
  m_nominal = m_reader_rate / m_reader_writer_rate;
  m_bypass = can_bypass();
  if(m_src)
    m_src->reset();
  m_fade_in = m_conf.mode != audio_bridge_mode::back_pressure;
}

bool audio_bridge::can_bypass() const noexcept
{
  return m_reader_writer_rate == m_reader_rate
         && (m_conf.mode == audio_bridge_mode::locked
             || m_conf.mode == audio_bridge_mode::back_pressure);
}

void audio_bridge::pump(int frames) noexcept
{
  frames = std::clamp(frames, 0, m_max_reader_block);
  if(frames <= 0 || m_pump.empty())
    return;
  float* ptrs[audio_ring::max_channels];
  const int nch = int(m_pump.size());
  for(int c = 0; c < nch; c++)
    ptrs[c] = m_pump[c].data();
  read(std::span<float* const>(ptrs, nch), frames);
  if(auto t = tap())
    t->input(
        std::span<const float* const>(ptrs, nch), frames,
        buffered_seconds() + frames / m_reader_rate);
}

void audio_bridge::update_floor() noexcept
{
  const int w = m_max_writer_block.load(std::memory_order_relaxed);
  if(w == m_floor_writer_block && m_seen_reader_block == m_floor_reader_block)
    return;
  m_floor_writer_block = w;
  m_floor_reader_block = m_seen_reader_block;
  const double floor
      = (w + std::ceil(m_seen_reader_block / m_nominal) + 8.) / m_reader_writer_rate
        + minimum_margin;
  if(floor <= m_floor)
    return;
  m_floor = floor;
  const double max_latency = std::max(m_conf.max_latency_ms, m_conf.latency_ms) / 1000.;
  switch(m_conf.mode)
  {
    case audio_bridge_mode::automatic:
      m_target = std::max(m_target, m_floor * 1.5);
      break;
    case audio_bridge_mode::fixed:
    case audio_bridge_mode::locked:
      m_target = std::max(m_target, m_floor);
      break;
    case audio_bridge_mode::back_pressure:
      return;
  }
  m_target = std::min(m_target, std::max(max_latency, m_floor));
  m_stats.target_ms.store(float(m_target * 1000.), std::memory_order_relaxed);
}

void audio_bridge::read_block(std::span<float* const> out, int frames)
{
  if(const double wr = m_writer_rate.load(std::memory_order_relaxed);
     wr != m_reader_writer_rate)
  {
    m_reader_writer_rate = wr;
    m_nominal = m_reader_rate / wr;
    m_bypass = can_bypass();
    m_src->reset();
    m_fade_in = m_conf.mode != audio_bridge_mode::back_pressure;
  }
  const double dt = frames / m_reader_rate;
  update_floor();

  if(m_ring.take_discontinuity() && m_conf.mode != audio_bridge_mode::back_pressure)
  {
    m_stats.resyncs.fetch_add(1, std::memory_order_relaxed);
    m_fade_in = true;
  }

  if(m_prefilling)
  {
    if(buffered_seconds() >= m_target)
    {
      m_prefilling = false;
      m_fill_init = false;
      m_stats.running.store(true, std::memory_order_relaxed);
    }
    else
    {
      for(auto p : out)
        if(p)
          std::fill_n(p, frames, 0.f);
      return;
    }
  }

  if(m_conf.mode != audio_bridge_mode::back_pressure)
  {
    const double excess = buffered_seconds() - m_target;
    if(excess > std::max(m_target, 0.02))
    {
      m_ring.skip(int(excess * m_reader_writer_rate));
      m_src->reset();
      m_fill_init = false;
      m_fade_in = true;
      m_since_event = 0.;
      m_stats.resyncs.fetch_add(1, std::memory_order_relaxed);
    }
  }

  update_controller(dt);

  const int got = produce(out, frames);
  if(m_fade_in && got > 0)
  {
    const int n = std::min(got, fade_frames);
    for(auto p : out)
      if(p)
        for(int i = 0; i < n; i++)
          p[i] *= float(i) / n;
    m_fade_in = false;
  }

  if(got < frames || (!m_bypass && m_src->starved))
  {
    const int n = std::min(got, fade_frames);
    for(auto p : out)
    {
      if(!p)
        continue;
      for(int i = 0; i < n; i++)
        p[got - n + i] *= float(n - i) / n;
      std::fill_n(p + got, frames - got, 0.f);
    }
    m_stats.underruns.fetch_add(1, std::memory_order_relaxed);
    m_since_event = 0.;
    if(m_conf.mode == audio_bridge_mode::automatic)
    {
      const double max_latency
          = std::max(m_conf.max_latency_ms, m_conf.latency_ms) / 1000.;
      m_target = std::min(max_latency, m_target * 1.5);
      m_stats.target_ms.store(float(m_target * 1000.), std::memory_order_relaxed);
    }
    start_prefill();
  }
}

}
