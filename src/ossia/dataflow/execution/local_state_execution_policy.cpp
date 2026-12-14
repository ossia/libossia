#include "local_state_execution_policy.hpp"

#include <ossia/audio/audio_parameter.hpp>
#include <ossia/audio/audio_protocol.hpp>
#include <ossia/dataflow/execution/pull_visitors.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/typed_value.hpp>
#include <ossia/detail/apply.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/editor/state/state_element.hpp>
#include <ossia/network/common/value_mapping.hpp>
#include <ossia/network/dataspace/dataspace_visitors.hpp>
#include <ossia/protocols/midi/detail/midi_impl.hpp>
#include <ossia/protocols/midi/midi_device.hpp>
#include <ossia/protocols/midi/midi_protocol.hpp>

namespace ossia
{
local_state_execution_policy::local_state_execution_policy()
{
  m_valueState.reserve(100);
#if defined(OSSIA_PROTOCOL_AUDIO)
  m_audioState.reserve(8);
#endif

#if defined(OSSIA_PROTOCOL_MIDI)
  m_midiState.reserve(4);
#endif
}

local_state_execution_policy::~local_state_execution_policy() { }

void local_state_execution_policy::commit_common()
{
#if defined(OSSIA_PROTOCOL_AUDIO)
  // FIXME this does not look necessary?
  // Why not just push to the audio address
  for(auto& elt : m_audioState)
  {
    // An entry stays once its parameter was written to, and the parameter may
    // be gone since: only the ones written during this tick are touched.
    if(elt.second.get().empty())
      continue;
    elt.first->push_value(elt.second);

    for(auto& vec : elt.second.get())
      ossia::audio_buffer_pool::instance().release(std::move(vec));
    elt.second.get().clear();
  }
#endif

#if defined(OSSIA_PROTOCOL_MIDI)
  for(auto& elt : m_midiState)
  {
    if(!elt.second.empty())
    {
      auto proto = dynamic_cast<ossia::net::midi::midi_protocol*>(
          &elt.first->get_node().get_device().get_protocol());
      if(proto)
      {
        for(const auto& v : elt.second)
        {
          proto->push_value(v);
        }
      }
      elt.second.clear();
    }
  }
#endif
}

// Note: this should be combined with the code in the commit_ methods
// in order to handle both domain and unit conversion in a single place...

// Whether the port's unit and the parameter's are of the same dataspace, in
// which case the value is pushed as the quantity it is and the domains do not
// rescale it. A unit the parameter cannot read is dropped from the message so
// that the value goes through as it is.
static bool resolve_type(
    const ossia::net::parameter_base& param, const ossia::value_port& val,
    ossia::complex_type& type)
{
  type = val.effective_type();
  const ossia::unit_t* u = val.effective_unit();
  if(!u || !*u)
    return false;
  const ossia::unit_t& pu = param.get_unit();
  if(!pu)
    return false;
  if(ossia::check_units_convertible(*u, pu))
    return true;
  type = {};
  return false;
}

static void map_value_to_param(
    const ossia::net::parameter_base& param, const ossia::timed_value& v,
    const ossia::value_port& val, int idx,
    value_vector<std::pair<typed_value, int>>& out)
{
  auto& tgt_domain = param.get_domain();

  // The unit and index have to reach the message: commit() is where
  // ossia::message::launch() converts.
  ossia::complex_type type;
  const bool governed = resolve_type(param, val, type);
  const bool map_domain
      = val.index.empty() && !governed && bool(tgt_domain) && bool(val.domain);

  auto& ret = out.emplace_back(
                     std::piecewise_construct,
                     std::forward_as_tuple(v, val.index, type),
                     std::forward_as_tuple(idx))
                  .first;

  if(map_domain)
  {
    // Map to the target domain
    map_value(ret.value, ossia::destination_index{}, val.domain, tgt_domain);

    // Convert to the parameter type
    ossia::convert_inplace(ret.value, param.get_value_type());
  }
}

static ossia::typed_value map_value_to_param(
    const ossia::net::parameter_base& param, const ossia::timed_value& v,
    const ossia::value_port& val)
{
  ossia::complex_type type;
  const bool governed = resolve_type(param, val, type);
  ossia::typed_value ret{v, val.index, type};
  auto& tgt_domain = param.get_domain();
  if(!val.index.empty())
    goto def_case;

  if(!tgt_domain)
    goto def_case;

  if(!val.domain)
    goto def_case;

  if(governed)
    goto def_case;

  {
    // Map to the target domain
    map_value(ret.value, ossia::destination_index{}, val.domain, tgt_domain);

    // Convert to the parameter type
    ossia::convert_inplace(ret.value, param.get_value_type());
  }

def_case:
  return ret;
}

static ossia::typed_value map_value_to_param(
    const ossia::net::parameter_base& param, ossia::timed_value&& v,
    const ossia::value_port& val)
{
  ossia::complex_type type;
  const bool governed = resolve_type(param, val, type);
  auto& tgt_domain = param.get_domain();
  if(!val.index.empty())
    goto def_case;

  if(!tgt_domain)
    goto def_case;

  if(!val.domain)
    goto def_case;

  if(governed)
    goto def_case;

  {
    // Map to the target domain
    map_value(v.value, ossia::destination_index{}, val.domain, tgt_domain);

    // Convert to the parameter type
    auto vv = ossia::convert(std::move(v.value), param.get_value_type());

    return ossia::typed_value{std::move(vv), val.index, type};
  }

def_case:
  return ossia::typed_value{std::move(v), val.index, type};
}

void local_state_execution_policy::insert(
    ossia::net::parameter_base& param, const value_port& val)
{
  // Until the end: another node may write to the same address, or a new address
  // may move the messages of all the others.
  OSSIA_EXEC_STATE_LOCK_WRITE(*this);
  int idx = m_msgIndex;
  auto& st = m_valueState[&param];
  st.reserve(st.size() + val.get_data().size());

  // here reserve is a pessimization if we push only a few values...
  // just letting log2 growth do its job is much better.
  switch(val.mix_method)
  {
    case ossia::data_mix_method::mix_replace: {
      for(const ossia::timed_value& v : val.get_data())
      {
        auto it = ossia::find_if(st, [&](const std::pair<typed_value, int>& val) {
          return val.first.timestamp == v.timestamp;
        });
        if(it != st.end())
        {
          it->first = map_value_to_param(param, v, val);
        }
        else
        {
          map_value_to_param(param, v, val, idx++, st);
        }
      }
      break;
    }
    case ossia::data_mix_method::mix_append: {
      for(const auto& v : val.get_data())
      {
        map_value_to_param(param, v, val, idx++, st);
      }
      break;
    }
    case ossia::data_mix_method::mix_merge: {
      // TODO;
      break;
    }
  }
  m_msgIndex += val.get_data().size();
}

void local_state_execution_policy::insert(
    ossia::audio_parameter& param, const audio_port& v)
{
#if defined(OSSIA_PROTOCOL_AUDIO)
  OSSIA_EXEC_STATE_LOCK_WRITE(*this);
  auto [it, inserted] = m_audioState.try_emplace(&param);
  // It has the channels of what is written, not the default ones.
  if(inserted)
    it->second.set_channels(0);
  mix(v.get(), it->second.get());
#endif
}

void local_state_execution_policy::insert_feedback(
    ossia::audio_parameter& param, const audio_port& v)
{
#if defined(OSSIA_PROTOCOL_AUDIO)
  OSSIA_EXEC_STATE_LOCK_WRITE(*this);
  param.push_feedback(v);
#endif
}

void local_state_execution_policy::insert(
    ossia::net::midi::midi_parameter& param, const midi_port& v)
{
#if defined(OSSIA_PROTOCOL_MIDI)
  if(!v.messages.empty())
  {
    OSSIA_EXEC_STATE_LOCK_WRITE(*this);
    auto& vec = m_midiState[&param];
    vec.insert(vec.end(), v.messages.begin(), v.messages.end());
  }
#endif
}

struct state_exec_visitor
{
  ossia::local_state_execution_policy& e;
  void operator()(const ossia::state& st)
  {
    for(auto& msg : st)
      ossia::apply(*this, msg);
  }

