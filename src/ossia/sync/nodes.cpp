#include "nodes.hpp"

#include <ossia/network/base/node.hpp>
#include <ossia/network/common/device_parameter.hpp>
#include <ossia/network/base/node_functions.hpp>
#include <ossia/network/base/parameter.hpp>
#include <ossia/network/value/value_conversion.hpp>

#include <array>
#include <functional>
#include <cstdio>

namespace ossia::sync
{
namespace
{
template <class... Ts>
struct overloaded : Ts...
{
  using Ts::operator()...;
};
constexpr std::array<std::string_view, 7> cue_names{
    "go", "stop", "resume", "timed_go", "load", "release", "go_jam_clock"};
constexpr std::array<std::string_view, 11> show_names{
    "all_off",    "restore",    "reset",     "standby_next", "standby_previous",
    "sequence_next", "sequence_previous", "open_list", "close_list", "open_path",
    "close_path"};
constexpr std::array<std::string_view, 6> clock_names{
    "start", "stop", "zero", "set", "chase_on", "chase_off"};

struct transport_node
{
  std::string_view name;
  ossia::val_type type;
};
constexpr std::array<transport_node, 17> transport_nodes{{
    {"play", ossia::val_type::IMPULSE},
    {"stop", ossia::val_type::IMPULSE},
    {"pause", ossia::val_type::IMPULSE},
    {"resume", ossia::val_type::IMPULSE},
    {"deferred_play", ossia::val_type::IMPULSE},
    {"fast_forward", ossia::val_type::IMPULSE},
    {"rewind", ossia::val_type::IMPULSE},
    {"record_start", ossia::val_type::IMPULSE},
    {"record_stop", ossia::val_type::IMPULSE},
    {"record_pause", ossia::val_type::IMPULSE},
    {"eject", ossia::val_type::IMPULSE},
    {"chase", ossia::val_type::BOOL},
    {"reset", ossia::val_type::IMPULSE},
    {"locate", ossia::val_type::STRING},
    {"locate_quarters", ossia::val_type::FLOAT},
    {"shuttle", ossia::val_type::FLOAT},
    {"step", ossia::val_type::INT},
}};

ossia::value text(std::string_view s)
{
  return std::string{s};
}

ossia::value cue_value(const msg::cue& c)
{
  std::vector<ossia::value> v{
      text(c.number.view()), text(c.list.view()), text(c.path.view())};
  if(c.action == msg::cue_action::timed_go)
    v.push_back(float(c.time));
  return v;
}

std::string str(const ossia::value& v, std::size_t i)
{
  if(auto l = v.target<std::vector<ossia::value>>())
    return i < l->size() ? ossia::convert<std::string>((*l)[i]) : std::string{};
  return i == 0 ? ossia::convert<std::string>(v) : std::string{};
}

double num(const ossia::value& v, std::size_t i)
{
  if(auto l = v.target<std::vector<ossia::value>>())
    return i < l->size() ? ossia::convert<double>((*l)[i]) : 0.;
  return i == 0 ? ossia::convert<double>(v) : 0.;
}

template <std::size_t N>
int index_of(const std::array<std::string_view, N>& names, std::string_view n)
{
  for(std::size_t i = 0; i < N; i++)
    if(names[i] == n)
      return int(i);
  return -1;
}

//! Written by the host: to the endpoint, never to the device's own protocol;
//! set when received: to the listeners only
class sync_parameter final : public ossia::net::device_parameter
{
public:
  sync_parameter(
      ossia::net::node_base& node, ossia::val_type t, ossia::access_mode access,
      std::function<void(const ossia::value&)> written)
      : device_parameter{node, t, ossia::bounding_mode::FREE, access, {}}
      , m_written{std::move(written)}
  {
    set_repetition_filter(ossia::repetition_filter::OFF);
  }

