#pragma once
#include <ossia/detail/mutex.hpp>
#include <ossia/detail/optional.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/detail/string_algorithms.hpp>
#include <ossia/detail/string_map.hpp>

#include <string_view>
#include <vector>

namespace ossia
{
//! Whether address is the address prefix or one under it: /foo holds /foo
//! and /foo/bar, not /foobar
constexpr bool
address_at_or_under(std::string_view address, std::string_view prefix) noexcept
{
  return address.size() >= prefix.size() && address.substr(0, prefix.size()) == prefix
         && (address.size() == prefix.size() || address[prefix.size()] == '/'
             || (!prefix.empty() && prefix.back() == '/'));
}

//! A node moved from oldk to newk: what map holds by address at oldk or
//! under it is held at newk or under it
template <typename Map>
void rename_addresses(
    Map& map, const typename Map::key_type& oldk, const typename Map::key_type& newk)
{
  using key_type = typename Map::key_type;
  using mapped_type = typename Map::mapped_type;
  ossia::small_vector<std::pair<key_type, mapped_type>, 8> cache;

  for(auto& [k, v] : map)
  {
    if(address_at_or_under(k, oldk))
      cache.emplace_back(k, v);
  }

  for(auto&& e : std::move(cache))
  {
    map.erase(e.first);
    e.first.replace(0, oldk.length(), newk);
    map.insert({std::move(e.first), std::move(e.second)});
  }
}

//! A node is removed: what map holds by address at prefix or under it goes
template <typename Map>
void erase_addresses(Map& map, std::string_view prefix)
{
  for(auto it = map.begin(); it != map.end();)
  {
    if(address_at_or_under(it->first, prefix))
      it = map.erase(it);
    else
      ++it;
  }
}

// MOVEME
template <typename T>
struct locked_map
{
public:
  using map_type = T;
  using key_type = typename map_type::key_type;
  using mapped_type = typename map_type::mapped_type;
  using value_type = typename map_type::value_type;

  template <typename Key>
  std::optional<mapped_type> find(const Key& path) const
  {
    lock_t lock(m_mutex);
    auto it = m_map.find(path);
    if(it != m_map.end())
    {
      return it->second;
    }
    else
    {
      return std::nullopt;
    }
  }

  template <typename Key>
  std::optional<mapped_type> find_and_take(const Key& path)
  {
    lock_t lock(m_mutex);
    auto it = m_map.find(path);
    if(it != m_map.end())
    {
      auto val = std::move(it.value());
      m_map.erase(it);
      return std::move(val);
    }
    else
    {
      return std::nullopt;
    }
  }

  void rename(const key_type& oldk, const key_type& newk)
  {
    lock_t lock(m_mutex);
    rename_addresses(m_map, oldk, newk);
  }

  //! The keys that are prefix or an address under it
  std::vector<key_type> keys_at_or_under(std::string_view prefix) const
  {
    lock_t lock(m_mutex);
    std::vector<key_type> keys;
    for(auto& [k, v] : m_map)
      if(address_at_or_under(k, prefix))
        keys.push_back(k);
    return keys;
  }

  void insert(const value_type& m)
  {
    lock_t lock(m_mutex);
    m_map.insert(m);
  }

  void insert(value_type&& m)
  {
    lock_t lock(m_mutex);
    m_map.insert(std::move(m));
  }

  void erase(const key_type& m)
  {
    lock_t lock(m_mutex);
    m_map.erase(m);
  }

private:
  mutable mutex_t m_mutex;
  map_type m_map TS_GUARDED_BY(m_mutex);
};

namespace net
{
class parameter_base;
using listened_parameters = locked_map<string_map<ossia::net::parameter_base*>>;
}
}