  void operator()(const ossia::message& msg)
  {
    OSSIA_EXEC_STATE_LOCK_WRITE(e);
    e.m_valueState[&msg.dest.address()].emplace_back(
        ossia::typed_value{msg.message_value, msg.dest.index, msg.dest.unit},
        e.m_msgIndex++);
  }

  template <std::size_t N>
  void operator()(const ossia::piecewise_vec_message<N>& st)
  {
  }

  void operator()(const ossia::piecewise_message& st) { }

  void operator()(const ossia::monostate&) { }
};

static bool is_in(
    net::parameter_base& other,
    const ossia::hash_map<
        ossia::net::parameter_base*, value_vector<std::pair<typed_value, int>>>&
        container)
{
  auto it = container.find(&other);
  if(it == container.end())
    return false;
  return !it->second.empty();
}
static bool is_in(
    net::parameter_base& other,
    const ossia::hash_map<ossia::net::parameter_base*, value_vector<libremidi::ump>>&
        container)
{
#if defined(OSSIA_PROTOCOL_AUDIO)
  auto it = container.find(&other);
  if(it == container.end())
    return false;
  return !it->second.empty();
#else
  return false;
#endif
}
static bool is_in(
    net::parameter_base& other,
    const ossia::hash_map<ossia::audio_parameter*, audio_port>& container)
{
#if defined(OSSIA_PROTOCOL_AUDIO)
  // TODO dangerous
  auto it = container.find(static_cast<ossia::audio_parameter*>(&other));
  if(it == container.end())
    return false;
  return !it->second.empty();
#else
  return false;
#endif
}

bool local_state_execution_policy::in_local_scope(net::parameter_base& other) const
{
  OSSIA_EXEC_STATE_LOCK_READ(*this);
  return (
      is_in(other, m_valueState) || is_in(other, m_audioState)
      || is_in(other, m_midiState));
}

void local_state_execution_policy::clear_local_state()
{
  m_msgIndex = 0;
  /*
  for(auto& st : m_valueState)
    st.second.clear();
  for(auto& st : m_audioState)
    for(auto& samples : st.second.samples)
      samples.clear();
  for(auto& st : m_midiState)
    st.second.clear();
    */
}

bool local_state_execution_policy::find_and_copy(net::parameter_base& addr, inlet& in)
{
#if defined(OSSIA_PROTOCOL_AUDIO)
  if(in.which() == audio_port::which)
  {
    auto& audio = static_cast<ossia::audio_inlet&>(in);
    auto param = dynamic_cast<ossia::audio_parameter*>(&addr);
    if(!param)
      return false;
    OSSIA_EXEC_STATE_LOCK_READ(*this);
    auto it = m_audioState.find(param);
    if(it == m_audioState.end() || it->second.empty())
      return false;
    param->read_tick(
        audio.data.get(), &it->second, ossia::contains(audio.feedback_buses, param));
    return true;
  }
#endif
  return in.visit(local_pull_visitor{*this, &addr});
}
}
