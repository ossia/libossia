// This is an open source non-commercial project. Dear PVS-Studio, please check
// it. PVS-Studio Static Code Analyzer for C, C++ and C#: http://www.viva64.com
#include <ossia/detail/logger.hpp>
#include <ossia/detail/math.hpp>
#include <ossia/protocols/midi/detail/midi_impl.hpp>
#include <ossia/protocols/midi/midi_device.hpp>
#include <ossia/protocols/midi/midi_protocol.hpp>

#include <chrono>

#include <libremidi/backends/alsa_seq/config.hpp>
#include <libremidi/libremidi.hpp>
#include <libremidi/message.hpp>

namespace ossia::net::midi
{
static constexpr auto midi_api(libremidi::API api)
{
  return (api == libremidi::API::UNSPECIFIED) ? libremidi::midi1::default_api() : api;
}
midi_protocol::midi_protocol(
    ossia::net::network_context_ptr ctx, midi_protocol_configuration config,
    libremidi::input_configuration& conf, libremidi::input_api_configuration api)
    : protocol_base{flags{}}
    , m_context{ctx}
    , m_config{std::move(config)}
    , to_midi2{m_config.controllers}
{
  conf.on_message = [this](libremidi::message&& m) { midi_callback(std::move(m)); };

  conf.ignore_timing = false;
  conf.ignore_sysex = false;
  m_input = std::make_unique<libremidi::midi_in>(conf, api);
}

midi_protocol::midi_protocol(
    ossia::net::network_context_ptr ctx, midi_protocol_configuration config,
    libremidi::output_configuration& conf, libremidi::output_api_configuration api)
    : protocol_base{flags{}}
    , m_context{ctx}
    , m_config{std::move(config)}
{
  m_output = std::make_unique<libremidi::midi_out>(conf, api);
}

midi_protocol::midi_protocol(ossia::net::network_context_ptr ctx, midi_info info)
    : protocol_base{flags{}}
    , m_context{ctx}
{
  if(info.type == midi_info::Type::Input)
  {
    libremidi::input_configuration conf;
    conf.on_message
        = [this](libremidi::message&& m) { midi_callback(std::move(m)); };
    conf.ignore_timing = false;
    conf.ignore_sysex = false;
    m_input = std::make_unique<libremidi::midi_in>(conf, libremidi::API::UNSPECIFIED);
  }
  else
  {
    libremidi::output_configuration conf;
    m_output = std::make_unique<libremidi::midi_out>(conf, libremidi::API::UNSPECIFIED);
  }
  set_info(std::move(info));
}

midi_protocol::~midi_protocol()
{
  if(m_input)
  {
    try
    {
      m_input->close_port();
    }
    catch(...)
    {
      logger().error("midi_protocol::~midi_protocol() error");
    }
  }

  if(m_output)
  {
    try
    {
      m_output->close_port();
    }
    catch(...)
    {
      logger().error("midi_protocol::~midi_protocol() error");
    }
  }
}

std::string
midi_protocol::get_midi_port_name(ossia::net::device_base* dev, const midi_info& info)
{
  std::string name{};
  const bool input = info.type == midi_info::Type::Input;
  if(dev)
    name = (input ? "i " : "o ") + dev->get_name();
  else
  {
    if(info.is_virtual)
      name = input ? "i libossia virtual" : "o libossia virtual";
    else
      name = input ? "i libossia" : "o libossia";
  }
  return name;
}

bool midi_protocol::set_info(midi_info m)
{
  try
  {
    // Close current ports
    if(m_info.type == midi_info::Type::Input)
    {
      if(m_input)
        m_input->close_port();
    }
    else if(m_info.type == midi_info::Type::Output)
    {
      if(m_output)
        m_output->close_port();
    }

    m_info = std::move(m);
    if(m_info.type == midi_info::Type::Input)
    {
      if(m_info.is_virtual)
        m_input->open_virtual_port(get_midi_port_name(m_dev, m_info));
      else
        m_input->open_port(
            static_cast<libremidi::input_port&>(m_info.handle),
            get_midi_port_name(m_dev, m_info));
    }
    else if(m_info.type == midi_info::Type::Output)
    {
      if(m_info.is_virtual)
        m_output->open_virtual_port(get_midi_port_name(m_dev, m_info));
      else
        m_output->open_port(
            static_cast<libremidi::output_port&>(m_info.handle),
            get_midi_port_name(m_dev, m_info));
    }

    return true;
  }
  catch(...)
  {
    logger().error("midi_protocol::~setInfo() error");
    return false;
  }
}

midi_info midi_protocol::get_info() const
{
  return m_info;
}

int64_t midi_protocol::get_timestamp() const noexcept
{
  if(m_info.type != midi_info::Type::Input || !m_input)
    return 0;
  return m_input->absolute_timestamp();
}

bool midi_protocol::pull(parameter_base& address)
{
  auto p = dynamic_cast<midi_parameter*>(&address);
  if(!p)
    return false;
  midi_parameter& adrs = *p;
  if(m_info.type != midi_info::Type::Input)
    return false;

  const address_info& adrinfo = adrs.info();
  switch(adrinfo.type)
  {
    case address_info::Type::NoteOn_N: {
      const midi_channel& chan = m_channels[adrinfo.channel - 1];
      int32_t val{chan.note_on_N[adrinfo.note]};
      address.set_value(val);
      return true;
    }

    case address_info::Type::NoteOn: {
      const midi_channel& chan = m_channels[adrinfo.channel - 1];
      std::vector<ossia::value> val{
          int32_t{chan.note_on.first}, int32_t{chan.note_on.second}};
      address.set_value(ossia::value{std::move(val)});
      return true;
    }

    case address_info::Type::NoteOff_N: {
      const midi_channel& chan = m_channels[adrinfo.channel - 1];
      if(m_config.velocity_zero_is_note_off)
      {
        int32_t val{chan.note_on_N[adrinfo.note]};
        address.set_value(0);
      }
      else
      {
        int32_t val{chan.note_off_N[adrinfo.note]};
        address.set_value(val);
      }
      return true;
    }

    case address_info::Type::NoteOff: {
      const midi_channel& chan = m_channels[adrinfo.channel - 1];

      if(m_config.velocity_zero_is_note_off)
      {
        std::vector<ossia::value> val{
                                      int32_t{chan.note_on.first}, int32_t{0}};
        address.set_value(ossia::value{std::move(val)});
      }
      else
      {
        std::vector<ossia::value> val{
                                      int32_t{chan.note_off.first}, int32_t{chan.note_off.second}};
        address.set_value(ossia::value{std::move(val)});
      }
      return true;
    }

    case address_info::Type::CC_N: {
      const midi_channel& chan = m_channels[adrinfo.channel - 1];
      int32_t val{chan.cc_N[adrinfo.note]};
      address.set_value(val);
      return true;
    }

    case address_info::Type::CC: {
      const midi_channel& chan = m_channels[adrinfo.channel - 1];
      std::vector<ossia::value> val{int32_t{chan.cc.first}, int32_t{chan.cc.second}};
      address.set_value(ossia::value{std::move(val)});
      return true;
    }

    case address_info::Type::PC: {
      const midi_channel& chan = m_channels[adrinfo.channel - 1];
      int32_t val{chan.pc};
      address.set_value(val);
      return true;
    }

    case address_info::Type::PB: {
      const midi_channel& chan = m_channels[adrinfo.channel - 1];
      int32_t val{chan.pb};
      address.set_value(val);
      return true;
    }
    default:
      return false;
  }
}

bool midi_protocol::push(const parameter_base& address, const ossia::value& v)
{
  try
  {
    const midi_parameter& adrs = dynamic_cast<const midi_parameter&>(address);
    if(m_info.type != midi_info::Type::Output)
      return false;
    static constexpr auto to_int = [](auto& v) { return ossia::convert<int32_t>(v); };

    auto& adrinfo = adrs.info();
    switch(adrinfo.type)
    {
      case address_info::Type::NoteOn_N: {
        m_output->send_message(libremidi::channel_events::note_on(
            adrinfo.channel, adrinfo.note, to_int(v)));
        return true;
      }

      case address_info::Type::NoteOn: {
        auto& val = v.get<std::vector<ossia::value>>();
        m_output->send_message(libremidi::channel_events::note_on(
            adrinfo.channel, to_int(val[0]), to_int(val[1])));
        return true;
      }

      case address_info::Type::NoteOff_N: {
        if(m_config.velocity_zero_is_note_off)
          m_output->send_message(libremidi::channel_events::note_on(
              adrinfo.channel, adrinfo.note, 0));
        else
          m_output->send_message(libremidi::channel_events::note_off(
              adrinfo.channel, adrinfo.note, to_int(v)));
        return true;
      }

      case address_info::Type::NoteOff: {
        auto& val = v.get<std::vector<ossia::value>>();
        if(m_config.velocity_zero_is_note_off)
          m_output->send_message(libremidi::channel_events::note_on(
              adrinfo.channel, to_int(val[0]), 0));
        else
          m_output->send_message(libremidi::channel_events::note_off(
              adrinfo.channel, to_int(val[0]), to_int(val[1])));
        return true;
      }

      case address_info::Type::CC_N: {
        m_output->send_message(libremidi::channel_events::control_change(
            adrinfo.channel, adrinfo.note, to_int(v)));
        return true;
      }

      case address_info::Type::CC: {
        auto& val = v.get<std::vector<ossia::value>>();
        m_output->send_message(libremidi::channel_events::control_change(
            adrinfo.channel, to_int(val[0]), to_int(val[1])));
        return true;
      }

      case address_info::Type::PC: {
        m_output->send_message(
            libremidi::channel_events::program_change(adrinfo.channel, to_int(v)));
        return true;
      }

      case address_info::Type::PC_N: {
        m_output->send_message(
            libremidi::channel_events::program_change(adrinfo.channel, adrinfo.note));
        return true;
      }

      case address_info::Type::PB: {
        m_output->send_message(
            libremidi::channel_events::pitch_bend(adrinfo.channel, to_int(v)));
        return true;
      }

      case address_info::Type::Any: {
        if(auto vec = v.target<std::vector<ossia::value>>())
        {
          libremidi::message m;
          m.bytes.reserve(vec->size());
          for(const auto& val : *vec)
          {
            m.bytes.push_back(ossia::convert<int32_t>(val));
          }
          m_output->send_message(std::move(m));
        }
        return true;
      }
      default:
        return false;
    }

    return true;
  }
  catch(const std::exception& e)
  {
    ossia::logger().error("Error when pushing midi message: {}", e.what());
    return false;
  }
  catch(...)
  {
    ossia::logger().error("Error when pushing midi message");
    return false; // TODO log error.
  }
}

bool midi_protocol::push_raw(const full_parameter_data& parameter_base)
{
  return false;
}

bool midi_protocol::observe(parameter_base& address, bool enable)
{
  if(m_info.type != midi_info::Type::Input)
    return false;

  auto p = dynamic_cast<midi_parameter*>(&address);
  if(!p)
    return false;
  midi_parameter& adrs = *p;
  auto& adrinfo = adrs.info();
  switch(adrinfo.type)
  {
    case address_info::Type::NoteOn: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.callback_note_on = enable;
      return true;
    }
    case address_info::Type::NoteOff: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      if(m_config.velocity_zero_is_note_off)
        chan.callback_note_on = enable;
      else
        chan.callback_note_off = enable;
      return true;
    }
    case address_info::Type::CC: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.callback_cc = enable;
      return true;
    }
    case address_info::Type::PC: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.callback_pc = enable;
      return true;
    }
    case address_info::Type::NoteOn_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.callback_note_on_N[adrinfo.note] = enable;
      return true;
    }
    case address_info::Type::NoteOff_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      if(m_config.velocity_zero_is_note_off)
        chan.callback_note_on_N[adrinfo.note] = enable;
      else
        chan.callback_note_off_N[adrinfo.note] = enable;
      return true;
    }
    case address_info::Type::CC_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.callback_cc_N[adrinfo.note] = enable;
      return true;
    }
    case address_info::Type::PC_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.callback_pc_N[adrinfo.note] = enable;
      return true;
    }
    case address_info::Type::PB: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.callback_pb = enable;
      return true;
    }

    default:
      // TODO do the non-N version
      return false;
  }

  return true;
}

