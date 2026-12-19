#pragma once

// TSAN seems to have some trouble with ReaderWriterQueue...
#if !defined(OSSIA_FREESTANDING)

#include <blockingconcurrentqueue.h>
#include <concurrentqueue.h>

// SPSC
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#include <cassert>
#include <cstddef>
namespace ossia
{
struct spsc_queue_traits : moodycamel::ConcurrentQueueDefaultTraits
{
  // The block index of a producer, which only grows by allocating: one entry
  // per block the producer has in use.
  static constexpr std::size_t IMPLICIT_INITIAL_INDEX_SIZE = 512;
};

//! ReaderWriterQueue(n) holds n items without allocating: try_enqueue does not
//! fail below that. ConcurrentQueue(n) makes ceil(n / CQ_BLOCK_SIZE) blocks, and
//! its producer takes a new block when its tail reaches the start of one, while
//! the block it leaves may still hold items not yet dequeued: n items in the
//! queue can span one more block, and the index of the producer needs an entry
//! for each, and one more for the next.
template <typename T, size_t MAX_BLOCK_SIZE = 512>
struct spsc_queue : moodycamel::ConcurrentQueue<T, spsc_queue_traits>
{
  using base_type = moodycamel::ConcurrentQueue<T, spsc_queue_traits>;
  static constexpr std::size_t block_size = base_type::CQ_BLOCK_SIZE;
  static constexpr std::size_t max_capacity
      = (spsc_queue_traits::IMPLICIT_INITIAL_INDEX_SIZE - 2) * block_size;

  spsc_queue() = default;
  explicit spsc_queue(std::size_t capacity)
      : base_type{((capacity + block_size - 1) / block_size + 1) * block_size}
  {
    assert(capacity <= max_capacity);
  }
};
}
#else
#include <readerwriterqueue.h>
namespace ossia
{
template <typename T, size_t MAX_BLOCK_SIZE = 512>
using spsc_queue = moodycamel::ReaderWriterQueue<T, MAX_BLOCK_SIZE>;
}
#endif
#else
#include <readerwriterqueue.h>
namespace ossia
{
template <typename T, size_t MAX_BLOCK_SIZE = 512>
using spsc_queue = moodycamel::ReaderWriterQueue<T, MAX_BLOCK_SIZE>;
}
#endif

// MPMC
namespace ossia
{
template <typename T>
using mpmc_queue = moodycamel::ConcurrentQueue<T>;
template <typename T>
using blocking_mpmc_queue = moodycamel::BlockingConcurrentQueue<T>;
}

#else
// Will only be used on one thread anyways
#include <vector>
namespace ossia
{
template <typename T>
struct minimal_queue
{
public:
  bool try_dequeue(T& t)
  {
    if(impl.empty())
      return false;
    t = std::move(impl.back());
    impl.pop_back();
    return true;
  }

  void enqueue(T&& t) { impl.insert(impl.begin(), std::move(t)); }
  int size_approx() const noexcept { return impl.size(); }

private:
  std::vector<T> impl;
};
template <typename T>
using spsc_queue = ossia::minimal_queue<T>;
template <typename T>
using mpmc_queue = ossia::minimal_queue<T>;
template <typename T>
using blocking_mpmc_queue = ossia::minimal_queue<T>;
}
#endif
