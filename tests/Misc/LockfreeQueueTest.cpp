#include <ossia/detail/lockfree_queue.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <thread>

/**
 * ossia::spsc_queue<T>(n) holds n items without allocating: try_enqueue does
 * not fail while fewer than n items are in the queue, whatever the position of
 * the items relative to the blocks of the queue. Under ThreadSanitizer it is a
 * ConcurrentQueue, whose blocks are shared, rather than a ReaderWriterQueue.
 */

namespace
{
constexpr std::size_t capacities[]
    = {1, 2, 6, 31, 32, 33, 63, 64, 65, 100, 128, 1000, 2048, 4096};
}

TEST_CASE("spsc_queue holds its capacity, one thread", "[lockfree]")
{
  for(std::size_t capacity : capacities)
  {
    CAPTURE(capacity);
    ossia::spsc_queue<std::size_t> q(capacity);

    // Fill to capacity, then take a varying number of items: the items in the
    // queue start at every offset in a block, and cross many block boundaries.
    std::size_t next_in = 0;
    std::size_t next_out = 0;
    for(std::size_t round = 0; round < 300; round++)
    {
      while(next_in - next_out < capacity)
      {
        INFO("round " << round << ", " << next_in - next_out << " in the queue");
        REQUIRE(q.try_enqueue(next_in));
        next_in++;
      }

      const std::size_t take = 1 + (round * 7) % capacity;
      for(std::size_t i = 0; i < take; i++)
      {
        std::size_t v{};
        REQUIRE(q.try_dequeue(v));
        REQUIRE(v == next_out);
        next_out++;
      }
    }
  }
}

TEST_CASE("spsc_queue holds its capacity, a producer and a consumer", "[lockfree]")
{
  for(std::size_t capacity : capacities)
  {
    CAPTURE(capacity);
    ossia::spsc_queue<std::size_t> q(capacity);
    const std::size_t count = std::max<std::size_t>(20000, 10 * capacity);

    // Items in the queue, as both threads know them: the producer enqueues
    // only while it is below capacity.
    std::atomic<std::size_t> in_queue{0};
    std::atomic<std::size_t> produced{0};
    std::atomic_bool done{false};
    std::atomic_bool out_of_order{false};

    std::thread consumer{[&] {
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
    consumer.join();

    CAPTURE(i);
    CHECK(refused == 0);
    CHECK(!out_of_order);
  }
}