bool midi_protocol::update(node_base& node)
{
  return false;
}

void midi_protocol::register_node_base(const ossia::net::node_base& n)
{
  ossia::net::iterate_all_children(
      (ossia::net::node_base*)&n, [this](ossia::net::parameter_base& adrs) {
        if(auto p = dynamic_cast<midi_parameter*>(&adrs))
          register_parameter(*p);
      });
}
void midi_protocol::unregister_node_base(const ossia::net::node_base& n)
{
  ossia::net::iterate_all_children(
      (ossia::net::node_base*)&n, [this](ossia::net::parameter_base& adrs) {
        if(auto p = dynamic_cast<midi_parameter*>(&adrs))
          unregister_parameter(*p);
      });
}

void midi_protocol::register_parameter_base(const ossia::net::parameter_base& adrs)
{
  if(auto p = dynamic_cast<const midi_parameter*>(&adrs))
    register_parameter(const_cast<midi_parameter&>(*p));
}
void midi_protocol::unregister_parameter_base(const ossia::net::parameter_base& adrs)
{
  if(auto p = dynamic_cast<const midi_parameter*>(&adrs))
    unregister_parameter(const_cast<midi_parameter&>(*p));
}

void midi_protocol::register_parameter(midi_parameter& adrs)
{
  auto adrs_ptr = &adrs;
  auto& adrinfo = adrs.info();
  switch(adrinfo.type)
  {
    case address_info::Type::NoteOn: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_note_on = adrs_ptr;
      break;
    }
    case address_info::Type::NoteOff: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_note_off = adrs_ptr;
      break;
    }
    case address_info::Type::CC: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_cc = adrs_ptr;
      break;
    }
    case address_info::Type::PC: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_pc = adrs_ptr;
      break;
    }
    case address_info::Type::NoteOn_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_note_on_N[adrinfo.note] = adrs_ptr;
      break;
    }
    case address_info::Type::NoteOff_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_note_off_N[adrinfo.note] = adrs_ptr;
      break;
    }
    case address_info::Type::CC_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_cc_N[adrinfo.note] = adrs_ptr;
      break;
    }
    case address_info::Type::PC_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_pc_N[adrinfo.note] = adrs_ptr;
      break;
    }
    case address_info::Type::PB: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_pb = adrs_ptr;
      break;
    }
    default:
      break;
  }
}

