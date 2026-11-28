#include "audio_ring.hpp"

#include <algorithm>
#include <cstring>

namespace ossia
{

audio_ring::~audio_ring() = default;

void audio_ring::allocate(int channels, int chunk_frames, int num_chunks)
{
  channels = std::clamp(channels, 0, max_channels);
  chunk_frames = std::max(chunk_frames, 1);
  num_chunks = std::max(num_chunks, 2);

  m_channels = channels;
  m_chunk_frames = chunk_frames;
  m_num_chunks = num_chunks;

  const std::size_t per_chunk = std::size_t(std::max(channels, 1)) * chunk_frames;
  m_storage = std::make_unique<float[]>(per_chunk * num_chunks);
  std::fill_n(m_storage.get(), per_chunk * num_chunks, 0.f);

  m_chunks.assign(num_chunks, audio_ring_chunk{});
  m_free = ossia::spsc_queue<audio_ring_chunk*>(num_chunks);
  m_filled = ossia::spsc_queue<audio_ring_chunk*>(num_chunks);
  for(int i = 0; i < num_chunks; i++)
  {
    m_chunks[i].data = m_storage.get() + i * per_chunk;
    m_free.enqueue(&m_chunks[i]);
  }

  m_queued.store(0, std::memory_order_relaxed);
  m_dropped.store(0, std::memory_order_relaxed);
  m_write_index = 0;
  m_pending_discontinuity = false;
  m_current = nullptr;
  m_current_offset = 0;
  m_read_discontinuity = false;
}

int audio_ring::write(std::span<const float* const> src, int frames, int64_t host_ns)
{
  const int nch = m_channels;
  return write_with(
      frames, host_ns, [&](std::span<float* const> dst, int offset, int count) {
    for(int ch = 0; ch < nch; ch++)
    {
      const float* in = ch < (int)src.size() ? src[ch] : nullptr;
      if(in)
        std::memcpy(dst[ch], in + offset, sizeof(float) * count);
      else
        std::fill_n(dst[ch], count, 0.f);
    }
  });
}

bool audio_ring::fetch_chunk() noexcept
{
  if(m_current)
    return true;
  if(!m_filled.try_dequeue(m_current))
  {
    m_current = nullptr;
    return false;
  }
  m_current_offset = 0;
  if(m_current->discontinuity)
    m_read_discontinuity = true;
  return true;
}

void audio_ring::release_current() noexcept
{
  m_current->frames = 0;
  m_free.enqueue(m_current);
  m_current = nullptr;
  m_current_offset = 0;
}

int audio_ring::read(std::span<float* const> out, int frames, int offset)
{
  int done = 0;
  while(done < frames && fetch_chunk())
  {
    const int n = std::min(frames - done, m_current->frames - m_current_offset);
    for(int ch = 0; ch < (int)out.size(); ch++)
    {
      if(!out[ch])
        continue;
      if(ch < m_channels)
        std::memcpy(
            out[ch] + offset + done,
            m_current->channel(ch, m_chunk_frames) + m_current_offset,
            sizeof(float) * n);
      else
        std::fill_n(out[ch] + offset + done, n, 0.f);
    }
    m_current_offset += n;
    done += n;
    m_queued.fetch_sub(n, std::memory_order_release);
    if(m_current_offset >= m_current->frames)
      release_current();
  }
  return done;
}

int audio_ring::skip(int frames)
{
  int done = 0;
  while(done < frames && fetch_chunk())
  {
    const int n = std::min(frames - done, m_current->frames - m_current_offset);
    m_current_offset += n;
    done += n;
    m_queued.fetch_sub(n, std::memory_order_release);
    if(m_current_offset >= m_current->frames)
      release_current();
  }
  return done;
}

void audio_ring::clear()
{
  while(fetch_chunk())
  {
    m_queued.fetch_sub(m_current->frames - m_current_offset, std::memory_order_release);
    release_current();
  }
}

bool audio_ring::next_position(position& p) noexcept
{
  if(!fetch_chunk())
    return false;
  p.frame_index = m_current->frame_index + m_current_offset;
  p.host_ns = m_current->host_ns;
  p.offset = m_current_offset;
  return true;
}

}
