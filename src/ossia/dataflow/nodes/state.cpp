#include <ossia/dataflow/nodes/state.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/detail/apply.hpp>
#include <ossia/detail/logger.hpp>
#include <ossia/editor/state/detail/state_flatten_visitor.hpp>

namespace ossia::nodes
{
state_writer::state_writer(const ossia::state& other)
    : data{other}
{
}

state_writer::state_writer(ossia::state&& other)
    : data{std::move(other)}
{
}

state_writer::~state_writer() = default;

void state_writer::run(const ossia::token_request&, ossia::exec_state_facade e) noexcept
{
  if(std::exchange(only_events, false)) [[unlikely]]
    launch_events();
  else
    data.launch();
  for(auto& ctrl : controls)
    ctrl.launch();
  // e.insert(data);
}

void state_writer::write_inlets(int32_t sample, bool only_values) noexcept
{
  if(inlets.empty() || !execution)
    return;
  for(const auto& [target, value] : inlets)
    if(!only_values || !value.target<ossia::impulse>())
      target.write(value, sample, *execution);
  if(written)
    written();
}

void state_writer::write_inlet_events(int32_t sample) noexcept
{
  if(!execution)
    return;
  bool any = false;
  for(const auto& [target, value] : inlets)
  {
    if(value.target<ossia::impulse>())
    {
      target.write(value, sample, *execution);
      any = true;
    }
  }
  if(any && written)
    written();
}

void state_writer::request_scenes(int32_t sample) noexcept
{
  for(const auto& [weak, message] : scenes)
  {
    if(const auto clock = weak.lock())
    {
      auto request = message;
      request.sample = sample;
      clock->request(request);
    }
  }
}

void state_writer::write_others(int32_t sample) noexcept
{
  for(const auto& [target, value] : others)
    target->write(value, sample);
}

namespace
{
template <typename F>
void for_each_message(const ossia::state& st, F&& f)
{
  for(const auto& elt : st)
  {
    if(auto sub = elt.target<ossia::state>())
      for_each_message(*sub, f);
    else if(elt)
      f(elt);
  }
}

struct describe_message
{
  seek_value& v;
  bool operator()(const ossia::message& m) const noexcept
  {
    v.target = &m.dest.value.get();
    v.partial = !m.dest.index.empty();
    v.part = &m.dest;
    return m.message_value.valid() && !m.message_value.target<ossia::impulse>();
  }
  bool operator()(const ossia::piecewise_message& m) const noexcept
  {
    v.target = &m.address.get();
    v.partial = true;
    v.part = nullptr;
    return true;
  }
  template <std::size_t N>
  bool operator()(const ossia::piecewise_vec_message<N>& m) const noexcept
  {
    v.target = &m.address.get();
    v.partial = !m.used_values.all();
    v.part = nullptr;
    return true;
  }
  bool operator()(const ossia::state&) const noexcept { return false; }
  bool operator()(const ossia::monostate&) const noexcept { return false; }
};

void send_message(const seek_value& v, int32_t, ossia::state* into)
{
  const auto& elt = *static_cast<const ossia::state_element*>(v.item);
  if(into)
    merge_flatten_and_filter(*into, elt);
  else if(auto m = elt.target<ossia::message>())
    push_message(m->dest, m->message_value);
  else
    launch(const_cast<ossia::state_element&>(elt));
}

void send_inlet(const seek_value& v, int32_t sample, ossia::state*)
{
  auto& writer = *static_cast<const state_writer*>(v.owner);
  const auto& [target, value] = *static_cast<const inlet_message*>(v.item);
  target.write(value, sample, *writer.execution);
  if(writer.written)
    const_cast<state_writer&>(writer).written();
}
}

state_seek::state_seek(
    const ossia::state& data, const std::vector<inlet_message>& inlets,
    const std::vector<scene_message>& asked)
{
  std::size_t n = inlets.size();
  for_each_message(data, [&](const auto&) { n++; });
  values.resize(n);
  scenes.resize(asked.size());
}

void state_writer::make_seek_room()
{
  std::size_t n = inlets.size();
  for_each_message(data, [&](const auto&) { n++; });
  if(seek.values.size() < n || seek.scenes.size() < scenes.size()) [[unlikely]]
    seek = state_seek{data, inlets, scenes};
}

void state_writer::launch_events()
{
  for_each_message(data, [](const ossia::state_element& elt) {
    seek_value v;
    if(!ossia::visit(describe_message{v}, elt))
      launch(const_cast<ossia::state_element&>(elt));
  });
}

void state_writer::held(ossia::seek_order when, sent_by who) noexcept
{
  const bool plays = state() == node_state::active;
  if(plays)
    make_seek_room();
  if(who == sent_by::seek_only_values)
    seek.sends_values = plays;
  if(!plays)
    return;

  when.node = graph_order;
  when.index = 0;
  when.by_node = when.before == 0;
  const auto add = [&](const seek_value& v) {
    auto& slot = seek.values[when.index];
    if(seek_scope::add(slot, when))
    {
      slot.target = v.target;
      slot.part = v.part;
      slot.partial = v.partial;
      slot.owner = this;
      slot.item = v.item;
      slot.send = v.send;
      slot.by_owner = who == sent_by::tick;
    }
  };
  for_each_message(data, [&](const ossia::state_element& elt) {
    seek_value v{.item = &elt, .send = send_message};
    if(ossia::visit(describe_message{v}, elt))
      add(v);
    when.index++;
  });
  for(const auto& m : inlets)
  {
    if(execution && m.value.valid() && !m.value.target<ossia::impulse>())
      add({.target = m.target.inlet, .item = &m, .send = send_inlet});
    when.index++;
  }

  if(who != sent_by::seek)
    return;
  when.index = 0;
  for(const auto& m : scenes)
  {
    auto& slot = seek.scenes[when.index];
    if(const auto clock = m.clock.lock())
    {
      slot.clock = clock.get();
      slot.request = &m.request;
      seek_scope::add(slot, when);
    }
    when.index++;
  }
}

void state_writer::send_reached(int32_t sample, ossia::state& parts) noexcept
{
  // Looked for again: the messages may have been replaced since the seek
  const bool plays = state() == node_state::active;
  std::size_t index = 0;
  const auto send = [&](const void* item, auto* function) {
    if(index >= seek.values.size())
      return;
    auto& v = seek.values[index++];
    if(v.status != seek_value::waiting)
      return;
    v.status = seek_value::dropped;
    if(!plays)
      return;
    try
    {
      v.item = item;
      function(v, sample, v.shared ? &parts : nullptr);
    }
    catch(const std::exception& e)
    {
      ossia::logger().error("A value could not be sent: {}", e.what());
    }
  };
  for_each_message(data, [&](const ossia::state_element& elt) {
    seek_value v;
    if(ossia::visit(describe_message{v}, elt))
      send(&elt, send_message);
    else
      index++;
  });
  for(const auto& m : inlets)
    send(&m, send_inlet);
}

void state_writer::forget_reached() noexcept
{
  for(auto& v : seek.values)
    if(v.status == seek_value::waiting)
      v.status = seek_value::dropped;
}

state_process::state_process(std::shared_ptr<state_writer> writer)
    : node_process{std::move(writer)}
{
}

state_process::~state_process() = default;

void state_process::state(const ossia::token_request& tok)
{
  const auto& writer = static_cast<const state_writer&>(*node);
  if(!writer.inlets.empty() || !writer.scenes.empty() || !writer.others.empty())
    [[unlikely]]
    state_early(tok);
  else
    node->request(tok);
}

void state_process::state_early(const ossia::token_request& tok)
{
  auto& writer = static_cast<state_writer&>(*node);
  if(writer.state() == node_state::active)
  {
    if(writer.only_events) [[unlikely]]
      writer.write_inlet_events(tok.start_sample);
    else
      writer.write_inlets(tok.start_sample);
    writer.request_scenes(tok.start_sample + std::max<int32_t>(tok.length_sample, 0));
    writer.write_others(tok.start_sample);
  }
  writer.request(tok);
}

std::string ossia::nodes::state_writer::label() const noexcept
{
  return "state";
}
}