void midi_protocol::unregister_parameter(midi_parameter& adrs)
{
  auto& adrinfo = adrs.info();
  switch(adrinfo.type)
  {
    case address_info::Type::NoteOn: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_note_on = nullptr;
      break;
    }
    case address_info::Type::NoteOff: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_note_off = nullptr;
      break;
    }
    case address_info::Type::CC: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_cc = nullptr;
      break;
    }
    case address_info::Type::PC: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_pc = nullptr;
      break;
    }
    case address_info::Type::NoteOn_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_note_on_N[adrinfo.note] = nullptr;
      break;
    }
    case address_info::Type::NoteOff_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_note_off_N[adrinfo.note] = nullptr;
      break;
    }
    case address_info::Type::CC_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_cc_N[adrinfo.note] = nullptr;
      break;
    }
    case address_info::Type::PC_N: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_pc_N[adrinfo.note] = nullptr;
      break;
    }
    case address_info::Type::PB: {
      midi_channel& chan = m_channels[adrinfo.channel - 1];
      chan.param_pb = nullptr;
      break;
    }
    default:
      break;
  }
}

void midi_protocol::set_device(device_base& dev)
{
  // FIXME handle reassignment of device
  assert(!m_dev);
  m_dev = static_cast<midi_device*>(&dev);
  m_dev->on_node_created.connect<&midi_protocol::register_node_base>(this);
  m_dev->on_node_removing.connect<&midi_protocol::unregister_node_base>(this);
  m_dev->on_parameter_created.connect<&midi_protocol::register_parameter_base>(this);
  m_dev->on_parameter_removing.connect<&midi_protocol::unregister_parameter_base>(this);

  if(m_info.type == midi_info::Type::Input)
  {
    // Setup callbacks
    ossia::net::iterate_all_children(m_dev, [this](ossia::net::parameter_base& p) {
      register_parameter(dynamic_cast<midi_parameter&>(p));
    });
  }
}

