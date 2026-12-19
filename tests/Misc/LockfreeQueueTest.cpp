#include <ossia/detail/lockfree_queue.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <thread>

#if defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
#define OSSIA_TEST_COUNTS_ALLOCATIONS 1
#endif
#elif defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define OSSIA_TEST_COUNTS_ALLOCATIONS 1
#endif

#if defined(OSSIA_TEST_COUNTS_ALLOCATIONS)
#include <sanitizer/allocator_interface.h>
#endif

/**
 * ossia::spsc_queue<T>(n) holds n items without allocating: try_enqueue does
 * not fail while fewer than n items are in the queue, whatever the position of
 * the items relative to the blocks of the queue, and nothing allocates after
 * the construction of the queue. Under ThreadSanitizer it is a ConcurrentQueue,
 * whose blocks are shared, rather than a ReaderWriterQueue.
 *
 * Allocations are counted through the sanitizer's malloc hooks, so only in
 * sanitizer builds.
 */

namespace
{
constexpr std::size_t capacities[]
    = {1,    2,    6,    31,   32,    33,    63,     64,     65,     100,
       128,  1000, 2048, 4096, 16320, 16321, 100000, 1000000};

constexpr bool is_large(std::size_t capacity)
{
  return capacity > 4096;
}

// Allocations made by any thread while counting.
std::atomic_bool counting{false};
std::atomic<std::size_t> allocations{0};

#if defined(OSSIA_TEST_COUNTS_ALLOCATIONS)
constexpr bool counts_allocations = true;
void on_malloc(const volatile void*, std::size_t)
{
  if(counting.load(std::memory_order_relaxed))
    allocations.fetch_add(1, std::memory_order_relaxed);
}
void on_free(const volatile void*) { }
[[maybe_unused]] const int hooks_installed = __sanitizer_install_malloc_and_free_hooks(on_malloc, on_free);
#else
constexpr bool counts_allocations = false;
#endif

void start_counting()
{
  allocations = 0;
  counting = true;
}

std::size_t stop_counting()
{
  counting = false;
  return allocations.load();
}
}

TEST_CASE("spsc_queue holds its capacity, one thread", "[lockfree]")
{
  for(std::size_t capacity : capacities)
  {
    CAPTURE(capacity);
    ossia::spsc_queue<std::size_t> q(capacity);

    // Fill to capacity, then take a varying number of items: the items in the
    // queue start at every offset in a block, and cross many block boundaries.
    // Large queues take larger, fewer slices, so that their blocks are reused
    // several times without running for minutes under TSan.
    const std::size_t rounds = is_large(capacity) ? 10 : 300;
    std::size_t next_in = 0;
    std::size_t next_out = 0;
    std::size_t refused_round = std::size_t(-1);
    std::size_t refused_in_queue = 0;
    bool out_of_order = false;

    // No Catch2 macro in the counted part: they allocate.
    start_counting();
    for(std::size_t round = 0; round < rounds && refused_round == std::size_t(-1);
        round++)
    {
      while(next_in - next_out < capacity)
      {
        if(!q.try_enqueue(next_in))
        {
          refused_round = round;
          refused_in_queue = next_in - next_out;
          break;
        }
        next_in++;
      }

      const std::size_t take
          = is_large(capacity) ? 1 + (round * 7 + round * (capacity / 7)) % capacity
                               : 1 + (round * 7) % capacity;
      for(std::size_t i = 0; i < take; i++)
      {
        std::size_t v{};
        if(!q.try_dequeue(v) || v != next_out)
        {
          out_of_order = true;
          break;
        }
        next_out++;
      }
    }
    const std::size_t allocated = stop_counting();

    INFO("refused at round " << refused_round << " with " << refused_in_queue
                             << " in the queue");
    CHECK(refused_round == std::size_t(-1));
    CHECK(!out_of_order);
    CHECK(next_in >= capacity);
    if(counts_allocations)
      CHECK(allocated == 0);
  }
}

TEST_CASE("spsc_queue holds its capacity, a producer and a consumer", "[lockfree]")
{
  for(std::size_t capacity : capacities)
  {
    CAPTURE(capacity);
    ossia::spsc_queue<std::size_t> q(capacity);
    const std::size_t count = is_large(capacity)
                                  ? 3 * capacity
                                  : std::max<std::size_t>(20000, 10 * capacity);

    // Items in the queue, as both threads know them: the producer enqueues
    // only while it is below capacity.
    std::atomic<std::size_t> in_queue{0};
    std::atomic<std::size_t> produced{0};
    std::atomic_bool started{false};
    std::atomic_bool go{false};
    std::atomic_bool done{false};
    std::atomic_bool out_of_order{false};

    std::thread consumer{[&] {
      started.store(true, std::memory_order_release);
      while(!go.load(std::memory_order_acquire))
        ;
      std::size_t expected = 0;
      for(;;)
      {
        std::size_t v{};
        if(q.try_dequeue(v))
        {
          if(v != expected)
            out_of_order = true;
          expected++;
          in_queue.fetch_sub(1, std::memory_order_acq_rel);
        }
        else if(done.load(std::memory_order_acquire) && expected == produced.load())
        {
          break;
        }
      }
    }};

    // Count once the consumer thread runs: starting a thread allocates.
    while(!started.load(std::memory_order_acquire))
      ;
    start_counting();
    go.store(true, std::memory_order_release);

    std::size_t refused = 0;
    std::size_t i = 0;
    while(i < count)
    {
      if(in_queue.load(std::memory_order_acquire) >= capacity)
        continue;
      if(!q.try_enqueue(i))
      {
        // Below capacity: it must not be refused. Stop rather than retry.
        refused++;
        break;
      }
      in_queue.fetch_add(1, std::memory_order_acq_rel);
      i++;
    }
    produced = i;
    done.store(true, std::memory_order_release);
    while(in_queue.load(std::memory_order_acquire) > 0)
      ;
    const std::size_t allocated = stop_counting();
    consumer.join();

    CAPTURE(i);
    CHECK(refused == 0);
    CHECK(!out_of_order);
    if(counts_allocations)
      CHECK(allocated == 0);
  }
}
