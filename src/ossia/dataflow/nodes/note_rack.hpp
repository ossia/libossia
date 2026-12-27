#pragma once
#include <ossia/dataflow/nodes/effect_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/step_gate.hpp>
#include <ossia/detail/small_vector.hpp>
#include <ossia/network/value/value.hpp>

#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

/**
 * The engine of a note rack: pads that are graphs, in parallel, each started by
 * a note.
 *
 *   notes -> rack -+-> (graph of the pad) -> mix of the pad, one per kind
 *                  +-> ...
 *
 * The rack knows which pads each note started and what it sent them. The mixes
 * read when their pad opens and closes: they run after the rack.
 */
namespace ossia
{
//! Pads, by their position in the rack.
struct pad_set
{
  static constexpr int max_pads = 256;

  std::array<uint64_t, max_pads / 64> words{};

  void set(int i, bool b = true) noexcept
  {
    const uint64_t bit = uint64_t(1) << (i % 64);
    words[i / 64] = b ? (words[i / 64] | bit) : (words[i / 64] & ~bit);
  }
  [[nodiscard]] bool operator[](int i) const noexcept
  {
    return (words[i / 64] >> (i % 64)) & 1;
  }
  [[nodiscard]] bool empty() const noexcept
  {
    uint64_t any = 0;
    for(uint64_t w : words)
      any |= w;
    return any == 0;
  }
  pad_set& operator|=(const pad_set& o) noexcept
  {
    for(std::size_t i = 0; i < words.size(); i++)
      words[i] |= o.words[i];
    return *this;
  }
  pad_set& operator&=(const pad_set& o) noexcept
  {
    for(std::size_t i = 0; i < words.size(); i++)
      words[i] &= o.words[i];
    return *this;
  }
  pad_set& operator-=(const pad_set& o) noexcept
  {
    for(std::size_t i = 0; i < words.size(); i++)
      words[i] &= ~o.words[i];
    return *this;
  }
  friend pad_set operator|(pad_set a, const pad_set& b) noexcept { return a |= b; }
  friend pad_set operator&(pad_set a, const pad_set& b) noexcept { return a &= b; }
  friend pad_set operator-(pad_set a, const pad_set& b) noexcept { return a -= b; }

  //! In order. The set may change meanwhile: what is gone over is what it was.
  template <typename F>
  void for_each(F&& f) const
  {
    const auto copy = words;
    for(std::size_t i = 0; i < copy.size(); i++)
      for(uint64_t w = copy[i]; w != 0; w &= w - 1)
        f(int(i * 64) + std::countr_zero(w));
  }
};

//! What a pad tells its graph, each on an outlet of its own.
enum class rack_event : uint8_t
{
  //! Impulses, at each hit and when the pad closes.
  on,
  off,
  //! True while the pad is open. One that is hit while open closes first.
  gate,
  //! Of each hit, 0 - 1.
  velocity,
  //! Of the last note that holds the pad, whether they come for the note or for
  //! its channel: 0 - 1, -1 - 1 over the whole range of the controller, 0 - 1.
  pressure,
  bend,
  slide
};
static constexpr int rack_event_count = 7;
using rack_event_outlets
    = std::array<std::shared_ptr<value_outlet>, rack_event_count>;

//! With the room for what an execution has.
OSSIA_EXPORT std::shared_ptr<value_outlet> make_rack_event_outlet();

//! A pad as the engine sees it, shared by the rack and the mixes of the pad. It
//! outlives the graph it has.
struct OSSIA_EXPORT rack_pad
{
  explicit rack_pad(int32_t id);
  ~rack_pad();

  struct settings
  {
    //! What the values go back to when the pad closes, if anything.
    ossia::value back_to;
    //! Takes the other side down, 0 leaves both as they are.
    float pan{0.f};
    float volume{1.f};
    //! The note that the graph receives for the lowest one of the pad. The others
    //! are as far from it as their keys are.
    uint8_t sends{60};
    //! A hit starts it and holds its notes, the next one ends them. Otherwise:
    //! while a note is held.
    bool toggled{};
    bool cuts_itself{};
    //! Its graph knows when they end. Otherwise what it plays ends with them.
    bool takes_notes{true};
  };

  //! A key that holds the pad, and what was sent for it.
  struct strike
  {
    uint8_t group{};
    uint8_t channel{};
    uint8_t key{};
    uint8_t sent{};
    //! From ask(): its end is that of nothing that comes from the inlet.
    bool asked{};
    //! Only the pad holds it: its key was let go.
    bool latched{};
    //! What was last said of the note, or of its channel. The bend is that of
    //! the note alone.
    float pressure{};
    float bend{};
    float slide{0.5f};

