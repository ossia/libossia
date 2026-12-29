#include <ossia/dataflow/telemetry.hpp>
#include <ossia/math/safe_math.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace ossia::telemetry
{
void meter_levels::clear() noexcept
{
  const std::size_t n = std::min<std::size_t>(channels, max_meter_channels);
  std::fill_n(peak.begin(), n, 0.f);
  std::fill_n(sum_squares.begin(), n, 0.);
  std::fill_n(channel_frames.begin(), n, uint64_t(0));
  clipped.fill(0);
  channels = 0;
  ticks = 0;
  frames = 0;
}

namespace
{
// A channel that appears mid-way starts from silence.
void grow_to(meter_levels& m, std::size_t chans) noexcept
{
  chans = std::min(chans, max_meter_channels);
  for(std::size_t c = m.channels; c < chans; c++)
  {
    m.peak[c] = 0.f;
    m.sum_squares[c] = 0.;
    m.channel_frames[c] = 0;
  }
  m.channels = std::max<uint32_t>(m.channels, chans);
}
}

void meter_levels::merge(const meter_levels& other) noexcept
{
  grow_to(*this, other.channels);
  for(std::size_t c = 0; c < std::min<std::size_t>(other.channels, max_meter_channels);
      c++)
  {
    peak[c] = std::max(peak[c], other.peak[c]);
    sum_squares[c] += other.sum_squares[c];
    channel_frames[c] += other.channel_frames[c];
  }
  for(std::size_t i = 0; i < clipped.size(); i++)
    clipped[i] |= other.clipped[i];
  ticks += other.ticks;
  frames += other.frames;
}

void meter_levels::assign(const meter_levels& other) noexcept
{
  const std::size_t n = std::min<std::size_t>(other.channels, max_meter_channels);
  channels = other.channels;
  ticks = other.ticks;
  frames = other.frames;
  std::copy_n(other.peak.begin(), n, peak.begin());
  std::copy_n(other.sum_squares.begin(), n, sum_squares.begin());
  std::copy_n(other.channel_frames.begin(), n, channel_frames.begin());
  clipped = other.clipped;
}

namespace
{
template <typename Sample>
void accumulate_channel(
    meter_levels& m, std::size_t c, const Sample* samples, std::size_t n) noexcept
{
  // Several sums side by side, without a branch: the compiler vectorizes them
  // whatever the floating-point options. The finite samples are told apart by
  // their bits, which -ffast-math leaves alone.
  using bits = std::conditional_t<sizeof(Sample) == 8, uint64_t, uint32_t>;
  static constexpr bits magnitude = std::numeric_limits<bits>::max() >> 1;
  static constexpr bits largest
      = std::bit_cast<bits>(Sample(std::numeric_limits<float>::max()));
  static constexpr std::size_t lanes = 8;

  float p[lanes]{};
  double s[lanes]{};
  uint32_t clip[lanes]{};
  const auto add = [&](std::size_t l, const Sample& v) {
    const bool finite = (std::bit_cast<bits>(v) & magnitude) <= largest;
    const float x = finite ? std::abs(float(v)) : 0.f;
    p[l] = p[l] > x ? p[l] : x;
    s[l] += double(x) * x;
    clip[l] |= uint32_t(!finite) | uint32_t(x >= 1.f);
  };

  std::size_t i = 0;
  for(; i + lanes <= n; i += lanes)
    for(std::size_t l = 0; l < lanes; l++)
      add(l, samples[i + l]);
  for(; i < n; i++)
    add(i % lanes, samples[i]);

  for(std::size_t l = 1; l < lanes; l++)
  {
    p[0] = std::max(p[0], p[l]);
    s[0] += s[l];
    clip[0] |= clip[l];
  }
  m.peak[c] = std::max(m.peak[c], p[0]);
  m.sum_squares[c] += s[0];
  m.channel_frames[c] += n;
  if(clip[0])
    m.clipped[c / 32] |= 1u << (c % 32);
}
}

namespace
{
void accumulate_all(meter_levels& m, const auto& chans) noexcept
{
  grow_to(m, chans.size());
  std::size_t n = 0;
  for(std::size_t c = 0; c < m.channels && c < chans.size(); c++)
  {
    accumulate_channel(m, c, chans[c].data(), chans[c].size());
    n = std::max(n, std::size_t(chans[c].size()));
  }
  m.ticks++;
  m.frames += n;
}
}

void meter_levels::accumulate(const ossia::audio_vector& chans) noexcept
{
  accumulate_all(*this, chans);
}

void meter_levels::accumulate(std::span<const std::span<const float>> chans) noexcept
{
  accumulate_all(*this, chans);
}

void meter_levels::accumulate(
    const float* const* chans, int count, std::size_t n) noexcept
{
  grow_to(*this, std::max(count, 0));
  for(std::size_t c = 0; c < channels && c < std::size_t(count); c++)
    accumulate_channel(*this, c, chans[c], n);
  ticks++;
  frames += n;
}

void meter_levels::accumulate_silence(std::size_t count, std::size_t n) noexcept
{
  grow_to(*this, count);
  for(std::size_t c = 0; c < channels && c < count; c++)
    channel_frames[c] += n;
  ticks++;
  frames += n;
}

float meter_levels::rms(std::size_t chan) const noexcept
{
  if(chan >= channels || chan >= max_meter_channels || channel_frames[chan] == 0)
    return 0.f;
  return float(std::sqrt(sum_squares[chan] / double(channel_frames[chan])));
}

namespace
{
frame make_frame(std::size_t meters, std::size_t benches, std::size_t playheads)
{
  frame f;
  f.meters.resize(meters);
  f.benches.resize(benches);
  f.playheads.resize(playheads);
  return f;
}
}

arena::arena(
    std::size_t meter_capacity, std::size_t bench_capacity,
    std::size_t playhead_capacity)
    : m_sources(meter_capacity)
    , m_unread(meter_capacity)
    , m_delta(meter_capacity)
    , m_benchSources(bench_capacity)
    , m_benchUnread(bench_capacity)
    , m_benchDelta(bench_capacity)
    , m_playheadSources(playhead_capacity)
    , m_buffer{make_frame(meter_capacity, bench_capacity, playhead_capacity)}
{
}

arena::~arena() = default;

void arena::attach(
    std::size_t index, uint32_t generation, tap_kind kind,
    std::shared_ptr<meter_tap>& tap) noexcept
{
  if(index >= m_sources.size())
    return;

  auto& src = m_sources[index];
  std::swap(src.tap, tap);
  src.generation = generation;
  src.kind = src.tap ? kind : tap_kind::none;
  m_unread[index].generation = generation;
  m_unread[index].levels.clear();
}

void arena::attach_bench(
    std::size_t index, uint32_t generation, std::shared_ptr<bench_tap>& tap) noexcept
{
  if(index >= m_benchSources.size())
    return;

  auto& src = m_benchSources[index];
  std::swap(src.tap, tap);
  src.generation = generation;
  m_benchUnread[index].generation = generation;
  m_benchUnread[index].levels.clear();
}

void arena::attach_playhead(
    std::size_t index, uint32_t generation, std::shared_ptr<playhead_tap>& tap) noexcept
{
  if(index >= m_playheadSources.size())
    return;

  auto& src = m_playheadSources[index];
  std::swap(src.tap, tap);
  src.generation = generation;
}

void arena::detach_playhead(
    std::size_t index, uint32_t generation, std::shared_ptr<playhead_tap>& tap) noexcept
{
  if(index < m_playheadSources.size()
     && m_playheadSources[index].generation == generation)
    attach_playhead(index, 0, tap);
}

void arena::accumulate_hardware(const ossia::audio_tick_state& st) noexcept
{
  for(auto& src : m_sources)
  {
    switch(src.kind)
    {
      case tap_kind::hardware_inputs:
        src.tap->pending.accumulate(st.inputs, st.n_in, st.frames);
        break;
      case tap_kind::hardware_outputs:
        src.tap->pending.accumulate(st.outputs, st.n_out, st.frames);
        break;
      default:
        break;
    }
  }
}

void arena::tick(std::size_t frames, int sample_rate) noexcept
{
  m_frames += frames;
  m_frames_since_publish += frames;
  m_sample_rate = sample_rate;
  if(sample_rate > 0)
    m_ns_since_publish += 1e9 * double(frames) / sample_rate;
  if(m_frames_since_publish >= m_publish_interval.load(std::memory_order_relaxed))
    publish();
}

void arena::stage(bool with_unread) noexcept
{
  auto& f = m_buffer.write_buffer();
  for(std::size_t i = 0; i < m_benchSources.size(); i++)
  {
    auto& slot = f.benches[i];
    slot.generation = m_benchUnread[i].generation;
    slot.levels = with_unread ? m_benchUnread[i].levels : bench_levels{};
    slot.levels.merge(m_benchDelta[i]);
  }

  for(std::size_t i = 0; i < m_sources.size(); i++)
  {
    auto& slot = f.meters[i];
    slot.generation = m_unread[i].generation;
    if(with_unread)
    {
      slot.levels.assign(m_unread[i].levels);
      slot.levels.merge(m_delta[i]);
    }
    else
    {
      slot.levels.assign(m_delta[i]);
    }
  }

  for(std::size_t i = 0; i < m_playheadSources.size(); i++)
  {
    const auto& src = m_playheadSources[i];
    auto& slot = f.playheads[i];
    slot.generation = src.generation;
    slot.date = src.tap ? src.tap->date : 0;
    slot.running = src.tap && src.tap->running;
  }

  f.frames = m_frames;
  f.window_frames = (with_unread ? m_unreadFrames : 0) + m_frames_since_publish;
  f.window_ns = (with_unread ? m_unread_ns : 0.) + m_ns_since_publish;
  f.sample_rate = m_sample_rate;
}

void arena::publish() noexcept
{
  // What came since the previous publication.
  for(std::size_t i = 0; i < m_benchSources.size(); i++)
  {
    auto& d = m_benchDelta[i];
    d.clear();
    if(auto& tap = m_benchSources[i].tap)
    {
      d = tap->pending;
      tap->pending.clear();
    }
  }
  for(std::size_t i = 0; i < m_sources.size(); i++)
  {
    auto& d = m_delta[i];
    d.clear();
    if(auto& tap = m_sources[i].tap)
    {
      d.assign(tap->pending);
      tap->pending.clear();
    }
  }

  // A frame still waiting has not been read: this one replaces it, so it
  // carries what it had too. Whether it was read is only known for sure when
  // replacing it; if the interface took it meanwhile, only the new part goes.
  bool folded = false;
  if(m_buffer.has_new_data())
  {
    stage(true);
    folded = m_buffer.publish_if_unread();
  }
  if(!folded)
  {
    stage(false);
    m_buffer.publish();
  }

  // What the interface has not read yet, as of this frame.
  for(std::size_t i = 0; i < m_sources.size(); i++)
  {
    auto& acc = m_unread[i].levels;
    if(folded)
      acc.merge(m_delta[i]);
    else
      acc.assign(m_delta[i]);
  }
  for(std::size_t i = 0; i < m_benchSources.size(); i++)
  {
    auto& acc = m_benchUnread[i].levels;
    if(!folded)
      acc.clear();
    acc.merge(m_benchDelta[i]);
  }
  m_unreadFrames = (folded ? m_unreadFrames : 0) + m_frames_since_publish;
  m_unread_ns = (folded ? m_unread_ns : 0.) + m_ns_since_publish;
  m_frames_since_publish = 0;
  m_ns_since_publish = 0.;
}
}
