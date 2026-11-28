#include "osc_commands.hpp"

#include <ossia/network/value/value_conversion.hpp>

#include <rapidjson/document.h>

namespace ossia::sync
{
namespace
{
std::string text(const ossia::value& v)
{
  if(v.get_type() == ossia::val_type::STRING)
    return ossia::convert<std::string>(v);
  if(v.get_type() == ossia::val_type::INT)
    return std::to_string(ossia::convert<int>(v));
  if(v.get_type() == ossia::val_type::FLOAT)
  {
    auto s = std::to_string(ossia::convert<float>(v));
    s.erase(s.find_last_not_of('0') + 1);
    if(s.ends_with('.'))
      s.pop_back();
    return s;
  }
  return {};
}

std::optional<message> parse_locate(const ossia::value& v, frame_rate rate)
{
  switch(v.get_type())
  {
    case ossia::val_type::STRING:
      if(auto t = parse_smpte(ossia::convert<std::string>(v), rate))
        return msg::locate{*t};
      return {};
    case ossia::val_type::FLOAT:
    case ossia::val_type::INT:
      return msg::locate{from_seconds(ossia::convert<double>(v), rate)};
    default:
      return {};
  }
}

bool parse_message(std::string_view m, osc_commands::command& c)
{
  using k = osc_commands::kind;
  if(m == "play")
    c.what = k::play;
  else if(m == "stop")
    c.what = k::stop;
  else if(m == "pause")
    c.what = k::pause;
  else if(m == "resume")
    c.what = k::resume;
  else if(m == "locate")
    c.what = k::locate;
  else if(m == "cue.go")
    c = {.what = k::cue, .action = msg::cue_action::go};
  else if(m == "cue.stop")
    c = {.what = k::cue, .action = msg::cue_action::stop};
  else if(m == "cue.load")
    c = {.what = k::cue, .action = msg::cue_action::load};
  else
    return false;
  return true;
}

bool parse_address(std::string_view a, std::vector<osc_commands::part>& parts)
{
  if(!a.starts_with('/'))
    return false;
  a.remove_prefix(1);
  while(!a.empty())
  {
    const auto slash = a.find('/');
    const auto p = a.substr(0, slash);
    if(p.empty())
      return false;
    osc_commands::part part;
    if(p == "{cue}")
      part.type = osc_commands::part::cue;
    else if(p == "{list}")
      part.type = osc_commands::part::list;
    else
      part.text = std::string{p};
    parts.push_back(std::move(part));
    if(slash == std::string_view::npos)
      break;
    a.remove_prefix(slash + 1);
  }
  return !parts.empty();
}

void fail(std::string* error, std::string what)
{
  if(error)
    *error = std::move(what);
}

osc_commands::kind kind_of(const message& m) noexcept
{
  using k = osc_commands::kind;
  return std::visit(
      [](const auto& v) {
    using T = std::decay_t<decltype(v)>;
    if constexpr(std::is_same_v<T, msg::play>)
      return k::play;
    else if constexpr(std::is_same_v<T, msg::stop>)
      return k::stop;
    else if constexpr(std::is_same_v<T, msg::pause>)
      return k::pause;
    else if constexpr(std::is_same_v<T, msg::resume>)
      return k::resume;
    else if constexpr(std::is_same_v<T, msg::locate>)
      return k::locate;
    else if constexpr(std::is_same_v<T, msg::cue>)
      return k::cue;
    else
      return k(0xFF);
  },
      m);
}
}

bool osc_commands::command::uses(decltype(part::type) t) const noexcept
{
  if(t == part::cue && value == value_kind::cue)
    return true;
  for(const auto& p : address)
    if(p.type == t)
      return true;
  return false;
}

std::optional<osc_commands>
osc_commands::from_json(std::string_view json, std::string* error)
{
  rapidjson::Document doc;
  doc.Parse(json.data(), json.size());
  if(doc.HasParseError() || !doc.IsObject())
  {
    fail(error, "not a JSON object");
    return {};
  }
  osc_commands res;
  if(auto it = doc.FindMember("name"); it != doc.MemberEnd() && it->value.IsString())
    res.m_name = it->value.GetString();
  auto cmds = doc.FindMember("commands");
  if(cmds == doc.MemberEnd() || !cmds->value.IsArray())
  {
    fail(error, "no \"commands\" array");
    return {};
  }
  int index = 0;
  for(const auto& e : cmds->value.GetArray())
  {
    const std::string where = "command " + std::to_string(index++);
    if(!e.IsObject())
    {
      fail(error, where + ": not an object");
      return {};
    }
    command c;
    auto m = e.FindMember("message");
    if(m == e.MemberEnd() || !m->value.IsString()
       || !parse_message(m->value.GetString(), c))
    {
      fail(error, where + ": unknown \"message\"");
      return {};
    }
    std::string_view address;
    for(auto [key, send, receive] :
        {std::tuple{"address", true, true}, std::tuple{"send", true, false},
         std::tuple{"receive", false, true}})
    {
      if(auto a = e.FindMember(key); a != e.MemberEnd() && a->value.IsString())
      {
        address = a->value.GetString();
        c.send = send;
        c.receive = receive;
      }
    }
    if(!parse_address(address, c.address))
    {
      fail(error, where + ": no \"address\", \"send\" or \"receive\" starting with /");
      return {};
    }
    if(auto v = e.FindMember("value"); v != e.MemberEnd())
    {
      const std::string_view s = v->value.IsString() ? v->value.GetString() : "";
      if(s == "{cue}")
        c.value = value_kind::cue;
      else if(s == "{smpte}")
        c.value = value_kind::smpte;
      else
      {
        fail(error, where + ": \"value\" is \"{cue}\" or \"{smpte}\"");
        return {};
      }
    }
    if((c.what == kind::locate) != (c.value == value_kind::smpte))
    {
      fail(error, where + ": a locate, and only it, has the value \"{smpte}\"");
      return {};
    }
    if(c.what != kind::cue && (c.uses(part::cue) || c.uses(part::list)))
    {
      fail(error, where + ": {cue} and {list} are for cues");
      return {};
    }
    res.m_commands.push_back(std::move(c));
  }
  return res;
}

std::optional<ossia::net::full_parameter_data>
osc_commands::format(const message& m, frame_rate) const
{
  const auto k = kind_of(m);
  const auto* cue = std::get_if<msg::cue>(&m);
  const bool has_cue = cue && !cue->number.empty();
  const bool has_list = cue && !cue->list.empty();

  const command* found{};
  for(int pass = 0; pass < 2 && !found; pass++)
  {
    for(const auto& c : m_commands)
    {
      if(!c.send || c.what != k || (cue && c.action != cue->action))
        continue;
      if(c.uses(part::cue) != has_cue)
        continue;
      if(c.uses(part::list) && !has_list)
        continue;
      if(pass == 0 && has_list && !c.uses(part::list))
        continue;
      found = &c;
      break;
    }
  }
  if(!found)
    return {};

  std::string address;
  for(const auto& p : found->address)
  {
    address += '/';
    switch(p.type)
    {
      case part::literal:
        address += p.text;
        break;
      case part::cue:
        address += cue->number.view();
        break;
      case part::list:
        address += cue->list.view();
        break;
    }
  }
  ossia::value v{ossia::impulse{}};
  if(found->value == value_kind::cue)
    v = std::string{cue->number.view()};
  else if(found->value == value_kind::smpte)
    v = to_string(std::get<msg::locate>(m).time);
  return ossia::net::full_parameter_data{std::move(address), std::move(v)};
}

std::optional<message>
osc_commands::parse(std::string_view address, const ossia::value& v, frame_rate rate) const
{
  for(const auto& c : m_commands)
  {
    if(!c.receive)
      continue;
    std::string_view rest = address;
    if(!rest.starts_with('/'))
      continue;
    rest.remove_prefix(1);
    std::string_view cue_part, list_part;
    bool ok = true;
    for(const auto& p : c.address)
    {
      if(rest.empty())
      {
        ok = false;
        break;
      }
      const auto slash = rest.find('/');
      const auto here = rest.substr(0, slash);
      rest = slash == std::string_view::npos ? std::string_view{} : rest.substr(slash + 1);
      if(here.empty())
      {
        ok = false;
        break;
      }
      if(p.type == part::literal && here != p.text)
      {
        ok = false;
        break;
      }
      if(p.type == part::cue)
        cue_part = here;
      else if(p.type == part::list)
        list_part = here;
    }
    if(!ok || !rest.empty())
      continue;

    switch(c.what)
    {
      case kind::play:
        return msg::play{};
      case kind::stop:
        return msg::stop{};
      case kind::pause:
        return msg::pause{};
      case kind::resume:
        return msg::resume{};
      case kind::locate:
        return parse_locate(v, rate);
      case kind::cue: {
        msg::cue m;
        m.action = c.action;
        if(c.value == value_kind::cue)
        {
          const auto n = text(v);
          m.number = cue_id{n};
        }
        else
        {
          m.number = cue_id{cue_part};
        }
        m.list = cue_id{list_part};
        return m;
      }
    }
  }
  return {};
}
}
