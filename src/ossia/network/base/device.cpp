// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/detail/mutex.hpp>
#include <ossia/network/base/device.hpp>
#include <ossia/network/base/parameter.hpp>
#include <ossia/network/base/protocol.hpp>

#include <algorithm>
#include <iterator>
#include <vector>

namespace ossia::net
{
// A reading takes a number when it begins, a removed item the number of the
// last reading begun: once an item is out of the tree, only the readings begun
// before, up to its number, may have found it.
struct device_base::removed_items
{
  struct item
  {
    uint64_t number{};
    std::unique_ptr<node_base> node;
    std::unique_ptr<parameter_base> param;
  };

  mutex_t mutex;
  uint64_t last{};
  std::vector<uint64_t> readings;
  std::vector<item> items; // by increasing number

  void add(std::unique_ptr<node_base> node, std::unique_ptr<parameter_base> param)
  {
    lock_t lock{mutex};
    if(!readings.empty())
      items.push_back({last, std::move(node), std::move(param)});
    // Otherwise freed when this returns, outside of the lock: the arguments
    // are destroyed after it
  }
};

device_base::~device_base() = default;

void device_base::free_when_unread(std::unique_ptr<node_base> node)
{
  m_removed->add(std::move(node), {});
}

void device_base::free_when_unread(std::unique_ptr<parameter_base> param)
{
  m_removed->add({}, std::move(param));
}

tree_reading::tree_reading(device_base& dev)
    : m_device{dev}
{
  auto& r = *dev.m_removed;
  lock_t lock{r.mutex};
  m_number = ++r.last;
  r.readings.push_back(m_number);
}

tree_reading::~tree_reading()
{
  std::vector<device_base::removed_items::item> unread;
  {
    auto& r = *m_device.m_removed;
    lock_t lock{r.mutex};
    r.readings.erase(std::find(r.readings.begin(), r.readings.end(), m_number));
    // The readings begun first come first
    auto end = r.items.end();
    if(!r.readings.empty())
      end = std::find_if(r.items.begin(), r.items.end(), [&](const auto& i) {
        return i.number >= r.readings.front();
      });
    unread.assign(
        std::make_move_iterator(r.items.begin()), std::make_move_iterator(end));
    r.items.erase(r.items.begin(), end);
  }
  // Freed out of the lock, in the order of the removals: a parameter before
  // its node, which it refers to
  for(auto& i : unread)
    i = {};
}

device_base::device_base(std::unique_ptr<protocol_base> proto)
    : m_protocol{std::move(proto)}
    , m_removed{std::make_unique<removed_items>()}
{
  m_capabilities.change_tree = true;
}

protocol_base& device_base::get_protocol() const
{
  return *m_protocol;
}

void device_base::apply_incoming_message(
    const message_origin_identifier& id, parameter_base& param, value&& value)
{
  auto v = param.set_value(std::move(value));
  on_message(param);
  if(m_echo)
    m_protocol->echo_incoming_message(id, param, v);
}

void device_base::apply_incoming_message_quiet(
    const message_origin_identifier& id, parameter_base& param, value&& value)
{
  auto v = param.set_value_quiet(std::move(value));
  on_message(param);
  if(m_echo)
    m_protocol->echo_incoming_message(id, param, v);
}
}
