#pragma once
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/midi_merge.hpp>
#include <ossia/dataflow/midi_note_tracker.hpp>
#include <ossia/dataflow/nodes/effect_node.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/request_cuts.hpp>
#include <ossia/dataflow/step_gate.hpp>
#include <ossia/dataflow/step_grid.hpp>
#include <ossia/dataflow/step_pattern_switch.hpp>
#include <ossia/detail/small_vector.hpp>

#include <array>
#include <atomic>
#include <memory>
#include <random>
#include <vector>

/**
 * The engine of a step sequencer whose lanes are effects: a grid opens and
 * closes each lane at its samples, and the cables never change.
 *
 *   input -> grid -+-> feed -> (graph of the lane) -> mix -> output
 *                  |                                   ^
 *                  +-----------------------------------+
 *
 * There is one such line for each kind of port that goes through. A lane has a
 * feed for each kind that its graph hears and a mix for each kind that it gives,
 * and none for the others, which go past it:
 *  - it hears and gives a kind: an effect, what it makes replaces what came;
 *  - it only gives it: a source, what it makes is added to what came. A value
 *    cannot be added, and replaces;
 *  - it only hears it: what came also goes on.
 *
 * The feed is the lane's gate on its input, the mix its gate on its output: all
 * of them share the gate of the lane, and so do the outputs that tell its graph
 * when its steps start and end. The graph may say in return how much of the lane is
 * heard, see make_effect_level: that then replaces the velocity of the steps.
 * In series the output of a lane's mix is what the next lane takes; in
 * parallel every lane takes the input. The notes in series are apart from what the
 * lanes make of them: a lane hears those that no lane before it took, and the
 * output has the last word on the others.
 */
namespace ossia
{
class graph_interface;
namespace nodes
{
struct graphics_forward;
}

//! The kinds of ports that go through, by their port::which().
inline constexpr int effect_kinds = 5;

struct effect_step
{
  enum state_t : uint8_t
  {
    off,
    on,
    //! Goes on with the block of the step before.
    tie
  };
  //! 0 - 1
  float chance{1.f};
  state_t state{};
  step_condition condition{};
  uint8_t cycle_a{1};
  uint8_t cycle_b{2};
  //! 1 - 8
  uint8_t ratchet{1};
  //! 0 - 1
  float velocity{1.f};
  float velocity_random{};
  //! -0.5 - 0.5 of a step
  float offset{};
  float offset_random{};
  //! 0 - 1 of a hit; the last one, at 1, goes on until the next step.
  float gate{1.f};
  float gate_random{};
  //! -1 - 1
  float pace{};
};

struct effect_pattern
{
  struct lane
  {
    //! 0 follows the pattern.
    int length{};
    int division{};
    std::vector<effect_step> steps;
    //! Which spreads each hit of a ratchet draws for itself.
    enum per_hit : uint8_t
    {
      velocity_per_hit = 1,
      offset_per_hit = 4,
      gate_per_hit = 8
    };
    uint8_t random_per_hit{};
  };
  int length{16};
  int division{16};
  //! The lanes of the grid, in its order.
  std::vector<lane> lanes;
};

//! What is closed while a lane is off. What came to it goes through anyway.
enum class lane_cut : uint8_t
{
  both,
  //! The lane hears nothing more, and rings.
  input,
  //! The lane goes on hearing what comes to it, and is not heard.
  output
};

//! What opens a lane, and when its graph has to run.
enum class lane_plays : uint8_t
{
  //! Its steps open it, its graph always runs.
  score,
  //! It is always open: its steps are only told to its graph.
  always,
  //! As score, but its graph only runs while it is open: see effect_grid_node::needs
  steps
};

//! What the nodes of a lane share.
struct effect_lane
{
  explicit effect_lane(int32_t id) noexcept
      : id{id}
  {
    blocks.reserve(max_blocks);
  }

  //! A block of tied steps, or a hit of a ratchet, that starts or ends: two
  //! that follow each other leave the gate open.
  struct block
  {
    int64_t sample{};
    bool start{};
    float velocity{1.f};
    bool operator==(const block&) const noexcept = default;
  };
  static constexpr std::size_t max_blocks = 256;

