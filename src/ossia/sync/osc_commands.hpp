#pragma once
#include <ossia/network/base/parameter_data.hpp>
#include <ossia/network/value/value.hpp>
#include <ossia/sync/messages.hpp>
#include <ossia/sync/smpte.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <ossia_export.h>

namespace ossia::sync
{
/**
 * How cues and transport are written as OSC in a namespace (score's, QLab's,
 * Eos'...), read from a JSON file:
 *
 *   {"name": "QLab", "commands": [
 *     {"message": "play", "send": "/go"},
 *     {"message": "cue.go", "address": "/cue/{cue}/start"},
 *     {"message": "cue.go", "address": "/go"},
 *     {"message": "locate", "address": "/locate", "value": "{smpte}"}, ...]}
 *
 * "address" is sent and received, "send" only sent, "receive" only received.
 * {cue} and {list} are parts of the address; "value" is "{cue}" or "{smpte}",
 * nothing for an impulse. The messages: play, stop, pause, resume, locate,
 * cue.go, cue.stop, cue.load.
 *
 * A message is read by the first command whose address matches; it is sent by
 * the first one that it gives every part to, using its list if it has one.
 */
class OSSIA_EXPORT osc_commands
{
public:
  //! Nothing if it is not such a file; `error` says why
  static std::optional<osc_commands>
  from_json(std::string_view json, std::string* error = nullptr);

  [[nodiscard]] const std::string& name() const noexcept { return m_name; }

  [[nodiscard]] std::optional<ossia::net::full_parameter_data>
  format(const message& m, frame_rate rate) const;

  [[nodiscard]] std::optional<message>
  parse(std::string_view address, const ossia::value& v, frame_rate rate) const;

  enum class kind : uint8_t
  {
    play,
    stop,
    pause,
    resume,
    locate,
    cue
  };
  enum class value_kind : uint8_t
  {
    impulse,
    cue,
    smpte
  };
  struct part
  {
    enum : uint8_t
    {
      literal,
      cue,
      list
    } type{};
    std::string text;
  };
  struct command
  {
    kind what{};
    msg::cue_action action{msg::cue_action::go};
    bool send{};
    bool receive{};
    std::vector<part> address;
    value_kind value{value_kind::impulse};

    [[nodiscard]] bool uses(decltype(part::type) t) const noexcept;
  };

  [[nodiscard]] const std::vector<command>& commands() const noexcept { return m_commands; }

private:
  std::string m_name;
  std::vector<command> m_commands;
};
}
