#include <ossia/editor/scenario/launch_trigger.hpp>

namespace ossia
{
launch_trigger::launch_trigger() = default;

launch_trigger::~launch_trigger()
{
  unsubscribe(m_press);
  unsubscribe(m_release);
}

void launch_trigger::listen(ossia::expression_ptr press, ossia::expression_ptr release)
{
  set(std::move(press), std::move(release), false);
}

void launch_trigger::listen_again(
    ossia::expression_ptr press, ossia::expression_ptr release)
{
  set(std::move(press), std::move(release), true);
}

void launch_trigger::set(
    ossia::expression_ptr press, ossia::expression_ptr release, bool again)
{
  // No message comes here from then on, until the new ones are listened to.
  unsubscribe(m_press);
  unsubscribe(m_release);
  std::swap(m_press.expression, press);
  std::swap(m_release.expression, release);
  for(auto s : {&m_press, &m_release})
  {
    s->known = again && s->known;
    s->level = s->known && s->expression && expressions::evaluate(*s->expression);
  }
  if(!(again && m_release.expression) && !m_press.level)
    m_state.fetch_and(~is_up, std::memory_order_release);
  for(auto s : {&m_press, &m_release})
    if(s->expression)
      subscribe(*s, *s->expression);
}

// Not through the callbacks of the expression itself: removing them takes the
// locks from the root to the addresses, while a message takes them the other way.
void launch_trigger::subscribe(side& s, expressions::expression_base& e)
{
  if(auto atom = e.target<expressions::expression_atom>())
  {
    for(auto operand : {&atom->get_first_operand(), &atom->get_second_operand()})
      if(auto d = operand->target<ossia::destination>())
      {
        auto& p = d->address();
        s.addresses.push_back(
            {&p, p.add_callback([this, &s](const ossia::value&) { changed(s); })});
      }
  }
  else if(e.target<expressions::expression_pulse>())
  {
    s.pulses.push_back(
        {&e, expressions::add_callback(e, [this, &s](bool) { changed(s); })});
  }
  else if(auto both = e.target<expressions::expression_composition>())
  {
    subscribe(s, both->get_first_operand());
    subscribe(s, both->get_second_operand());
  }
  else if(auto no = e.target<expressions::expression_not>())
  {
    subscribe(s, no->get_expression());
  }
}

void launch_trigger::unsubscribe(side& s)
{
  for(auto& a : s.addresses)
    a.parameter->remove_callback(a.callback);
  s.addresses.clear();
  for(auto& p : s.pulses)
    expressions::remove_callback(*p.expression, p.callback);
  s.pulses.clear();
}

// No update: it would forget the pulses and may ask the addresses for a value.
bool launch_trigger::side::evaluate() noexcept
{
  known = true;
  const bool was = level;
  level = expressions::evaluate(*expression);
  const bool became = level && !was;
  if(level)
  {
    expressions::reset(*expression);
    level = expressions::evaluate(*expression);
  }
  return became;
}

void launch_trigger::changed(side& s) noexcept
{
  const auto side = &s == &m_press ? press_changed : release_changed;
  if(m_changed.fetch_or(side | evaluating, std::memory_order_acq_rel) & evaluating)
    return;
  for(uint8_t last = evaluating;; last = evaluating)
  {
    const auto sides = m_changed.exchange(evaluating, std::memory_order_acq_rel);
    if(sides & press_changed)
      evaluate(m_press);
    if(sides & release_changed)
      evaluate(m_release);
    if(m_changed.compare_exchange_strong(last, 0, std::memory_order_acq_rel))
      return;
  }
}

void launch_trigger::evaluate(side& s) noexcept
{
  const bool became = s.evaluate();

  auto state = m_state.load(std::memory_order_relaxed);
  if(&s == &m_release)
  {
    if(became)
      state &= ~is_up;
  }
  else if(became)
  {
    const bool ends = m_release.expression || s.level;
    state = (state / one_press + 1) * one_press + (ends ? is_up : is_pulse);
  }
  else if(!s.level && !m_release.expression)
  {
    state &= ~is_up;
  }
  m_state.store(state, std::memory_order_release);
}
}