    [[nodiscard]] bool same_key(const strike& o) const noexcept
    {
      return same_voice(o) && key == o.key && asked == o.asked;
    }
    //! For the graph. It is only stopped by the last one that holds it.
    [[nodiscard]] bool same_voice(const strike& o) const noexcept
    {
      return group == o.group && channel == o.channel && sent == o.sent;
    }
  };
  static constexpr std::size_t max_strikes = 32;

  //! What the graph receives.
  midi_outlet out;
  //! From a hit until the pad is cut: for what sounds.
  step_gate heard;
  //! While the pad is held, or from a hit to the next one: for the images and
  //! values.
  step_gate shown;
  settings now;
  //! Null for the events that nothing takes.
  rack_event_outlets events;

  static_vector<strike, max_strikes> strikes;
  //! Where the sound was stopped to start again at once, in this execution.
  static_vector<int64_t, 64> restrikes;
  //! Where the rack started again, in this execution.
  static_vector<int64_t, 8> restarts;
  //! The All Notes Off and All Sound Off that the rack was given in this
  //! execution: those go through a pad that is closed, but not those of its cuts.
  struct silence
  {
    int64_t sample{};
    uint32_t controller{};
    friend bool operator==(const silence&, const silence&) = default;
  };
  static_vector<silence, 32> silences;
  //! The end of the fade, from the start of this execution.
  int64_t stop_at{};
  const int32_t id{};
  //! Changes when nothing is left of what the pad had: a mix then starts anew.
  uint32_t generation{};
  //! Which graph it has: another one never got the notes of this one.
  uint32_t graph{};
  //! For what shows the pad, on any thread: how many hits it had.
  std::atomic<uint32_t> hits{};
  //! Messages that there was no room for in a buffer. The ends of the notes that
  //! hold the pad always have theirs, and so do those of the pedals.
  std::atomic<uint32_t> refused{};
  //! The channels whose pedals the graph has down, by pedal then by group.
  std::array<uint16_t, 3 * 16> pedals{};
  uint16_t pedals_down{};
  //! What got notes and was not silenced since.
  uint16_t groups{};
  uint16_t channels{};
  //! For what shows the pad, on any thread: whether a note holds it, and whether
  //! it shows its images and values.
  std::atomic<bool> held{};
  std::atomic<bool> open{};
  //! It was cleared while open: its graph was not told.
  bool owes_end{};
  bool midi1{true};
  bool sounding{};
  bool fading{};
  bool present{};
  //! What was asked of it ends, and there was no room to ask for that.
  bool let_go{};
};

class OSSIA_EXPORT note_rack_node final : public nonowning_graph_node
{
public:
  //! Made outside of the audio thread, whole: the pads and what follows from
  //! their settings.
  struct OSSIA_EXPORT layout
  {
    struct entry
    {
      std::shared_ptr<rack_pad> pad;
      rack_pad::settings settings;
      //! 0: none.
      uint32_t graph{};
      uint8_t note{};
      //! It answers to all of them up to there; below note: to that one only.
      uint8_t last_note{};
      //! Neither muted nor put aside by the solo of another.
      bool enabled{true};
      //! The pads that a hit of this one cuts.
      pad_set cuts;
      rack_event_outlets events;
    };
    //! At most pad_set::max_pads.
    std::vector<entry> pads;

    //! Once the pads are there.
    void finish();

    std::array<pad_set, 128> answers{};
    pad_set enabled;
    //! Those that have a graph.
    pad_set playing;
    ossia::outlets outlets;
  };

  note_rack_node();
  ~note_rack_node() override;

  [[nodiscard]] std::string label() const noexcept override { return "note_rack"; }

  //! On the audio thread, between two executions. The previous one is left in
  //! the argument.
  void replace(layout& l) noexcept;

  //! Nothing is left of what was played before.
  void start() noexcept;

  //! A note for one pad only, from the next execution on; it ends without any
  //! velocity. On the audio thread, between two executions.
  void ask(int32_t pad, uint8_t velocity) noexcept;

  //! Before the first request of an execution.
  void begin_gates() noexcept;
  void begin_execution() noexcept override { m_first = true; }
  void run(const token_request& tk, exec_state_facade st) noexcept override;

  [[nodiscard]] const layout& pads() const noexcept { return m_layout; }

  midi_inlet in;

  //! A bit for each note that came and that no pad plays, for what shows the rack:
  //! it takes them away.
  std::array<std::atomic<uint32_t>, 4> unanswered{};

