#pragma once
#include <ossia/network/common/network_logger.hpp>
#include <ossia/network/oscquery/detail/attributes.hpp>

#include <oscpack/ip/UdpSocket.h>

#include <span>
namespace ossia::oscquery
{
// TODO this export is only needed for tests...
struct OSSIA_EXPORT osc_writer
{
  // tag_impulse: an impulse leaves with the type tag I, as a server sends it
  static std::string to_message(
      const ossia::net::parameter_base&, const ossia::value&, bool tag_impulse = false);
  static std::string to_message(
      const ossia::net::full_parameter_data&, const ossia::value&,
      bool tag_impulse = false);
  static std::string to_message(
      std::string_view address, const value& v, const unit_t& u,
      bool tag_impulse = false);

  //! The message written in `out`, as to_message() makes it; its size, or 0
  //! if it does not fit
  static std::size_t write_message(
      std::span<char> out, const ossia::net::parameter_base&, const ossia::value&,
      bool tag_impulse = false);
  static std::size_t write_message(
      std::span<char> out, const ossia::net::full_parameter_data&, const ossia::value&,
      bool tag_impulse = false);

  //! Into `buffer`, whose capacity is kept from one message to the next
  static void to_message(
      std::string& buffer, std::string_view address, const value& v, const unit_t& u,
      bool tag_impulse = false);
  static void to_message(
      std::string& buffer, const ossia::net::parameter_base&, const ossia::value&,
      bool tag_impulse = false);
  static void to_message(
      std::string& buffer, const ossia::net::full_parameter_data&, const ossia::value&,
      bool tag_impulse = false);

  static void send_message(
      const ossia::net::parameter_base&, const ossia::value&,
      oscpack::UdpTransmitSocket&, bool tag_impulse = false);
  static void send_message(
      const ossia::net::full_parameter_data&, const ossia::value&,
      oscpack::UdpTransmitSocket&, bool tag_impulse = false);

  static void write_value(
      std::string_view address, const value& v, const unit_t& u,
      oscpack::UdpTransmitSocket& socket, bool tag_impulse = false);
};
}
