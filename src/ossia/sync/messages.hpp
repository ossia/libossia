#pragma once
#include <ossia/sync/smpte.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <variant>

namespace ossia::sync
{

//! A cue, cue list or cue path number, as MSC and the OSC namespaces carry
//! them: "17.5", "A3". Fixed capacity, so that messages never allocate.
struct cue_id
{
  static constexpr std::size_t capacity = 23;
  char str[capacity + 1]{};
  uint8_t size{};

  cue_id() = default;
  cue_id(std::string_view s) noexcept
  {
    size = uint8_t(std::min(s.size(), capacity));
    std::memcpy(str, s.data(), size);
    str[size] = 0;
  }
  std::string_view view() const noexcept { return {str, size}; }
  bool empty() const noexcept { return size == 0; }
  bool operator==(const cue_id& o) const noexcept { return view() == o.view(); }
};

//! Commands and positions, as every protocol of the sync library decodes them
//! to and encodes them from. Trivially copyable: they can cross threads
//! through a lock-free queue and be built on an audio thread.
namespace msg
{
struct play
{
};
struct stop
{
};
struct pause
{
};
struct resume
{
};
//! Play once the pending locate is done (MMC Deferred Play)
struct deferred_play
{
};
struct fast_forward
{
};
struct rewind
{
};
struct record_start
{
};
struct record_stop
{
};
struct record_pause
{
};
struct eject
{
};
struct chase
{
  bool enable{true};
};
struct reset
{
};
//! Go to a timecode position
struct locate
{
  smpte_time time;
};
//! Go to a musical position, in quarter notes (MIDI Song Position Pointer)
struct locate_quarters
{
  double quarters{};
};
//! Signed sustained speed, 1 = play
struct shuttle
{
  double speed{};
};
//! Signed frame steps
struct step
{
  int steps{};
};

enum class cue_action : uint8_t
{
  go,
  stop,
  resume,
  timed_go,
  load,
  release,
  go_jam_clock
};
struct cue
{
  cue_action action{cue_action::go};
  cue_id number;
  cue_id list;
  cue_id path;
  //! TIMED_GO: the fade time in seconds
  double time{};
};

enum class show_action : uint8_t
{
  all_off,
  restore,
  reset,
  standby_next,
  standby_previous,
  sequence_next,
  sequence_previous,
  open_list,
  close_list,
  open_path,
  close_path,
};
struct show
{
  show_action action{};
  cue_id list;
};

//! A generic control of the receiver (MSC SET), both 14-bit
struct set
{
  int control{};
  int value{};
  double time{};
};

struct macro
{
  int number{};
};

//! Load a show file (ArtTrigger KeyShow)
struct show_load
{
  int number{};
};

//! An ASCII key, as if typed on the receiver (ArtTrigger KeyAscii)
struct key
{
  char character{};
};

//! A soft key whose meaning the receiver decides (ArtTrigger KeySoft)
struct soft_key
{
  int number{};
};

enum class clock_action : uint8_t
{
  start,
  stop,
  zero,
  set,
  chase_on,
  chase_off
};
//! The internal clock of a cue list (MSC START_CLOCK ... MTC_CHASE_OFF)
struct clock
{
  clock_action action{};
  smpte_time time;
  cue_id list;
};
}

using message = std::variant<
    msg::play, msg::stop, msg::pause, msg::resume, msg::deferred_play,
    msg::fast_forward, msg::rewind, msg::record_start, msg::record_stop,
    msg::record_pause, msg::eject, msg::chase, msg::reset, msg::locate,
    msg::locate_quarters, msg::shuttle, msg::step, msg::cue, msg::show, msg::set,
    msg::macro, msg::show_load, msg::key, msg::soft_key, msg::clock>;

static_assert(std::is_trivially_copyable_v<message>);

//! The device a message is for or from: 0x7F is everyone.
struct addressed_message
{
  uint8_t device{0x7F};
  message msg;
};

}