void midi_protocol::value_callback(
    bool observed, parameter_base& param, const value& val)
{
  observed ? param.set_value(val) : param.set_value_quiet(val);

  m_dev->on_message(param);
}

void midi_protocol::on_conversion_error(const stdx::error& e)
{
  // This runs in the input callback: a device that keeps sending what cannot
  // be translated gets one line per kind of error, not one per message.
  static constexpr cmidi2_midi_conversion_result kinds[]{
      CMIDI2_CONVERSION_RESULT_OUT_OF_SPACE,
      CMIDI2_CONVERSION_RESULT_INVALID_SYSEX,
      CMIDI2_CONVERSION_RESULT_INVALID_DTE_SEQUENCE,
      CMIDI2_CONVERSION_RESULT_INVALID_STATUS,
      CMIDI2_CONVERSION_RESULT_INCOMPLETE_SYSEX7,
      CMIDI2_CONVERSION_RESULT_INVALID_INPUT};

  uint32_t bit = 1u << std::size(kinds);
  for(std::size_t i = 0; i < std::size(kinds); i++)
  {
    if(e == libremidi::from_cmidi2_result(kinds[i]))
    {
      bit = 1u << i;
      break;
    }
  }

  if(m_conversion_errors & bit)
    return;
  m_conversion_errors |= bit;

  const auto msg = e.message();
  ossia::logger().warn(
      "MIDI input '{}': a message could not be translated to MIDI 2 ({}). "
      "Further errors of this kind are not reported.",
      m_config.device_name, std::string_view(msg.data(), msg.size()));
}