  step_gate gate;
  //! The same with the level that the graph gives, once it is known: see opening().
  step_gate levels;
  //! In series: open while a lane before this one takes the notes.
  step_gate taken;
  //! Those of this execution, in order.
  std::vector<block> blocks;
  //! Where in this execution a run started after another one, in order.
  ossia::static_vector<int64_t, 8> restarts;
  //! Where its blocks start in the last request, see effect_grid_node::preview.
  request_cuts starts;
  //! Those of the whole buffer, in samples
  ossia::static_vector<int64_t, 16> previewed;
  const int32_t id{};
  float mix{1.f};
  //! Takes the other side down, 0 leaves both as they are.
  float pan{0.f};
  float volume{1.f};
  lane_cut cut{lane_cut::both};
  lane_plays plays{lane_plays::score};
  //! Neither muted nor put aside by the solo of another.
  bool enabled{true};
  //! The notes held when a block starts are played again there, and end with
  //! it, for a graph that hears notes and gives none.
  bool held_notes{true};
  //! One bit per kind, set along with the cables: see connect().
  uint8_t hears{};
  uint8_t gives{};
  //! The level is that of the graph rather than the velocity of the steps
  bool levelled{};
  //! One of its steps is on, as last told to its graph
  bool stepping{};
  //! It was open in the last execution, be it at its start only.
  bool was_open{};
  //! What it plays starts again with each block.
  bool from_start{};
  //! A block started without having been previewed.
  bool missed_start{};
  //! As stepping, in the preview
  bool will_step{};

  //! For the mixes, which run after what sets it: open as much as the lane is heard.
  [[nodiscard]] const step_gate& opening() const noexcept
  {
    return levelled ? levels : gate;
  }
  [[nodiscard]] bool replaces(int kind) const noexcept
  {
    return (hears & gives) >> kind & 1;
  }
  [[nodiscard]] bool plays_held_notes() const noexcept
  {
    constexpr int midi = 1 << midi_port::which;
    return held_notes && cut != lane_cut::output && plays != lane_plays::always
           && (hears & midi) && !(gives & midi);
  }
};

//! What the nodes of all the lanes share.
struct effect_routing
{
  //! By kind: open while a lane that replaces it is. A value is replaced by any
  //! lane that gives one.
  std::array<step_gate, 3> any;
  //! For each frame, made by the grid before the others run: the level of the input
  //! where no lane takes it.
  std::vector<double> input;
  //! For each frame, how much of the input the lanes in series left in what they
  //! make: each of them runs after the one before it.
  std::vector<double> dry_left;
  //! 0 - 1: the level that the input goes to.
  float input_level{1.f};
  bool parallel{};

