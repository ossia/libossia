#pragma once
#include <concurrentqueue.h>

#include <boost/asio/buffer.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ossia::net::detail
{
struct ws_frame
{
  std::atomic<ws_frame*> next{};
  ws_frame* all_prev{};
  ws_frame* all_next{};
  bool listed{};
  std::string data;
  std::size_t cost{};
  std::size_t kept{};
  std::uint64_t tag{};
};

//! Frames handed from any thread to the one strand that writes them, in the
//! order of their push(). push() takes a frame from a free list and never
//! waits or locks; it allocates only while more than `prealloc` frames are in
//! flight, or for a payload larger than the room its frame kept, and fails
//! beyond `max_frames`. A frame enters the consumer's list of all frames when
//! the consumer first takes it. Only the consumer grows the free list, and
//! its blocks are recycled, never freed: push() neither allocates nor frees
//! for it. A frame keeps the capacity of the largest data it carried, up to
//! max_kept_capacity, while all the frames keep at most max_kept_bytes beyond
//! their first reserve. Past keep_frames free frames, the consumer frees the
//! frames it recycles. A frame costs its payload and frame_overhead bytes,
//! which the limits of its users count.
class ws_send_queue
{
public:
  static constexpr std::size_t frame_reserve = 128;
  static constexpr std::size_t max_kept_capacity = 64 * 1024;
  static constexpr std::size_t max_kept_bytes = 1024 * 1024;
  static constexpr std::size_t keep_frames = 4096;
  static constexpr std::size_t frame_overhead = 256;

  ws_send_queue(std::size_t prealloc, std::size_t max_frames)
      : m_max_frames{max_frames}
  {
    prealloc = std::min(prealloc, max_frames);
    for(std::size_t i = 0; i < prealloc; i++)
    {
      auto* f = make_frame();
      list(f);
      m_free.enqueue(f);
    }
    m_frames.store(prealloc, std::memory_order_relaxed);
    m_free_frames.store(prealloc, std::memory_order_relaxed);
  }

  ~ws_send_queue()
  {
    // The frames pushed and never taken enter the list here
    while(pop())
      ;
    for(ws_frame* f = m_all; f;)
      delete std::exchange(f, f->all_next);
  }

  ws_send_queue(const ws_send_queue&) = delete;
  ws_send_queue& operator=(const ws_send_queue&) = delete;

  //! Any thread; false when max_frames frames are queued or being written
  bool push(std::string_view header, std::string_view payload, std::uint64_t tag = 0)
  {
    ws_frame* f{};
    if(m_free.try_dequeue(f))
    {
      m_free_frames.fetch_sub(1, std::memory_order_relaxed);
    }
    else
    {
      if(m_frames.fetch_add(1, std::memory_order_relaxed) >= m_max_frames)
      {
        m_frames.fetch_sub(1, std::memory_order_relaxed);
        return false;
      }
      f = make_frame();
    }
    f->data.assign(header);
    f->data.append(payload);
    f->cost = payload.size() + frame_overhead;
    f->tag = tag;
    f->next.store(nullptr, std::memory_order_relaxed);
    m_head.exchange(f, std::memory_order_acq_rel)->next.store(f, std::memory_order_release);
    return true;
  }

  //! Consumer only: the oldest complete frame, nullptr if there is none yet.
  //! A push() under way hides the frames pushed after it until it ends.
  ws_frame* pop() noexcept
  {
    ws_frame* tail = m_tail;
    ws_frame* next = tail->next.load(std::memory_order_acquire);
    if(tail == &m_stub)
    {
      if(!next)
        return nullptr;
      m_tail = tail = next;
      next = next->next.load(std::memory_order_acquire);
    }
    if(next)
    {
      m_tail = next;
      return entered(tail);
    }
    if(tail != m_head.load(std::memory_order_acquire))
      return nullptr;
    m_stub.next.store(nullptr, std::memory_order_relaxed);
    m_head.exchange(&m_stub, std::memory_order_acq_rel)
        ->next.store(&m_stub, std::memory_order_release);
    next = tail->next.load(std::memory_order_acquire);
    if(next)
    {
      m_tail = next;
      return entered(tail);
    }
    return nullptr;
  }

  //! Consumer only
  void recycle(ws_frame* f)
  {
    m_kept -= f->kept;
    f->kept = 0;
    if(m_free_frames.load(std::memory_order_relaxed) >= keep_frames)
    {
      destroy_frame(f);
      return;
    }
    f->data.clear();
    const std::size_t cap = f->data.capacity();
    if(cap > 2 * frame_reserve)
    {
      if(cap > max_kept_capacity || m_kept + cap > max_kept_bytes)
      {
        std::string{}.swap(f->data);
        f->data.reserve(frame_reserve);
      }
      else
      {
        f->kept = cap;
        m_kept += cap;
      }
    }
    m_free_frames.fetch_add(1, std::memory_order_relaxed);
    m_free.enqueue(std::move(f));
  }

  //! Consumer only
  std::size_t kept_bytes() const noexcept { return m_kept; }

  //! Frames allocated, free or in flight
  std::size_t frames() const noexcept { return m_frames.load(std::memory_order_relaxed); }

  //! Consumer only; the cost of the frames dropped
  std::size_t drop_all()
  {
    std::size_t n = 0;
    while(ws_frame* f = pop())
    {
      n += f->cost;
      recycle(f);
    }
    return n;
  }

private:
  //! Any thread; the frame is in no list until the consumer takes it
  ws_frame* make_frame()
  {
    auto* f = new ws_frame;
    f->data.reserve(frame_reserve);
    return f;
  }

  //! Consumer only
  void list(ws_frame* f) noexcept
  {
    f->listed = true;
    f->all_prev = nullptr;
    f->all_next = m_all;
    if(m_all)
      m_all->all_prev = f;
    m_all = f;
  }

  //! Consumer only
  ws_frame* entered(ws_frame* f) noexcept
  {
    if(!f->listed)
      list(f);
    return f;
  }

  void destroy_frame(ws_frame* f)
  {
    if(f->all_prev)
      f->all_prev->all_next = f->all_next;
    else
      m_all = f->all_next;
    if(f->all_next)
      f->all_next->all_prev = f->all_prev;
    m_frames.fetch_sub(1, std::memory_order_relaxed);
    delete f;
  }

  struct free_list_traits : moodycamel::ConcurrentQueueDefaultTraits
  {
    static const bool RECYCLE_ALLOCATED_BLOCKS = true;
  };
  moodycamel::ConcurrentQueue<ws_frame*, free_list_traits> m_free;
  ws_frame* m_all{};
  std::atomic_size_t m_frames{};
  std::atomic_size_t m_free_frames{};
  const std::size_t m_max_frames{};

  ws_frame m_stub;
  std::atomic<ws_frame*> m_head{&m_stub};
  ws_frame* m_tail{&m_stub};
  std::size_t m_kept{};
};

//! The gathered buffers of one write: `raw` first, then the frames
inline void ws_gather(
    std::vector<boost::asio::const_buffer>& iov, std::string_view raw,
    const std::vector<ws_frame*>& frames)
{
  iov.clear();
  if(!raw.empty())
    iov.emplace_back(raw.data(), raw.size());
  for(const auto* f : frames)
    iov.emplace_back(f->data.data(), f->data.size());
}
}
