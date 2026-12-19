#include <ossia/detail/config.hpp>

#include <ossia/dataflow/graph/graph_utils.hpp>

#include "../catch/include_catch.hpp"

#include <memory>
#include <vector>

// node_map / edge_map store their values in a small_vector with 1024 elements
// inline, and are looked up by raw pointer from the graph's edges.
TEST_CASE("dense_shared_ptr_map finds its shared_ptr keys by raw pointer past the inline capacity")
{
  std::vector<std::shared_ptr<int>> ptrs;
  for(int i = 0; i < 3000; i++)
    ptrs.push_back(std::make_shared<int>(i));

  ossia::dense_shared_ptr_map<int, int> m;
  m.reserve(1024);
  for(auto& p : ptrs)
    m.emplace(p, *p);
  REQUIRE(m.size() == ptrs.size());

  for(auto& p : ptrs)
  {
    auto it = m.find(p.get());
    REQUIRE(it != m.end());
    CHECK(it->first == p);
    CHECK(it->second == *p);
  }

  for(std::size_t i = 0; i < ptrs.size(); i += 2)
    CHECK(m.erase(ptrs[i]) == 1);
  CHECK(m.size() == ptrs.size() / 2);

  for(std::size_t i = 0; i < ptrs.size(); i++)
    CHECK(m.contains(ptrs[i].get()) == (i % 2 == 1));

  auto copy = m;
  auto moved = std::move(m);
  CHECK(copy.size() == moved.size());
  for(auto& [k, v] : moved)
    CHECK(copy.find(k.get())->second == v);

  moved.clear();
  CHECK(moved.empty());
  CHECK(copy.find(ptrs[1].get()) != copy.end());
  // shared_ptr ownership: only the vector and the copy still hold the odd ones.
  CHECK(ptrs[0].use_count() == 1);
  CHECK(ptrs[1].use_count() == 2);
}