  //! How long a pad takes to be silent once cut.
  static constexpr double fade_seconds = 0.005;

private:
  [[nodiscard]] rack_pad& pad(int i) noexcept { return *m_layout.pads[i].pad; }
  void clear(rack_pad& p) noexcept;
  //! All that is at one sample.
  void play(
      libremidi::ump* begin, libremidi::ump* end, int64_t sample,
      const pad_set& among, bool asked = false) noexcept;
  void play_asked(int64_t sample) noexcept;
  //! To the pads that got its note; false if there is none.
  bool send_to_strikes(
      const libremidi::ump& m, int64_t sample, const pad_set& among,
      bool asked) noexcept;
  //! False if the pad has none of them.
  template <typename Matches>
  bool end_strikes(
      int i, const libremidi::ump& off, int64_t sample, const Matches& matches) noexcept;
  void end_asked(int i, int64_t sample) noexcept;
  //! The keys that hold the pad are up or not. It closes with the last one.
  template <typename Matches>
  void end_toggled(int i, int64_t sample, const Matches& matches) noexcept;
  //! The last note that holds it ended: what does not take notes fades.
  void close(int i, int64_t sample) noexcept;
  //! After the change that opened it, if that is there too.
  [[nodiscard]] static int64_t closing_sample(const rack_pad& p, int64_t sample) noexcept;
  void release(int i) noexcept;
  //! Whether there is room for this many messages and the ends of what is held
  static bool has_room(rack_pad& p, std::size_t messages) noexcept;
  static void send(rack_pad& p, const libremidi::ump& m) noexcept;
  static void send_pedal(rack_pad& p, const libremidi::ump& m) noexcept;
  //! False if there was no room for all of it: the rest is for later.
  static bool silence(rack_pad& p, int64_t sample) noexcept;
  void strike(int i, const libremidi::ump& m, bool asked) noexcept;
  void hit(int i, int64_t sample) noexcept;
  //! Opens or closes what is shown, and says it.
  void show(int i, int64_t sample, bool on) noexcept;
  void say(rack_pad& p, rack_event e, int64_t sample, ossia::value v) noexcept;
  [[nodiscard]] float bend_of(const rack_pad::strike& s) const noexcept;
  void say_bend(rack_pad& p, int64_t sample) noexcept;
  //! The pad is now held by another note than \p before.
  void say_changes(rack_pad& p, const rack_pad::strike& before, int64_t sample) noexcept;
  void cut(int i, int64_t sample) noexcept;
  //! What the graph still plays ends there.
  void stop(int i, int64_t sample) noexcept;
  void stop_until(int64_t sample) noexcept;
  void restart_at(int64_t sample) noexcept;

  //! What is said of a channel and goes with its notes.
  enum expression : uint8_t
  {
    pressure,
    bend,
    slide
  };
  using channel_state = std::array<libremidi::ump, 3>;
  static std::optional<expression> channel_expression(const libremidi::ump& m) noexcept;
  static float value_of(expression e, const libremidi::ump& m) noexcept;
  [[nodiscard]] const channel_state& state(int group, int channel) const noexcept
  {
    return m_channels[group * 16 + channel];
  }
  //! To the graphs of the pads that a note of the channel holds.
  void send_to_channel(const libremidi::ump& m) noexcept;
  void say_for_channel(expression e, const libremidi::ump& m, int64_t sample) noexcept;
  void say_for_note(
      rack_pad& p, rack_pad::strike& s, const libremidi::ump& m, int64_t sample) noexcept;
  //! The MPE zones, and what is forgotten.
  void configure(const libremidi::ump& m) noexcept;
  //! The MPE master of the notes of this channel, -1 without one.
  [[nodiscard]] int master_of(int group, int channel) const noexcept;
  [[nodiscard]] bool
  concerns(const rack_pad::strike& s, const libremidi::ump& m) const noexcept;

  struct asked
  {
    int32_t pad{};
    uint8_t velocity{};
  };

  //! How many channels follow the first one, and precede the last one.
  struct mpe_zones
  {
    uint8_t lower{};
    uint8_t upper{};
    //! The parameter that both masters have selected.
    std::array<std::array<uint8_t, 2>, 2> selected{{{0x7F, 0x7F}, {0x7F, 0x7F}}};
    //! Whether the first channel had notes.
    bool plays_first{};
  };

  layout m_layout;
  std::array<channel_state, 256> m_channels{};
  std::array<mpe_zones, 16> m_zones{};
  static_vector<asked, 64> m_asked;
  pad_set m_sounding;
  pad_set m_fading;
  pad_set m_held;
  int64_t m_fade{240};
  int64_t m_last_sample{};
  bool m_first{true};
  bool m_any_let_go{};
};

//! Input 0: what the graph of the pad makes, output 0: what is heard of it.
//! Null for the kinds that are rendered. @p kind: as port::which().
OSSIA_EXPORT std::shared_ptr<effect_node>
make_rack_mix(int kind, std::shared_ptr<rack_pad> pad);
}
