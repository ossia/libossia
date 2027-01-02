#pragma once
#include <ossia/detail/config.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/editor/expression/expression.hpp>
#include <ossia/network/base/parameter.hpp>

#include <atomic>
#include <cstdint>

/**
 * \file launch_trigger.hpp
 */
namespace ossia
{
/**
 * @brief The expressions that press and release a clip, or launch a scene.
 *
 * They are evaluated when a message changes one of their addresses, by the
 * thread which brings the message: the audio thread too, if it writes there. None
 * waits for another: a message that comes during an evaluation is evaluated by
 * the thread which is at it. take() only reads an integer.
 *
 * - The clip is pressed when the first expression becomes true. What is true
 *   before any message does not press it.
 * - It is released when the second one becomes true. Without a second one, when
 *   the first is false again.
 * - Pulses stay until the expression is true, as for a time_sync. As they are
 *   over at once, an expression which is only true with them does not release.
 */
class OSSIA_EXPORT launch_trigger
{
public:
  launch_trigger();
  ~launch_trigger();
  launch_trigger(const launch_trigger&) = delete;
  launch_trigger(launch_trigger&&) = delete;
  launch_trigger& operator=(const launch_trigger&) = delete;
  launch_trigger& operator=(launch_trigger&&) = delete;

  //! Not on the audio thread. Once this returns nothing uses the previous
  //! expressions nor their addresses.
  void listen(ossia::expression_ptr press, ossia::expression_ptr release = {});
  //! The same expressions, whose addresses were looked for again: what was true
  //! already does not press the clip, and one which is held stays so.
  void listen_again(ossia::expression_ptr press, ossia::expression_ptr release = {});

  //! To be read by one thread, the one of the launcher.
  struct change
  {
    bool released : 1;
    bool pressed : 1;
  };
  //! What happened since the last call. What was pressed and released since
  //! then is only released in the next one.
  [[nodiscard]] change take() noexcept
  {
    const uint32_t state = m_state.load(std::memory_order_acquire);
    const bool up = state & is_up;
    const uint32_t presses = state / one_press;
    change c{};
    if(presses != m_presses)
    {
      c = {.released = m_held, .pressed = true};
      m_presses = presses;
      m_held = !(state & is_pulse);
      m_fired.store(
          m_fired.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
    else if(m_held && !up)
    {
      c.released = true;
      m_held = false;
    }
    return c;
  }
  [[nodiscard]] bool held() const noexcept { return m_held; }
  //! How many presses were taken. For any thread, to be compared.
  [[nodiscard]] uint32_t fired() const noexcept
  {
    return m_fired.load(std::memory_order_relaxed);
  }
  //! What was pressed until now is ignored.
  void skip() noexcept
  {
    m_presses = m_state.load(std::memory_order_acquire) / one_press;
    m_held = false;
  }

private:
  static constexpr uint32_t is_up = 1;
  static constexpr uint32_t is_pulse = 2;
  static constexpr uint32_t one_press = 4;

  struct address
  {
    ossia::net::parameter_base* parameter{};
    ossia::net::parameter_base::callback_index callback;
  };
  struct pulse
  {
    expressions::expression_base* expression{};
    expressions::expression_callback_iterator callback;
  };

  struct side
  {
    ossia::expression_ptr expression;
    ossia::small_vector<address, 2> addresses;
    ossia::small_vector<pulse, 2> pulses;
    bool level{};
    bool known{};

    //! Whether it became true
    bool evaluate() noexcept;
  };

  void subscribe(side& s, expressions::expression_base& e);
  static void unsubscribe(side& s);
  void set(ossia::expression_ptr press, ossia::expression_ptr release, bool again);
  void changed(side& s) noexcept;
  void evaluate(side& s) noexcept;

  side m_press;
  side m_release;

  static constexpr uint8_t press_changed = 1;
  static constexpr uint8_t release_changed = 2;
  static constexpr uint8_t evaluating = 4;
  //! What is left to evaluate, and whether a thread is at it
  std::atomic<uint8_t> m_changed{};

  std::atomic<uint32_t> m_state{};

  std::atomic<uint32_t> m_fired{};
  uint32_t m_presses{};
  bool m_held{};
};
}
