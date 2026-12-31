#pragma once
#include <ossia/detail/config.hpp>

#include <ossia/network/base/node.hpp>
#include <ossia/network/base/node_attributes.hpp>

#include <nano_signal_slot.hpp>

#include <atomic>
#include <memory>

namespace ossia
{
namespace net
{
struct parameter_data;
class parameter_base;
class protocol_base;

/**
 * @brief What a device is able to do
 */
struct device_capabilities
{
  /**
   * @brief change_tree : nodes can be added and removed externally.
   */
  bool change_tree = false;
};

struct message_origin_identifier;
/**
 * @brief Root of a device tree
 *
 * A device models a real hardware or software
 * with which communication should be established.
 *
 * It handles transformations of the node tree and allows
 * to add callbacks to be called :
 * - after a node has been created : device_base::on_node_created
 * - after a node has been renamed : device_base::on_node_renamed
 * - before a node is removed : device_base::on_node_removing
 *
 * - after a parameter has been created : device_base::on_parameter_created
 * - before a parameter is being removed : device_base::on_parameter_removing
 *
 * The root node of a device maps to the "/" address.
 *
 * A device is necessarily constructed with a protocol.
 * If the device is meant to mirror a remote application, it should
 * be constructed directly with the remote protocol
 * (e.g. \ref minuit_protocol, \ref osc_protocol).
 *
 * if the device is meant to expose the current application to the network,
 * it should be constructed with the \ref local_protocol.
 *
 * \see generic_device
 * \see node_base
 * \see protocol_base
 */
class OSSIA_EXPORT device_base
{
public:
  device_base(std::unique_ptr<ossia::net::protocol_base> proto);

  device_base() = delete;
  device_base(const device_base&) = delete;
  device_base(device_base&&) = delete;
  device_base& operator=(const device_base&) = delete;
  device_base& operator=(device_base&&) = delete;

  ossia::net::protocol_base& get_protocol() const;

  virtual ~device_base();

  virtual const ossia::net::node_base& get_root_node() const = 0;
  virtual ossia::net::node_base& get_root_node() = 0;

  device_capabilities get_capabilities() const { return m_capabilities; }

  void set_name(const std::string& str) { get_root_node().set_name(str); }
  std::string get_name() const { return get_root_node().get_name(); }

  bool has_echo() { return m_echo.load(std::memory_order_relaxed); }

  void set_echo(bool echo) { m_echo.store(echo, std::memory_order_relaxed); }

  void apply_incoming_message(
      const message_origin_identifier& id, ossia::net::parameter_base& param,
      ossia::value&& value);

  void apply_incoming_message_quiet(
      const message_origin_identifier& id, ossia::net::parameter_base& param,
      ossia::value&& value);

  Nano::Signal<void(node_base&)> on_node_created;  // The node being created
  Nano::Signal<void(node_base&)> on_node_removing; // The node being removed
  Nano::Signal<void(node_base&, std::string)>
      on_node_renamed; // Node has the new name, second argument is the old
                       // name
  Nano::Signal<void(node_base&, const std::string&)>
      on_attribute_modified; // Second argument is an identifier
  Nano::Signal<void(const parameter_base&)>
      on_parameter_created; // The parameter being created
  Nano::Signal<void(const parameter_base&)>
      on_parameter_removing; // The node whose parameter was removed
  Nano::Signal<void(const parameter_base&)> on_message; // A received value
  Nano::Signal<void(const std::string, const ossia::value& val)>
      on_unhandled_message; // A received value on a non-existing address

  //! Called when a network client requests the creation of an instance.
  //!  First argument is the path to the parent.
  Nano::Signal<void(std::string, const parameter_data&)> on_add_node_requested;

  //! Called when a network client requests the removal of an instance.
  //! Argument is the path of the parent and the node to remove.
  Nano::Signal<void(std::string, std::string)> on_remove_node_requested;

  //! Called when a network client requests the renaming of a node
  //! Argument is the node to rename and the new name
  Nano::Signal<void(std::string, std::string)> on_rename_node_requested;