void midi_protocol::midi_callback(libremidi::message&& mess)
{
  const auto n_bytes = mess.bytes.size();
  if(n_bytes == 0)
    return;

  if(m_logger.inbound_logger)
  {
    if(mess.bytes.size() >= 3)
      m_logger.inbound_logger->info(
          "MIDI in: {0} {1} {2}", mess.bytes[0], mess.bytes[1], mess.bytes[2]);
    else if(mess.bytes.size() == 2)
      m_logger.inbound_logger->info("MIDI in: {0} {1}", mess.bytes[0], mess.bytes[1]);
    else if(mess.bytes.size() == 1)
      m_logger.inbound_logger->info("MIDI in: {0}", mess.bytes[0]);
  }

  if(this->m_config.velocity_zero_is_note_off && n_bytes >= 3) {
    if(mess.get_message_type() == libremidi::message_type::NOTE_ON) {
      const auto status = mess.bytes[0];
      const auto vel = mess.bytes[2];
      if(vel == 0)
        mess.bytes[0] = (status & 0x0F) | 0x80;
    }
  }

  if(m_learning)
  {
    on_learn(mess);
    return;
  }

  if(mess.bytes[0] >= 0xF0 && !system_listeners.empty())
  {
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
    system_listeners.dispatch(
        std::span<const uint8_t>(mess.bytes.data(), mess.bytes.size()), now);
  }

  if(m_registers)
  {
    // System-exclusive arrives as all the SysEx7 packets it is made of.
    const auto err = this->to_midi2.convert_packets(
        mess.bytes.data(), mess.bytes.size(), mess.timestamp,
        [&](const libremidi::ump& u) { receive_ump(u); });
    if(err != stdx::error{}) [[unlikely]]
      on_conversion_error(err);
  }

  const auto chan = mess.get_channel();
  if(chan == 0)
    return;

  midi_channel& c = m_channels[chan - 1];
  switch(mess.get_message_type())
  {
    case libremidi::message_type::NOTE_ON:
      if(n_bytes < 3 || !ossia::valid_index(mess.bytes[1], c.note_on_N))
        break;
      c.note_on.first = mess.bytes[1];
      c.note_on.second = mess.bytes[2];
      c.note_on_N[c.note_on.first] = c.note_on.second;
      if(c.param_note_on)
      {
        std::vector<ossia::value> t{int32_t{c.note_on.first}, int32_t{c.note_on.second}};
        value_callback(c.callback_note_on, *c.param_note_on, ossia::value{std::move(t)});
      }
      if(c.param_note_on_N[c.note_on.first])
      {
        int32_t val{c.note_on_N[c.note_on.first]};
        value_callback(
            c.callback_note_on_N[c.note_on.first], *c.param_note_on_N[c.note_on.first],
            val);
      }
      break;
    case libremidi::message_type::NOTE_OFF:
      if(n_bytes < 3 || !ossia::valid_index(mess.bytes[1], c.note_off_N))
        break;
      c.note_off.first = mess.bytes[1];
      c.note_off.second = mess.bytes[2];
      c.note_off_N[c.note_off.first] = c.note_off.second;
      if(c.param_note_off)
      {
        std::vector<ossia::value> t{
            int32_t{c.note_off.first}, int32_t{c.note_off.second}};
        value_callback(
            c.callback_note_off, *c.param_note_off, ossia::value{std::move(t)});
      }
      if(c.param_note_off_N[c.note_off.first])
      {
        int32_t val{c.note_off_N[c.note_off.first]};
        value_callback(
            c.callback_note_off_N[c.note_off.first],
            *c.param_note_off_N[c.note_off.first], val);
      }
      break;
    case libremidi::message_type::CONTROL_CHANGE:
      if(n_bytes < 3 || !ossia::valid_index(mess.bytes[1], c.cc_N))
        break;
      c.cc.first = mess.bytes[1];
      c.cc.second = mess.bytes[2];
      c.cc_N[c.cc.first] = c.cc.second;
      if(c.param_cc)
      {
        std::vector<ossia::value> t{int32_t{c.cc.first}, int32_t{c.cc.second}};
        value_callback(c.callback_cc, *c.param_cc, ossia::value{std::move(t)});
      }
      if(c.param_cc_N[c.cc.first])
      {
        int32_t val{c.cc_N[c.cc.first]};
        value_callback(c.callback_cc_N[c.cc.first], *c.param_cc_N[c.cc.first], val);
      }
      break;
    case libremidi::message_type::PROGRAM_CHANGE:
      if(n_bytes < 2 || !ossia::valid_index(mess.bytes[1], c.param_pc_N))
        break;
      c.pc = mess.bytes[1];
      if(c.param_pc)
      {
        value_callback(c.callback_pc, *c.param_pc, int32_t{c.pc});
      }
      if(c.param_pc_N[c.pc])
      {
        value_callback(c.callback_pc_N[c.pc], *c.param_pc_N[c.pc], ossia::impulse{});
      }
      break;
    case libremidi::message_type::PITCH_BEND:
      if(n_bytes < 3)
        break;
      c.pb = mess.bytes[2] * 128 + mess.bytes[1];
      if(c.param_pb)
      {
        value_callback(c.callback_pb, *c.param_pb, int32_t{c.pb});
      }
      break;
    default:
      break;
  }
}