  //! For what has no level, as notes: shown as 0 %, it is 0.
  [[nodiscard]] bool passes_input() const noexcept { return input_level >= 0.005f; }
};

//! For the GUI, from any thread.
struct effect_grid_shown
{
  std::atomic_int pattern{-1};
  std::atomic_int pending{-1};
  std::array<std::atomic<int64_t>, max_step_lanes> steps{};
  std::array<std::atomic_bool, max_step_lanes> on{};
};

struct effect_lane_state
    : step_lane_counter
    , step_timing
{
  //! The steps the last blocks start on, and what was decided for them.
  struct decided
  {
    int64_t head{-1};
    //! Drawn for the whole block.
    float velocity{};
    bool plays{};
  };
  std::array<decided, 2> decisions{};
  //! The last step that did something: what is left of those before is late.
  int64_t shown{-1};
  float velocity{1.f};
  bool on{};
};

class OSSIA_EXPORT effect_grid_node final
    : public nonowning_graph_node
    , public step_scene_switch
    , public step_walker<effect_lane_state>
    , public step_controls
{
public:
  using lane_list = std::vector<std::shared_ptr<effect_lane>>;

  //! Its first ports are those of each kind. Textures and geometries are only
  //! forwarded, see graph_node::forwarded_inlet.
  explicit effect_grid_node(std::shared_ptr<effect_routing> routing);
  ~effect_grid_node();

  [[nodiscard]] std::string label() const noexcept override { return "effect_grid"; }

  //! Both have the same lanes in the same order. The previous ones are left in
  //! the arguments.
  void replace(lane_list& lanes, std::vector<effect_pattern>& patterns) noexcept;

  //! Nothing is left of what was played before.
  void start() noexcept;
  //! From the next request on.
  void transport() noexcept
  {
    m_transport_at = int(requested_tokens.size());
    if(m_previewing)
      m_saved.transport_at = m_transport_at;
  }

  //! From outside of the graph: the ports do the same.
  void set_rate(float v) noexcept;
  void set_input_level(float v) noexcept;
  void select_pattern(int pattern) noexcept;

  //! Once it has been requested, before the graph runs: finds the starts of the
  //! blocks in this request, for the lanes that need them. What comes by a cable in
  //! this buffer is not known yet: a block that it moves is found in the next one.
  void preview() noexcept;

  void prepare(const execution_state& st) noexcept override;

  //! Before the first request of an execution.
  void begin_gates() noexcept;
  void begin_execution() noexcept override { m_runs = 0; }
  void run(const token_request& tk, exec_state_facade st) noexcept override;
  [[nodiscard]] const inlet* forwarded_inlet(const outlet& o) const noexcept override;

  [[nodiscard]] const lane_list& effect_lanes() const noexcept { return m_lanes; }

  //! Before the graph runs, after begin_gates(): whether the graph of this lane has to
  //! run for this request. True when it cannot be told.
  [[nodiscard]] bool needs(const effect_lane& lane, const token_request& tk) const noexcept;

  std::array<std::unique_ptr<inlet>, effect_kinds> in;
  value_inlet pattern_select;
  value_inlet switch_quantification;
  value_inlet fill_in;
  value_inlet density_in;
  value_inlet velocity_in;
  value_inlet swing_in;
  value_inlet ratchet_in;
  value_inlet pace_in;
  value_inlet repeat_time_in;
  value_inlet input_level_in;
  std::array<std::unique_ptr<outlet>, effect_kinds> out;

  effect_grid_shown shown;

private:
  struct visitor;
  struct view;
  //! What a lane does at a position to come, in quarters.
  struct change
  {
    double position{};
    int64_t n{};
    uint32_t order{};
    float velocity{1.f};
    int16_t lane{};
    bool on{};
    //! A new block or a new hit, rather than the one before that goes on.
    bool first{};
  };
  //! Room for 16 hits of every lane, and as much for the steps around.
  static constexpr std::size_t max_changes = 4 * max_lanes * max_step_hits;
  void advance(const token_request& tk, double ratio) noexcept;
  void end_preview() noexcept;
  void expect_scenes(const token_request& tk, int64_t start) noexcept;
  void read_controls() noexcept;
  void restart_at(int64_t sample) noexcept;
  void ramp_input(const token_request& tk, exec_state_facade st) noexcept;
  void evaluate(const token_request& tk, double ratio) noexcept;
  void play(const token_request& tk, const step_tick& tick, int64_t from, int64_t to)
      noexcept;
  //! What is due before `position`, in order.
  void flush(const token_request& tk, const step_tick& tick, double position) noexcept;
  void push(change c) noexcept;
  void play_step(int lane, int64_t n, double at, double unit) noexcept;
  void refresh(const token_request& tk, const step_tick& tick) noexcept;
  void refresh(int lane, const token_request& tk, const step_tick& tick) noexcept;
  //! @p first: on the first step of a block.
  void set(int lane, int64_t sample, bool on, bool first = false) noexcept;
  //! The gate as the lane is, if it is enabled.
  void open(int lane, int64_t sample, bool first = false) noexcept;
  void set_all(int64_t sample, bool on) noexcept;
  //! The first step of the block that the n-th step of the lane is in, -1 when
  //! it is off.
  [[nodiscard]] int64_t block_start(int lane, int64_t n) const noexcept;
  //! For the block that starts on this step.
  const effect_lane_state::decided& decide(int lane, int64_t head) noexcept;
  bool plays(int lane, int64_t n) noexcept;
  [[nodiscard]] bool may_open(int lane, const token_request& tk) const noexcept;
  float spread(float amount) noexcept;
  void publish() noexcept;

  lane_list m_lanes;
  std::vector<effect_pattern> m_patterns;
  std::vector<change> m_changes;
  std::shared_ptr<effect_routing> m_routing;
  std::minstd_rand m_rng{0x5eed};
  uint32_t m_order{};
  int m_runs{};
  int m_transport_at{-1};
  double m_input{1.};
  double m_ratio{1.};
  //! What a preview changes, as it was before the first one of this buffer
  struct saved
  {
    step_pattern_switch patterns;
    step_walker<effect_lane_state> walker;
    step_controls controls;
    std::vector<change> changes;
    std::minstd_rand rng;
    uint32_t order{};
    int transport_at{-1};
    bool refresh{};
  } m_saved;
  //! Of the scenes, as of the last request that ran
  int64_t m_scene_seq{-1};
  bool m_previewing{};
  bool m_refresh{true};
  //! It takes the level of the input as it is.
  bool m_fresh_input{true};
};

//! What the graph of a lane is told of its steps.
enum class lane_event : uint8_t
{
  //! Impulses, when a block of steps starts and when it ends.
  start,
  end,
  //! True from the one to the other.
  gate,
  //! At each start, 0 - 1.
  velocity
};
static constexpr int lane_event_count = 4;

//! Input 0 -> output 0: what the lane hears. For MIDI, input 1 is what comes to the
//! sequencer, and input 0 what the lanes before this one make in series.
OSSIA_EXPORT std::shared_ptr<effect_node>
make_effect_feed(int kind, std::shared_ptr<effect_lane> lane);

//! One output per lane_event. It has to run after the grid.
OSSIA_EXPORT std::shared_ptr<effect_node>
make_effect_events(std::shared_ptr<effect_lane> lane);

//! Input 0: how much of the lane is heard, 0 - 1, from the sample of each value on. All
//! of it until there is one, and when nothing is cabled to it.
OSSIA_EXPORT std::shared_ptr<effect_node>
make_effect_level(std::shared_ptr<effect_lane> lane);

//! Input 0: what comes to the lane. Input 1: what the lane makes of it.
//! Null for the kinds that are rendered.
OSSIA_EXPORT std::shared_ptr<effect_node> make_effect_mix(
    int kind, std::shared_ptr<effect_lane> lane,
    std::shared_ptr<effect_routing> routing);

//! One output per kind, and two inputs: first what comes to the sequencer, for
//! each kind, then what the lanes make, for each kind. @p graphics is told of the
//! addresses of what is rendered, and outlives the node.
OSSIA_EXPORT std::shared_ptr<effect_node> make_effect_output(
    std::shared_ptr<effect_routing> routing,
    nodes::graphics_forward* graphics = nullptr);

/**
 * The nodes of an effect sequencer, as they are to be connected. All of them
 * are in the graph.
 */
struct effect_chain
{
  //! One kind of port of a lane.
  struct signal
  {
    //! Only if the graph of the lane hears it.
    node_ptr feed;
    //! Only if it gives it.
    node_ptr mix;
    //! The graph of the lane: where what it hears comes in, and where what it
    //! makes goes out. Not always the same node, nor always there: a lane that
    //! is cabled to nothing is silent.
    node_ptr in_node;
    inlet_ptr in{};
    node_ptr out_node;
    outlet_ptr out{};
    //! What else the graph makes, without a cable: heard along with it.
    node_ptr more_node;
    outlet_ptr more{};
    bool operator==(const signal&) const noexcept = default;
  };
  struct lane
  {
    std::shared_ptr<effect_lane> state;
    std::array<signal, effect_kinds> signals;
    node_ptr event_node;
    //! What takes each lane_event, if anything does.
    std::array<std::pair<node_ptr, inlet_ptr>, lane_event_count> events;
    //! See make_effect_level. Without it, a lane is heard as its steps say.
    node_ptr level_node;
    //! What gives the level, if anything does.
    std::pair<node_ptr, outlet_ptr> level;
    bool operator==(const lane&) const noexcept = default;
  };
  node_ptr grid;
  node_ptr output;
  std::vector<lane> lanes;
  //! By kind, what comes between the lanes and the output, if anything. Input 0:
  //! what comes to the sequencer. Input 1: what the lanes make.
  std::array<node_ptr, effect_kinds> ends;
  //! The kinds that go out, one bit each.
  uint8_t outputs{};
  bool parallel{};
  //! The first inputs of the output are always those of the sequencer: they go
  //! through when bypassed.
  bool direct{};
  bool operator==(const effect_chain&) const noexcept = default;