  //! A node or a parameter taken out of the tree, and announced as such: it is
  //! freed at once, or, when tree_reading objects exist, by the last of them
  //! that may have found it. Never waits for them.
  void free_when_unread(std::unique_ptr<node_base> node);
  void free_when_unread(std::unique_ptr<parameter_base> param);

protected:
  std::unique_ptr<ossia::net::protocol_base> m_protocol;
  device_capabilities m_capabilities{};
  // Read by the network threads, set by the host
  std::atomic_bool m_echo{false};

private:
  friend class tree_reading;
  struct removed_items;
  // After m_protocol: what is left is freed before the protocol
  std::unique_ptr<removed_items> m_removed;
};

/**
 * @brief Keeps what is found in the tree of a device alive while it is used
 *
 * find_node and get_parameter give bare pointers, and another thread may
 * remove the node right after. A thread that handles a message of the network
 * makes one of these before it looks for a node, and keeps it as long as it
 * uses what it found:
 *
 * \code
 * ossia::net::tree_reading reading{device};
 * if(auto node = ossia::net::find_node(device.get_root_node(), "/foo"))
 *   if(auto param = node->get_parameter())
 *     param->set_value(1.f); // the node may have left the tree, not the memory
 * \endcode
 *
 * It locks nothing: nodes are removed meanwhile, their observers told at once
 * by the thread that removes them. Only the memory is freed later, the callbacks
 * of a parameter with it: one may still run, for a message that came before the
 * removal, when the removal returns. remove_callback waits for its end. It can
 * be nested. The device must outlive it.
 */
class OSSIA_EXPORT tree_reading
{
public:
  explicit tree_reading(device_base& dev);
  ~tree_reading();

  tree_reading(const tree_reading&) = delete;
  tree_reading(tree_reading&&) = delete;
  tree_reading& operator=(const tree_reading&) = delete;
  tree_reading& operator=(tree_reading&&) = delete;

private:
  device_base& m_device;
  uint64_t m_number{};
};

template <typename T>
void node_base::set(std::string_view str, const T& value)
{
  static_assert(!is_parameter_attribute<T>::value, "No parameter");
  auto opt = ossia::get_optional_attribute<T>(*this, str);
  if((opt && *opt != value) || !opt)
  {
    ossia::set_attribute((extended_attributes&)*this, str, value);
    get_device().on_attribute_modified(*this, std::string(str));
  }
}

template <typename T>
void node_base::set(std::string_view str, T&& value)
{
  static_assert(!is_parameter_attribute<T>::value, "No parameter");
  auto opt = ossia::get_optional_attribute<T>(*this, str);
  if((opt && *opt != value) || !opt)
  {
    ossia::set_attribute((extended_attributes&)*this, str, std::move(value));
    get_device().on_attribute_modified(*this, std::string(str));
  }
}

template <typename T>
void node_base::set(std::string_view str, const std::optional<T>& value)
{
  static_assert(!is_parameter_attribute<T>::value, "No parameter");
  auto opt = ossia::get_optional_attribute<T>(*this, str);
  if(opt != value)
  {
    ossia::set_optional_attribute((extended_attributes&)*this, str, value);
    get_device().on_attribute_modified(*this, std::string(str));
  }
}

template <typename T>
void node_base::set(std::string_view str, std::optional<T>&& value)
{
  static_assert(!is_parameter_attribute<T>::value, "No parameter");
  auto opt = ossia::get_optional_attribute<T>(*this, str);
  if(opt != value)
  {
    ossia::set_optional_attribute((extended_attributes&)*this, str, std::move(value));
    get_device().on_attribute_modified(*this, std::string(str));
  }
}

template <typename Attribute, typename T>
void node_base::set(Attribute a, const T& value)
{
  // We make a copy here to prevent a double conversion
  // for instance from std::vector<> to value. TODO do the same in the other.
  typename Attribute::type val = value;
  a.setter(*this, std::move(val));
}

template <typename Attribute, typename T>
void node_base::set(Attribute a, T& value)
{
  set(a, const_cast<const T&>(value));
}

template <typename Attribute, typename T>
void node_base::set(Attribute a, T&& value)
{
  typename Attribute::type val = std::move(value);
  a.setter(*this, std::move(val));
}
}
}