template <typename T, typename... Args>
midi_node* find_or_create(
    std::string_view name, midi_device& dev, midi_node& parent, Args&&... args)
{
  auto n = parent.find_child(name);
  if(!n)
    return parent.add_midi_node(
        std::make_unique<T>(std::forward<Args>(args)..., dev, parent));

  return dynamic_cast<midi_node*>(n);
}

void midi_protocol::on_learn(const libremidi::message& mess)
{
  const auto n_bytes = mess.bytes.size();
  const midi_size_t chan = mess.get_channel();
  if(chan == 0)
    return;

  const midi_channel& c = m_channels[chan - 1];
  auto channel_node = find_or_create<ossia::net::midi::channel_node>(
      midi_node_name(chan), *m_dev, *m_dev, false, chan);

  switch(mess.get_message_type())
  {
    case libremidi::message_type::NOTE_ON: {
      if(n_bytes < 3 || !ossia::valid_index(mess.bytes[1], c.param_note_on_N))
        break;
      auto node = find_or_create<generic_node>(
          "on", *m_dev, *channel_node,
          address_info{chan, address_info::Type::NoteOn, 0});
      register_parameter(static_cast<midi_parameter&>(*node->get_parameter()));

      auto n = mess.bytes[1];
      auto cld = find_or_create<generic_node>(
          midi_node_name(n), *m_dev, *node,
          address_info{chan, address_info::Type::NoteOn_N, n});
      auto& param = static_cast<midi_parameter&>(*cld->get_parameter());
      register_parameter(param);
      param.set_value(mess.bytes[2]);
      break;
    }

    case libremidi::message_type::NOTE_OFF: {
      if(n_bytes < 3 || !ossia::valid_index(mess.bytes[1], c.param_note_off_N))
        break;
      auto node = find_or_create<generic_node>(
          "off", *m_dev, *channel_node,
          address_info{chan, address_info::Type::NoteOff, 0});
      register_parameter(static_cast<midi_parameter&>(*node->get_parameter()));

      auto n = mess.bytes[1];
      auto cld = find_or_create<generic_node>(
          midi_node_name(n), *m_dev, *node,
          address_info{chan, address_info::Type::NoteOff_N, n});
      auto& param = static_cast<midi_parameter&>(*cld->get_parameter());
      register_parameter(param);
      param.set_value(mess.bytes[2]);
      break;
    }

    case libremidi::message_type::CONTROL_CHANGE: {
      if(n_bytes < 3 || !ossia::valid_index(mess.bytes[1], c.param_cc_N))
        break;
      auto node = find_or_create<generic_node>(
          "control", *m_dev, *channel_node,
          address_info{chan, address_info::Type::CC, 0});
      register_parameter(static_cast<midi_parameter&>(*node->get_parameter()));

      auto n = mess.bytes[1];
      auto cld = find_or_create<generic_node>(
          midi_node_name(n), *m_dev, *node,
          address_info{chan, address_info::Type::CC_N, n});
      auto& param = static_cast<midi_parameter&>(*cld->get_parameter());
      register_parameter(param);
      param.set_value(mess.bytes[2]);
      break;
    }

    case libremidi::message_type::PROGRAM_CHANGE: {
      if(n_bytes < 2 || !ossia::valid_index(mess.bytes[1], c.param_pc_N))
        break;
      auto node = find_or_create<generic_node>(
          "program", *m_dev, *channel_node,
          address_info{chan, address_info::Type::PC, 0});
      register_parameter(static_cast<midi_parameter&>(*node->get_parameter()));

      auto n = mess.bytes[1];
      auto cld = find_or_create<generic_node>(
          midi_node_name(n), *m_dev, *node,
          address_info{chan, address_info::Type::PC_N, n});
      register_parameter(static_cast<midi_parameter&>(*cld->get_parameter()));
      break;
    }

    case libremidi::message_type::PITCH_BEND: {
      auto node = find_or_create<generic_node>(
          "pitchbend", *m_dev, *channel_node,
          address_info{chan, address_info::Type::PB, 0});
      register_parameter(static_cast<midi_parameter&>(*node->get_parameter()));
      break;
    }
    default:
      break;
  }
}