  static constexpr std::size_t max_edges(std::size_t lanes) noexcept
  {
    return (7 * effect_kinds + 4 + lane_event_count) * lanes + 4 * effect_kinds;
  }
};

//! Outside of the execution thread, which installs them before connect(): it then
//! has nothing to allocate to merge the MIDI of the lanes.
OSSIA_EXPORT midi_merge_rooms make_merge_rooms(const effect_chain& chain);

//! On the execution thread. The edges are added to @p edges, for which there is
//! room for max_edges(). Those that are in @p previous are kept as they are, what
//! goes through them is not cut; the others are disconnected. The lanes are told
//! what they hear and give.
OSSIA_EXPORT void connect(
    graph_interface& g, const effect_chain& chain, std::vector<edge_ptr>& edges,
    std::vector<edge_ptr>& previous);
OSSIA_EXPORT void disconnect(graph_interface& g, std::vector<edge_ptr>& edges);

//! Which way the notes of a stream go when a lane opens and closes: a note ends
//! where it began.
struct OSSIA_EXPORT midi_lane_route
{
  enum : uint8_t
  {
    nowhere = 0,
    to_lane = 1,
    to_dry = 2
  };

  uint8_t route(const libremidi::ump& m, bool on) noexcept;
  //! The lane is cut: its notes are stopped, their note offs still to come are
  //! for nobody.
  void cut() noexcept;
  void clear() noexcept { *this = midi_lane_route{}; }

  midi_group_tracker lane;
  midi_group_tracker dry;
  //! What was stopped, and whose ends are still to come
  midi_group_tracker stopped;
};
}
