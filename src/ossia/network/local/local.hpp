#pragma once

#include <ossia/detail/algorithms.hpp>
#include <ossia/detail/audio_spin_mutex.hpp>
#include <ossia/detail/mutex.hpp>
#include <ossia/network/base/protocol.hpp>

#include <memory>
#include <mutex>
#include <vector>

namespace ossia::net
{
class generic_device;
/**
 * \brief A protocol used to expose a local application's data through multiple
 * other protocols.
 *
 * For instance use this when developing an artistic application with
 * parameters
 * that you want to be able to control from another software.
 */
class OSSIA_EXPORT multiplex_protocol final : public ossia::net::protocol_base
{
public:
  multiplex_protocol();
  multiplex_protocol(const multiplex_protocol&) = delete;
  multiplex_protocol(multiplex_protocol&&) = delete;
  multiplex_protocol& operator=(const multiplex_protocol&) = delete;
  multiplex_protocol& operator=(multiplex_protocol&&) = delete;
  virtual ~multiplex_protocol();

  bool pull(ossia::net::parameter_base&) override;
  bool push(const ossia::net::parameter_base& addr, const ossia::value& v) override;
  bool push_raw(const full_parameter_data&) override;
  bool observe(ossia::net::parameter_base&, bool) override;
  bool update(ossia::net::node_base& node_base) override;

  bool echo_incoming_message(
      const message_origin_identifier&, const parameter_base&,
      const ossia::value& v) override;

  void stop() override;
  void set_device(ossia::net::device_base& dev) override;

  //! Use this to add protocols through which you will expose the device. For
  //! instance OSC, Minuit, etc.
  void expose_to(std::unique_ptr<ossia::net::protocol_base> p);

  //! Stop exposition to a protocol. It will be deleted.
  void stop_expose_to(const ossia::net::protocol_base& p);

  void clear();

  //! The protocols we are currently exposing this device through.
  const auto& get_protocols() const { return m_protocols; }

private:
  std::vector<std::unique_ptr<ossia::net::protocol_base>>
      m_protocols TS_GUARDED_BY(m_protocols_mutex);
  std::vector<std::unique_ptr<ossia::net::protocol_base>>
      m_protocols_to_register TS_GUARDED_BY(m_protocols_mutex);
  using protocol_list = std::vector<std::unique_ptr<ossia::net::protocol_base>>;
  void append(protocol_list& list, protocol_list& added);
  void retire(protocol_list& removed);
  void end_exposing();
  struct exposing_scope
  {
    multiplex_protocol& self;
    ~exposing_scope() { self.end_exposing(); }
  };

  // push() takes m_protocols_mutex on the thread of the execution: nothing
  // allocates or waits under it. The lists change under m_lifecycle_mutex,
  // which is not held while a protocol is set up, stops or is destroyed: that
  // may wait for its handlers, which may call back here.
  ossia::audio_spin_mutex m_protocols_mutex;
  std::mutex m_lifecycle_mutex;
  ossia::net::device_base* m_device{};
  int m_stopping{};
  uint64_t m_clears{};
  std::vector<const ossia::net::protocol_base*> m_removed_while_stopping;
  int m_exposing{};
  protocol_list m_retired;
};

using local_protocol = multiplex_protocol;
}