std::vector<midi_info> midi_protocol::scan(libremidi::API api)
{
  api = midi_api(api);

  std::vector<midi_info> vec;

  libremidi::observer_configuration conf{};
  conf.track_hardware = true;
  conf.track_virtual = true;
  // A scan reports everything openable, and a MIDI-over-IP port -- a CoreMIDI
  // network session, an RTP-MIDI peer -- is as openable as any other.
  conf.track_network = true;

  libremidi::observer in{conf, libremidi::observer_configuration_for(api)};

  for(auto& port : in.get_input_ports())
    vec.emplace_back(port, false);
  for(auto& port : in.get_output_ports())
    vec.emplace_back(port, false);

  return vec;
}

void midi_protocol::push_value(const libremidi::message& m)
{
  if(m_output)
    m_output->send_message(m);
}

void midi_protocol::push_bytes(std::span<const uint8_t> bytes) noexcept
{
  if(m_output)
    m_output->send_message(bytes);
}

void midi_protocol::push_value(const libremidi::ump& m)
{
  if(m_output)
    m_output->send_ump(m);
}

std::optional<int> midi_protocol::stream_channel(const node_base& n) const noexcept
{
  if(auto chan = dynamic_cast<const channel_node*>(&n))
    return chan->channel;
  return std::nullopt;
}

void midi_protocol::enable_registration()
{
  m_registers = true;
}

bool midi_protocol::learning() const
{
  return m_learning;
}

void midi_protocol::set_learning(bool newLearn)
{
  m_learning = newLearn;
}
}
