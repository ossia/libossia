#pragma once
#include <ossia/detail/lockfree_queue.hpp>

#include <ossia_export.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace ossia
{

//! A block of planar audio frames written by one producer call.
struct audio_ring_chunk
{
  float* data{};
  int frames{};
  int64_t host_ns{};
  int64_t frame_index{};
  bool discontinuity{};

  float* channel(int c, int capacity) const noexcept { return data + c * capacity; }
};

/**
 * Single-producer single-consumer ring of planar float audio.
 *
 * Fixed-capacity chunks circulate between a free queue and a filled queue,
 * both ossia::spsc_queue pre-sized at allocation: writing and reading never
 * allocate nor lock. The two sides may use any block sizes.
 */
class OSSIA_EXPORT audio_ring
{
public:
  audio_ring() = default;
  audio_ring(const audio_ring&) = delete;
  audio_ring& operator=(const audio_ring&) = delete;
  ~audio_ring();

  //! Not real-time safe; neither side may be running.
  void allocate(int channels, int chunk_frames, int num_chunks);

  int channels() const noexcept { return m_channels; }
  int chunk_frames() const noexcept { return m_chunk_frames; }
  int capacity_frames() const noexcept { return m_chunk_frames * m_num_chunks; }

  //! Frames written and not yet read. Approximate from the other side.
  int64_t available() const noexcept
  {
    return std::max(m_queued.load(std::memory_order_acquire), int64_t{0});
  }

  //! Producer side: frames a single write can take without dropping.
  int writable_frames() const noexcept
  {
    return int(m_free.size_approx()) * m_chunk_frames;
  }

  //! Producer side. A null channel pointer writes silence.
  //! Returns the frames written; the rest is dropped and counted.
  int write(std::span<const float* const> channels, int frames, int64_t host_ns = 0);

  //! Producer side. src(chunk channel pointers, offset in the source, count)
  //! fills count frames of each channel.
  template <typename F>
  int write_with(int frames, int64_t host_ns, F&& fill)
  {
    int written = 0;
    while(written < frames)
    {
      audio_ring_chunk* c{};
      if(!m_free.try_dequeue(c))
      {
        m_dropped.fetch_add(frames - written, std::memory_order_relaxed);
        m_pending_discontinuity = true;
        break;
      }
      const int n = std::min(m_chunk_frames, frames - written);
      float* ptrs[max_channels];
      for(int ch = 0; ch < m_channels; ch++)
        ptrs[ch] = c->channel(ch, m_chunk_frames);
      fill(std::span<float* const>(ptrs, m_channels), written, n);
      c->frames = n;
      c->host_ns = host_ns;
      c->frame_index = m_write_index;
      c->discontinuity = m_pending_discontinuity;
      m_pending_discontinuity = false;
      m_write_index += n;
      m_filled.enqueue(c);
      m_queued.fetch_add(n, std::memory_order_release);
      written += n;
    }
    return written;
  }

  //! Consumer side. Reads up to frames into out; returns the frames read.
  //! discontinuity is set when data was dropped before what was read.
  int read(std::span<float* const> out, int frames, int offset = 0);

  //! Consumer side. Discards up to frames.
  int skip(int frames);

  //! Consumer side. Discards everything queued.
  void clear();

  //! Consumer side: whether data was dropped since the last call.
  bool take_discontinuity() noexcept
  {
    bool d = m_read_discontinuity;
    m_read_discontinuity = false;
    return d;
  }

  //! Consumer side: timestamp of the next frame to be read, if known.
  struct position
  {
    int64_t frame_index{};
    int64_t host_ns{};
    int offset{};
  };
  bool next_position(position& p) noexcept;

  //! Frames the producer could not write since allocation.
  uint64_t dropped_frames() const noexcept
  {
    return m_dropped.load(std::memory_order_relaxed);
  }

  static constexpr int max_channels = 256;

private:
  bool fetch_chunk() noexcept;
  void release_current() noexcept;

  std::unique_ptr<float[]> m_storage;
  std::vector<audio_ring_chunk> m_chunks;
  ossia::spsc_queue<audio_ring_chunk*> m_free;
  ossia::spsc_queue<audio_ring_chunk*> m_filled;

  int m_channels{};
  int m_chunk_frames{};
  int m_num_chunks{};

  alignas(64) std::atomic<int64_t> m_queued{};
  alignas(64) std::atomic<uint64_t> m_dropped{};

  // Producer only
  alignas(64) int64_t m_write_index{};
  bool m_pending_discontinuity{};

  // Consumer only
  alignas(64) audio_ring_chunk* m_current{};
  int m_current_offset{};
  bool m_read_discontinuity{};
};

}
