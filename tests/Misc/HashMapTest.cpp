#include <ossia/detail/hash_map.hpp>

#include "include_catch.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

TEST_CASE("hash_map with string keys finds a std::string, a string_view and a literal")
{
  ossia::hash_map<std::string, int> m;
  m.emplace("/foo/bar", 1);
  m.emplace("/baz", 2);

  const std::string key = "/foo/bar";
  REQUIRE(m.find(key) != m.end());
  CHECK(m.find(key)->second == 1);
  CHECK(m.find(std::string_view{"/baz"})->second == 2);
  CHECK(m.find("/baz")->second == 2);
  CHECK(m.find(std::string_view{"/foo"}) == m.end());
  CHECK(m.contains("/foo/bar"));
  CHECK_FALSE(m.contains(std::string_view{"/foo/ba"}));
}

TEST_CASE("hash_map with pointer keys finds a shared_ptr by its raw pointer")
{
  std::vector<std::shared_ptr<int>> ptrs;
  for(int i = 0; i < 100; i++)
    ptrs.push_back(std::make_shared<int>(i));

  ossia::hash_map<std::shared_ptr<int>, int> sp;
  ossia::hash_map<int*, int> raw;
  for(auto& p : ptrs)
  {
    sp.emplace(p, *p);
    raw.emplace(p.get(), *p);
  }

  for(auto& p : ptrs)
  {
    CHECK(sp.find(p)->second == *p);
    CHECK(sp.find(p.get())->second == *p);
    CHECK(raw.find(p.get())->second == *p);
  }
  int other = 0;
  CHECK(sp.find(&other) == sp.end());
  CHECK(raw.find(&other) == raw.end());
}

TEST_CASE("hash_map erase while iterating keeps every other element")
{
  ossia::hash_map<std::uint64_t, std::uint64_t> m;
  for(std::uint64_t i = 0; i < 1000; i++)
    m.emplace(i, i * 3);

  for(auto it = m.begin(); it != m.end();)
  {
    if(it->first % 2 == 0)
      it = m.erase(it);
    else
      ++it;
  }

  REQUIRE(m.size() == 500);
  for(std::uint64_t i = 0; i < 1000; i++)
  {
    if(i % 2 == 0)
      CHECK_FALSE(m.contains(i));
    else
      CHECK(m.find(i)->second == i * 3);
  }
}

TEST_CASE("hash_set keeps one copy of each key")
{
  ossia::hash_set<std::string> s;
  for(int round = 0; round < 3; round++)
    for(int i = 0; i < 50; i++)
      s.insert("/n/" + std::to_string(i));

  CHECK(s.size() == 50);
  CHECK(s.contains(std::string("/n/49")));
  CHECK_FALSE(s.contains(std::string("/n/50")));
  s.erase(std::string("/n/0"));
  CHECK(s.size() == 49);
}

#if !defined(OSSIA_NO_FAST_CONTAINERS)
namespace
{
struct allocation_stats
{
  std::size_t allocations{};
  std::size_t live_bytes{};
};
allocation_stats g_stats;

template <typename T>
struct counting_allocator
{
  using value_type = T;
  counting_allocator() noexcept = default;
  template <typename U>
  counting_allocator(const counting_allocator<U>&) noexcept
  {
  }

  T* allocate(std::size_t n)
  {
    g_stats.allocations++;
    g_stats.live_bytes += n * sizeof(T);
    return std::allocator<T>{}.allocate(n);
  }
  void deallocate(T* p, std::size_t n) noexcept
  {
    g_stats.live_bytes -= n * sizeof(T);
    std::allocator<T>{}.deallocate(p, n);
  }

  template <typename U>
  bool operator==(const counting_allocator<U>&) const noexcept
  {
    return true;
  }
};

using counted_map = ossia::hash_map<
    std::string, int, ossia::hash<std::string>, ossia::equal_to<std::string>,
    counting_allocator<std::pair<std::string, int>>>;
using counted_set = ossia::hash_set<
    std::uint64_t, ossia::hash<std::uint64_t>, ossia::equal_to<std::uint64_t>,
    counting_allocator<std::uint64_t>>;
}

TEST_CASE("An empty hash_map or hash_set does not allocate")
{
  g_stats = {};
  {
    counted_map m;
    counted_set s;
    CHECK(m.empty());
    CHECK(m.find("/a") == m.end());
    CHECK_FALSE(m.contains(std::string_view{"/a"}));
    CHECK(m.erase(std::string("/a")) == 0);
    CHECK_FALSE(s.contains(42));
    m.clear();
    s.clear();

    counted_map moved_to = std::move(m);
    counted_map copy = moved_to;
    CHECK(copy.empty());
  }
  CHECK(g_stats.allocations == 0);
  CHECK(g_stats.live_bytes == 0);
}

TEST_CASE("A reserved hash_map does not allocate while it is filled up to its reservation")
{
  g_stats = {};
  {
    counted_set s;
    s.reserve(1000);
    const auto after_reserve = g_stats.allocations;
    CHECK(after_reserve > 0);
    for(std::uint64_t i = 0; i < 1000; i++)
      s.insert(i * 7919);
    CHECK(s.size() == 1000);
    CHECK(g_stats.allocations == after_reserve);
  }
  CHECK(g_stats.live_bytes == 0);
}
#endif
