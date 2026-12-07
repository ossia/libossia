#pragma once
#include <ossia/protocols/hid/hid_device.hpp>

#include <memory>

namespace ossia::net::detail
{
//! Receives the input of a device Windows does not let applications read
//! (keyboards and mice) through the Raw Input API, as input reports in the
//! device's own format. Throws std::runtime_error if the device has no
//! Raw Input counterpart or Raw Input cannot be enabled for it.
std::shared_ptr<void> hid_rawinput_open(const hid_device_info& info);

//! Starts delivering reports; on_error is called once if the device goes away.
void hid_rawinput_start(
    const std::shared_ptr<void>& reader, hid_device::input_callback on_input,
    hid_device::error_callback on_error);
}