  ossia::net::parameter_base& push_value(const ossia::value& v) override
  {
    set_value(v);
    if(m_written)
      m_written(v);
    return *this;
  }
  ossia::net::parameter_base& push_value(ossia::value&& v) override { return push_value(v); }
  ossia::net::parameter_base& push_value() override
  {
    if(m_written)
      m_written(value());
    return *this;
  }

private:
  std::function<void(const ossia::value&)> m_written;
};

ossia::net::parameter_base* make_parameter(
    ossia::net::node_base& n, ossia::val_type t, ossia::access_mode access,
    std::function<void(const ossia::value&)> written = {})
{
  auto p = std::make_unique<sync_parameter>(n, t, access, std::move(written));
  auto ptr = p.get();
  n.set_parameter(std::move(p));
  return ptr;
}

ossia::val_type command_type(std::string_view path)
{
  for(auto& t : transport_nodes)
    if(t.name == path)
      return t.type;
  if(path == "macro" || path == "show_load" || path == "soft_key")
    return ossia::val_type::INT;
  if(path == "key")
    return ossia::val_type::STRING;
  return ossia::val_type::LIST;
}
}

std::optional<std::pair<std::string, ossia::value>> to_node(const message& m) noexcept
try
{
  using R = std::optional<std::pair<std::string, ossia::value>>;
  return std::visit(
      overloaded{
          [](const msg::play&) -> R { return {{"play", ossia::impulse{}}}; },
          [](const msg::stop&) -> R { return {{"stop", ossia::impulse{}}}; },
          [](const msg::pause&) -> R { return {{"pause", ossia::impulse{}}}; },
          [](const msg::resume&) -> R { return {{"resume", ossia::impulse{}}}; },
          [](const msg::deferred_play&) -> R {
    return {{"deferred_play", ossia::impulse{}}};
  },
          [](const msg::fast_forward&) -> R {
    return {{"fast_forward", ossia::impulse{}}};
  },
          [](const msg::rewind&) -> R { return {{"rewind", ossia::impulse{}}}; },
          [](const msg::record_start&) -> R {
    return {{"record_start", ossia::impulse{}}};
  },
          [](const msg::record_stop&) -> R { return {{"record_stop", ossia::impulse{}}}; },
          [](const msg::record_pause&) -> R {
    return {{"record_pause", ossia::impulse{}}};
  },
          [](const msg::eject&) -> R { return {{"eject", ossia::impulse{}}}; },
          [](const msg::chase& c) -> R { return {{"chase", c.enable}}; },
          [](const msg::reset&) -> R { return {{"reset", ossia::impulse{}}}; },
          [](const msg::locate& l) -> R { return {{"locate", to_string(l.time)}}; },
          [](const msg::locate_quarters& l) -> R {
    return {{"locate_quarters", float(l.quarters)}};
  },
          [](const msg::shuttle& s) -> R { return {{"shuttle", float(s.speed)}}; },
          [](const msg::step& s) -> R { return {{"step", s.steps}}; },
          [](const msg::cue& c) -> R {
    return {{"cue/" + std::string{cue_names[std::size_t(c.action)]}, cue_value(c)}};
  },
          [](const msg::show& s) -> R {
    return {
        {"show/" + std::string{show_names[std::size_t(s.action)]},
         std::vector<ossia::value>{text(s.list.view())}}};
  },
          [](const msg::set& s) -> R {
    return {{"set", std::vector<ossia::value>{s.control, s.value, float(s.time)}}};
  },
          [](const msg::macro& s) -> R { return {{"macro", s.number}}; },
          [](const msg::show_load& s) -> R { return {{"show_load", s.number}}; },
          [](const msg::key& s) -> R { return {{"key", std::string(1, s.character)}}; },
          [](const msg::soft_key& s) -> R { return {{"soft_key", s.number}}; },
          [](const msg::clock& c) -> R {
    std::vector<ossia::value> v{text(c.list.view())};
    if(c.action == msg::clock_action::set)
      v.insert(v.begin(), to_string(c.time));
    return {{"clock/" + std::string{clock_names[std::size_t(c.action)]}, std::move(v)}};
  }},
      m);
}
catch(...)
{
  return std::nullopt;
}

std::optional<message>
from_node(std::string_view path, const ossia::value& v, frame_rate rate) noexcept
try
{
  if(path == "play")
    return msg::play{};
  if(path == "stop")
    return msg::stop{};
  if(path == "pause")
    return msg::pause{};
  if(path == "resume")
    return msg::resume{};
  if(path == "deferred_play")
    return msg::deferred_play{};
  if(path == "fast_forward")
    return msg::fast_forward{};
  if(path == "rewind")
    return msg::rewind{};
  if(path == "record_start")
    return msg::record_start{};
  if(path == "record_stop")
    return msg::record_stop{};
  if(path == "record_pause")
    return msg::record_pause{};
  if(path == "eject")
    return msg::eject{};
  if(path == "chase")
    return msg::chase{ossia::convert<bool>(v)};
  if(path == "reset")
    return msg::reset{};
  if(path == "locate")
  {
    if(auto t = parse_smpte(ossia::convert<std::string>(v), rate))
      return msg::locate{*t};
    return std::nullopt;
  }
  if(path == "locate_quarters")
    return msg::locate_quarters{ossia::convert<double>(v)};
  if(path == "shuttle")
    return msg::shuttle{ossia::convert<double>(v)};
  if(path == "step")
    return msg::step{ossia::convert<int>(v)};
  if(path == "set")
    return msg::set{int(num(v, 0)), int(num(v, 1)), num(v, 2)};
  if(path == "macro")
    return msg::macro{ossia::convert<int>(v)};
  if(path == "show_load")
    return msg::show_load{ossia::convert<int>(v)};
  if(path == "soft_key")
    return msg::soft_key{ossia::convert<int>(v)};
  if(path == "key")
  {
    const auto s = ossia::convert<std::string>(v);
    return s.empty() ? std::nullopt : std::optional<message>{msg::key{s[0]}};
  }
  if(path.starts_with("cue/"))
  {
    const int a = index_of(cue_names, path.substr(4));
    if(a < 0)
      return std::nullopt;
    msg::cue c;
    c.action = msg::cue_action(a);
    c.number = cue_id{str(v, 0)};
    c.list = cue_id{str(v, 1)};
    c.path = cue_id{str(v, 2)};
    c.time = num(v, 3);
    return c;
  }
  if(path.starts_with("show/"))
  {
    const int a = index_of(show_names, path.substr(5));
    if(a < 0)
      return std::nullopt;
    return msg::show{msg::show_action(a), cue_id{str(v, 0)}};
  }
  if(path.starts_with("clock/"))
  {
    const int a = index_of(clock_names, path.substr(6));
    if(a < 0)
      return std::nullopt;
    msg::clock c;
    c.action = msg::clock_action(a);
    if(c.action == msg::clock_action::set)
    {
      if(auto t = parse_smpte(str(v, 0), rate))
        c.time = *t;
      c.list = cue_id{str(v, 1)};
    }
    else
    {
      c.list = cue_id{str(v, 0)};
    }
    return c;
  }
  return std::nullopt;
}
catch(...)
{
  return std::nullopt;
}

std::vector<std::string> command_nodes(const command_families& f)
{
  std::vector<std::string> n;
  if(f.transport)
    for(auto& t : transport_nodes)
      n.emplace_back(t.name);
  if(f.cues)
    for(auto c : cue_names)
      n.push_back("cue/" + std::string{c});
  if(f.show)
    for(auto c : show_names)
      n.push_back("show/" + std::string{c});
  if(f.set)
    n.emplace_back("set");
  if(f.macro)
    n.emplace_back("macro");
  if(f.show_load)
    n.emplace_back("show_load");
  if(f.key)
    n.emplace_back("key");
  if(f.soft_key)
    n.emplace_back("soft_key");
  if(f.clock)
    for(auto c : clock_names)
      n.push_back("clock/" + std::string{c});
  return n;
}

endpoint_nodes::endpoint_nodes(
    ossia::net::node_base& root, std::shared_ptr<endpoint> ep,
    endpoint_nodes_options opts)
    : m_ep{std::move(ep)}
    , m_opts{std::move(opts)}
{
  m_node = &ossia::net::find_or_create_node(root, m_opts.name);
  m_node->about_to_be_deleted.connect<&endpoint_nodes::on_deleted>(*this);

  const auto access = m_opts.send && m_opts.receive ? ossia::access_mode::BI
                      : m_opts.send                 ? ossia::access_mode::SET
                                                    : ossia::access_mode::GET;
  if(m_opts.send || m_opts.receive)
  {
    for(auto& path : command_nodes(m_opts.commands))
    {
      auto& n = ossia::net::find_or_create_node(*m_node, path);
      auto p = make_parameter(
          n, command_type(path), access,
          m_opts.send ? std::function<void(const ossia::value&)>{[this, path](
                                                                     const ossia::value& v) {
        on_written(path, v);
      }}
                      : std::function<void(const ossia::value&)>{});
      m_commands.push_back({path, p});
    }
  }
  if(m_opts.receive && !m_commands.empty())
  {
    m_device = make_parameter(
        ossia::net::find_or_create_node(*m_node, "device"), ossia::val_type::INT,
        ossia::access_mode::GET);
  }
  if(m_opts.clock)
  {
    auto make = [&](ossia::net::node_base& n, ossia::val_type t) {
      return make_parameter(n, t, ossia::access_mode::GET);
    };
    m_clock.text = make(*m_node, ossia::val_type::STRING);
    m_clock.position
        = make(ossia::net::find_or_create_node(*m_node, "position"), ossia::val_type::FLOAT);
    m_clock.running
        = make(ossia::net::find_or_create_node(*m_node, "running"), ossia::val_type::BOOL);
    m_clock.rate
        = make(ossia::net::find_or_create_node(*m_node, "rate"), ossia::val_type::STRING);
    m_clock.tempo
        = make(ossia::net::find_or_create_node(*m_node, "tempo"), ossia::val_type::FLOAT);
  }
}

endpoint_nodes::~endpoint_nodes()
{
  if(!m_node)
    return;
  m_node->about_to_be_deleted.disconnect<&endpoint_nodes::on_deleted>(*this);
  auto node = m_node;
  m_node = nullptr;
  if(auto parent = node->get_parent())
    parent->remove_child(*node);
}

void endpoint_nodes::on_deleted(const ossia::net::node_base&)
{
  m_node = nullptr;
  m_commands.clear();
  m_device = nullptr;
  m_clock = {};
}

void endpoint_nodes::on_written(const std::string& path, const ossia::value& v)
{
  if(auto m = from_node(path, v, m_opts.rate))
    m_ep->send_command({m_opts.device, *m});
}

void endpoint_nodes::poll()
{
  if(!m_node)
    return;
  if(m_opts.receive)
  {
    addressed_message m;
    while(m_ep->pop_command(m))
    {
      auto n = to_node(m.msg);
      if(!n)
        continue;
      for(auto& c : m_commands)
      {
        if(c.path == n->first)
        {
          c.param->set_value(std::move(n->second));
          if(m_device)
            m_device->set_value(int(m.device));
          break;
        }
      }
    }
  }
  if(m_clock.text)
  {
    const auto s = m_ep->source();
    if(!s.valid)
    {
      if(m_last.valid && m_clock.running->value() != ossia::value{false})
        m_clock.running->set_value(false);
      m_last = s;
      return;
    }
    const int64_t now = host_now_ns();
    const bool fresh = now - s.host_ns < int64_t(250'000'000);
    const bool running = s.running && fresh;
    const double pos = fresh ? s.position_at(now) : s.position;
    if(s.domain == time_domain::seconds)
    {
      m_clock.text->set_value(to_string(from_seconds(std::max(pos, 0.), s.rate)));
      m_clock.rate->set_value(std::string{rate_name(s.rate)});
    }
    else
    {
      char buf[32];
      std::snprintf(buf, sizeof(buf), "%.2f", pos);
      m_clock.text->set_value(std::string{buf});
    }
    m_clock.position->set_value(float(pos));
    if(m_clock.running->value() != ossia::value{running})
      m_clock.running->set_value(running);
    if(s.domain == time_domain::quarters
       && m_clock.tempo->value() != ossia::value{float(s.tempo)})
      m_clock.tempo->set_value(float(s.tempo));
    m_last = s;
  }
}
}
