#pragma once

// TSAN seems to have some trouble with ReaderWriterQueue...
#if !defined(OSSIA_FREESTANDING)

#include <blockingconcurrentqueue.h>
#include <concurrentqueue.h>

// SPSC
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#include <cstddef>
#include <utility>
namespace ossia
{
//! ReaderWriterQueue(n) holds n items without allocating: try_enqueue does not
//! fail below that, and nothing allocates after construction.
//!
//! ConcurrentQueue(n) makes ceil(n / CQ_BLOCK_SIZE) blocks. Its producer takes a
//! new block when its tail reaches the start of one, while the block it leaves
//! may still hold items not yet dequeued: n items in the queue can span one
//! more block. The producer also needs an entry of its block index per block it
//! holds, and its index only grows by allocating.
//!
//! So the queue is fed through one explicit producer, made here: its block
//! index is sized from the blocks of the queue (ExplicitProducer's
//! constructor), which bounds nothing else, and the first enqueue from a thread
//! does not allocate an implicit producer.
template <typename T, size_t MAX_BLOCK_SIZE = 512>
struct spsc_queue : moodycamel::ConcurrentQueue<T>
{
  using base_type = moodycamel::ConcurrentQueue<T>;
  static constexpr std::size_t block_size = base_type::CQ_BLOCK_SIZE;

  spsc_queue()
      : m_producer{*this}
  {
  }

  explicit spsc_queue(std::size_t capacity)
      : base_type{((capacity + block_size - 1) / block_size + 1) * block_size}
      , m_producer{*this}
  {
  }

  // Hide the overloads that would enqueue through an implicit producer.
  bool enqueue(const T& item) { return base_type::enqueue(m_producer, item); }
  bool enqueue(T&& item) { return base_type::enqueue(m_producer, std::move(item)); }
  bool try_enqueue(const T& item) { return base_type::try_enqueue(m_producer, item); }
  bool try_enqueue(T&& item)
  {
    return base_type::try_enqueue(m_producer, std::move(item));
  }
  template <typename It>
  bool enqueue_bulk(It first, std::size_t count)
  {
    return base_type::enqueue_bulk(m_producer, std::move(first), count);
  }
  template <typename It>
  bool try_enqueue_bulk(It first, std::size_t count)
  {
    return base_type::try_enqueue_bulk(m_producer, std::move(first), count);
  }

private:
  moodycamel::ProducerToken m_producer;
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
