#pragma once
#include <functional>
#include <string>
#include <ossia/audio/fade.hpp>
#include <ossia/dataflow/audio_stretch_mode.hpp>
#include <ossia/dataflow/node_process.hpp>
#include <ossia/dataflow/nodes/media.hpp>
#include <ossia/dataflow/nodes/sound_repeat.hpp>
#include <ossia/dataflow/nodes/timestretch/raw_stretcher.hpp>
#include <ossia/dataflow/nodes/timestretch/repitch_stretcher.hpp>
#include <ossia/dataflow/nodes/timestretch/rubberband_stretcher.hpp>
#include <ossia/dataflow/nodes/timestretch/stretcher_spare.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/dataflow/sample_to_float.hpp>
#include <ossia/detail/pod_vector.hpp>
#include <ossia/detail/variant.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace ossia
{
namespace snd
{
struct sample_read_info
{
  int64_t samples_to_read{};
  int64_t samples_to_write{};
};

inline auto
sample_info(int64_t bufferSize, double durationRatio, const ossia::token_request& t)
{
  sample_read_info _;
  if(t.paused())
    return _;

  if(t.speed == 0.0)
    return _;

  _.samples_to_read = t.physical_read_duration(durationRatio);

  const auto room = t.safe_physical_write_duration(durationRatio, bufferSize);
  const auto tick_dur = t.physical_write_duration(durationRatio);
  _.samples_to_write = std::min(tick_dur, std::max<int64_t>(0, room));

  return _;
}

// Output samples per input sample of the material.
inline double rate_ratio(int64_t material_rate, int64_t graph_rate) noexcept
{
  if(material_rate <= 0 || graph_rate <= 0 || material_rate == graph_rate)
    return 1.;
  return double(graph_rate) / double(material_rate);
}

inline void
perform_upmix(const std::size_t upmix, const std::size_t chan, ossia::audio_port& ap)
{
  // Upmix
  if(upmix != 0)
  {
    if(upmix < chan)
    {
      /* TODO
  // Downmix
  switch(upmix)
  {
    case 1:
    {
      for(std::size_t i = 1; i < chan; i++)
      {
        if(ap.channel(0).size() < ap.channel(i).size())
          ap.channel(0).resize(ap.channel(i).size());

        for(std::size_t j = 0; j < ap.channel(i).size(); j++)
          ap.channel(0)[j] += ap.channel(i)[j];
      }
    }
    default:
      // TODO
      break;
  }
  */
    }
    else if(upmix > chan)
    {
      switch(chan)
      {
        case 1: {
          for(std::size_t chan = 1; chan < upmix; ++chan)
            ap.channel(chan).assign(ap.channel(0).begin(), ap.channel(0).end());
          break;
        }
        default:
          // TODO
          break;
      }
    }
  }
}

//! Before a node writes a further token of the same buffer: the channels go
//! back where they were before perform_start_offset().
inline void undo_start_offset(
    const std::size_t start, const std::size_t channels, ossia::audio_port& ap)
{
  if(start != 0 && ap.channels() == channels + start)
    std::rotate(ap.get().begin(), ap.get().begin() + start, ap.get().end());
}

inline void perform_start_offset(const std::size_t start, ossia::audio_port& ap)
{
  if(start != 0)
  {
    ap.get().insert(ap.get().begin(), start, ossia::audio_channel{});
  }
}
}

template <typename T>
struct at_end
{
  T func;
  at_end(T t)
      : func{t}
  {
  }
  ~at_end() { func(); }
};

struct resampler
{
  enum
  {
    RawStretcher = 0,
    RubberbandStretcher = 1,
    RepitchStretcher = 2
  };
  [[nodiscard]] int64_t next_sample_to_read() const noexcept
  {
    return ossia::visit(
        [](auto& stretcher) noexcept { return stretcher.next_sample_to_read; },
        m_stretch);
  }

  // Warm-up input samples needed before stretcher output aligns with input.
  [[nodiscard]] int64_t start_delay() const noexcept
  {
    return ossia::visit(
        [](auto& stretcher) noexcept -> int64_t { return stretcher.start_delay(); },
        m_stretch);
  }

  //! The input sample now heard, which is before the next one to read as
  //! stretchers read ahead.
  [[nodiscard]] double position() const noexcept { return m_position; }

  void transport(int64_t date)
  {
    m_position = double(date);
    ossia::visit(
        [=](auto& stretcher) noexcept { return stretcher.transport(date); }, m_stretch);
  }

  //! The positions are counted from `frames` further: what plays goes on.
  void rebase(int64_t frames) noexcept
  {
    m_position -= double(frames);
    ossia::visit(
        [=](auto& stretcher) noexcept { stretcher.next_sample_to_read -= frames; },
        m_stretch);
  }

  //! \param materialSampleRate rate of what the node's fetch_audio() delivers
  //! \param graphSampleRate rate the execution graph runs at
  //!
  //! Differing rates need a converter even in mode None: raw_stretcher is 1:1.
  void reset(
      int64_t date, ossia::audio_stretch_mode mode, std::size_t channels,
      std::size_t materialSampleRate, std::size_t graphSampleRate = 0)
  {
    m_position = double(date);
    if(graphSampleRate == 0)
      graphSampleRate = materialSampleRate;
    [[maybe_unused]] const bool converts
        = materialSampleRate != graphSampleRate && materialSampleRate > 0
          && graphSampleRate > 0;
    // TODO use the date parameter to buffer ! else transport won't work
    mode = effective_stretch_mode(mode);
    switch(mode)
    {
      default:
      case ossia::audio_stretch_mode::None: {
#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
        if(converts)
        {
          constexpr auto preset = get_samplerate_preset(
              ossia::audio_stretch_mode::Repitch);
          if(auto s = ossia::get_if<RepitchStretcher>(&m_stretch);
             s && s->repitchers.size() == channels && s->preset == preset)
          {
            s->transport(date);
          }
          else
          {
            m_stretch.emplace<repitch_stretcher>(preset, channels, 1024, date);
          }
          break;
        }
#endif
        if(auto s = ossia::get_if<RawStretcher>(&m_stretch))
        {
          s->transport(date);
        }
        else
        {
          m_stretch.emplace<RawStretcher>(date);
        }
        break;
      }

#if defined(OSSIA_ENABLE_RUBBERBAND)
      case ossia::audio_stretch_mode::RubberBandStandard:
      case ossia::audio_stretch_mode::RubberBandPercussive:
      case ossia::audio_stretch_mode::RubberBandStandardHQ:
      case ossia::audio_stretch_mode::RubberBandPercussiveHQ: {
        const auto preset = get_rubberband_preset(mode);
        if(auto s = ossia::get_if<RubberbandStretcher>(&m_stretch);
           s && s->options == preset)
        {
          s->transport(date);
        }
        else
        {
          m_stretch.emplace<rubberband_stretcher>(
              preset, channels, materialSampleRate, date);
        }
        ossia::get<RubberbandStretcher>(m_stretch)
            .set_rate_ratio(snd::rate_ratio(materialSampleRate, graphSampleRate));
        break;
      }
#endif

#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
      case ossia::audio_stretch_mode::Repitch:
      case ossia::audio_stretch_mode::RepitchMediumQ:
      case ossia::audio_stretch_mode::RepitchFastestQ: {
        const auto preset = get_samplerate_preset(mode);
        if(auto s = ossia::get_if<RepitchStretcher>(&m_stretch);
           s && s->repitchers.size() == channels && s->preset == preset)
        {
          s->transport(date);
        }
        else
        {
          // FIXME why 1024 here ?!
          m_stretch.emplace<repitch_stretcher>(preset, channels, 1024, date);
        }
        break;
      }
#endif
    }

    // A mode whose backend is compiled out falls back to raw_stretcher.
    m_stretching = (mode != ossia::audio_stretch_mode::None)
                   && (m_stretch.index() != RawStretcher);
  }

  /**
   * For a sound that will be started again while it plays (a clip, a cell of a
   * launcher): it keeps a second stretcher ready, for the next start. Off the
   * audio thread, after reset(). The modes that start again at no cost keep none.
   * \param post hands the work to a thread that is not real-time,
   *             see stretcher_spare
   */
  void make_restartable(
      stretcher_spare::post_fn post, std::size_t materialSampleRate)
  {
#if defined(OSSIA_ENABLE_RUBBERBAND)
    if(auto s = ossia::get_if<RubberbandStretcher>(&m_stretch))
      s->make_restartable(post, materialSampleRate);
#endif
  }

  //! Null for a sound that keeps none.
  [[nodiscard]] const stretcher_spares* spare() const noexcept
  {
#if defined(OSSIA_ENABLE_RUBBERBAND)
    if(auto s = ossia::get_if<RubberbandStretcher>(&m_stretch))
      return s->m_spare.get();
#endif
    return nullptr;
  }

  template <typename T>
  void prepare_start(T& audio_fetcher, int64_t date, double tempo_ratio, double rate_ratio)
  {
#if defined(OSSIA_ENABLE_RUBBERBAND)
    if(auto s = ossia::get_if<RubberbandStretcher>(&m_stretch))
      s->prepare_start(audio_fetcher, date, tempo_ratio, rate_ratio, true);
#endif
  }

  template <typename T>
  void
  run(T& audio_fetcher, const ossia::token_request& t, ossia::exec_state_facade e,
      double tempo_ratio, double rate_ratio, std::size_t chan, std::size_t len,
      int64_t samples_to_read, int64_t samples_to_write, int64_t samples_offset,
      const ossia::mutable_audio_span<double>& ap)
  {
    if(const double ratio = std::abs(rate_ratio * tempo_ratio); ratio > 0.)
      m_position += (t.forward() ? samples_to_write : -samples_to_write) / ratio;
    ossia::visit(
        [&](auto& stretcher) {
      stretcher.run(
          audio_fetcher, t, e, tempo_ratio, rate_ratio, chan, len, samples_to_read,
          samples_to_write, samples_offset, ap);
        },
        m_stretch);
  }

  //! Whether the mode asks for time-stretching; a converting None does not.
  [[nodiscard]] bool stretch() const noexcept { return m_stretching; }

private:
  double m_position{};
  bool m_stretching{};

  ossia::variant<
      raw_stretcher
#if defined(OSSIA_ENABLE_RUBBERBAND)
      ,
      rubberband_stretcher
#endif
#if defined(OSSIA_ENABLE_LIBSAMPLERATE)
      ,
      repitch_stretcher
#endif
      >
      m_stretch;
};

struct sound_processing_info
{
  time_value m_prev_date{time_value::infinite_min};

  time_value m_loop_duration{};
  time_value m_start_offset{};

  double tempo{};

  int64_t m_loop_duration_samples{};
  int64_t m_start_offset_samples{};

  double m_last_stretch{1.0};
  ossia::resampler m_resampler{};

  bool m_loops{};

  //! What holds the sound loops this part of it: see time_process::set_repeat.
  time_value m_repeat_start{};
  time_value m_repeat_duration{};
  sound_repeat m_repeat{};
  //! It has read some of it since it was last sent to a date.
  bool m_repeats{};

  //! What the tokens that the node did not run would have played
  struct missed_run
  {
    time_value last{};   //!< Where they end
    time_value from{};   //!< Where they go on from, if they moved
    double tempo{};      //!< Tempo there
    double frames{};     //!< Played since, before the conversion of the rate
    double unmeasured{}; //!< The same in model time: tokens without frames
    bool active{};
    bool moved{};
  } m_missed;

  void miss(const ossia::token_request& t) noexcept
  {
    if(t.date == t.prev_date && !t.discontinuity)
      return;
    if(!m_missed.active)
      m_missed = {.last = m_prev_date, .active = true};

    // A token that follows a missed one is marked as a jump, though it goes on
    // from there.
    auto& m = m_missed;
    const bool known = m.last != time_value{time_value::infinite_min};
    if((t.discontinuity && t.prev_date != m.last)
       || (known && (t.forward() ? t.prev_date < m.last : t.prev_date > m.last)))
    {
      m.from = t.prev_date;
      m.tempo = t.tempo;
      m.frames = 0.;
      m.unmeasured = 0.;
      m.moved = true;
    }
    m.last = t.date;
    if(t.paused() || t.speed == 0.)
      return;
    const double ratio = tempo > 0. && m_resampler.stretch() ? t.tempo / tempo : 1.;
    if(t.length_sample >= 0)
      m.frames += (t.forward() ? t.length_sample : -t.length_sample) * ratio;
    else
      m.unmeasured += double((t.date - t.prev_date).impl) * ratio;
  }

  //! Goes where the sound would be, had it run what it missed: the date is not
  //! enough, as the tempo may have changed meanwhile. False if there is nothing
  //! to take up, or if this token is elsewhere.
  bool take_up(
      const ossia::token_request& t, const ossia::exec_state_facade& e,
      int material_rate) noexcept
  {
    if(!std::exchange(m_missed.active, false) || m_missed.last != t.prev_date)
      return false;
    const double start = m_missed.moved ? double(file_sample_for_model_time(
                             m_missed.from, m_missed.tempo, material_rate))
                                        : m_resampler.position();
    if(m_missed.moved)
      m_repeats = false;
    const double played = m_missed.frames + m_missed.unmeasured * e.modelToSamples();
    m_resampler.transport(
        std::llround(start + played / snd::rate_ratio(material_rate, e.sampleRate())));
    return true;
  }

  void set_loop_info(
      ossia::time_value loop_duration, ossia::time_value start_offset, bool loops)
  {
    m_loop_duration = loop_duration;
    m_start_offset = start_offset;
    m_loops = loops;
  }

  [[nodiscard]] bool repeats() const noexcept { return m_repeat_duration > 0_tv; }

  //! Reads what a tick needs, once update_stretch() was called.
  template <typename T>
  void stretch(
      T& source, const ossia::token_request& t, ossia::exec_state_facade e,
      double stretch_ratio, double rate_ratio, std::size_t chan, std::size_t len,
      const snd::sample_read_info& samples, int64_t samples_offset,
      ossia::audio_port& ap)
  {
    const auto run = [&](auto& fetcher) {
      m_resampler.run(
          fetcher, t, e, stretch_ratio, rate_ratio, chan, len, samples.samples_to_read,
          samples.samples_to_write, samples_offset, ap);
    };
    if(!repeats()) [[likely]]
    {
      m_repeats = false;
      run(source);
      return;
    }

    const double ratio = rate_ratio > 0. ? rate_ratio : 1.;
    double frames = e.modelToSamples() / ratio;
    if(const double bpm = tempo > 0. && m_resampler.stretch() ? tempo : std::abs(t.tempo);
       bpm > 0.)
      frames *= ossia::root_tempo / bpm;
    m_repeat.frames = std::max(1., double(m_repeat_duration.impl) * frames);
    if(!std::exchange(m_repeats, true))
    {
      m_repeat.origin = double(m_repeat_start.impl) * frames;
      m_repeat.begin = std::llround(m_repeat.origin);
    }
    repeat_fetcher<T> fetcher{source, m_repeat, chan};
    run(fetcher);
    m_resampler.rebase(m_repeat.rebase(m_resampler.next_sample_to_read()));
  }

  // The host keeps the outgoing processor in its command until non-RT GC.
  void swap_resampler(ossia::resampler& next)
  {
    const auto date = m_resampler.next_sample_to_read();
    std::swap(m_resampler, next);
    m_resampler.transport(date);
  }

  void set_resampler(ossia::resampler&& r)
  {
    auto date = m_resampler.next_sample_to_read();
    m_resampler = std::move(r);
    m_resampler.transport(date);
  }

  void set_native_tempo(double v) { tempo = v; }

  [[nodiscard]] stretcher_content start_content(int64_t frames) const noexcept
  {
    return {
        .frames = frames,
        .offset = m_start_offset_samples,
        .loop = m_loops ? m_loop_duration_samples : 0};
  }

  //! Off the audio thread, for a node that does not play: what its first start
  //! at `timeline_tempo` needs is computed here rather than in the tick. When it
  //! starts at `from`, the beginning is ready too, for when it loops.
  template <typename T>
  void prepare_start(
      T& audio_fetcher, double timeline_tempo, ossia::exec_state_facade e,
      int material_rate, time_value from = {})
  {
    if(!m_resampler.spare() || material_rate <= 0 || !(timeline_tempo > 0.))
      return;
    ossia::token_request t;
    t.tempo = timeline_tempo;
    const double rate_ratio = snd::rate_ratio(material_rate, e.sampleRate());
    const double stretch_ratio = update_stretch(t, e, rate_ratio);
    const auto prepare = [&](time_value date) {
      m_resampler.prepare_start(
          audio_fetcher, file_sample_for_model_time(date, timeline_tempo, material_rate),
          stretch_ratio, rate_ratio);
    };
    prepare(0_tv);
    if(from > 0_tv)
      prepare(from);
  }

  // File sample an already-playing sound has reached at a given model date,
  // i.e. where a sound dropped in mid-playback must seek to align with it.
  //
  // When stretching, both the model clock and the file consumption scale
  // with the live tempo: the interval advances its date by
  // tempo / root_tempo model samples per physical sample, and the stretcher
  // consumes tempo / file_tempo file samples per physical sample. Their
  // ratio is root_tempo / file_tempo whatever the transport tempo, tempo
  // curve or speed are doing, so the file position is a pure function of
  // the model date and the file's own tempo. Scaling by the *live* tempo
  // here - as this used to do - lands wrong by a factor of
  // live_tempo / root_tempo, i.e. it is only right at 120 BPM.
  //
  // In raw mode the file advances at one sample per physical sample while
  // the model still runs at tempo / root_tempo, so there the live tempo is
  // exactly what is needed to unscale the date; when it is not known
  // (timeline_tempo == 0), the date is used as-is.
  [[nodiscard]] int64_t file_sample_for_model_time(
      time_value date, double timeline_tempo,
      int file_sample_rate) const noexcept
  {
    const double bpm = m_resampler.stretch() && tempo > 0.0
                           ? tempo : std::abs(timeline_tempo);
    if(!(bpm > 0.))
      return to_sample(date, file_sample_rate);
    const double frames = double(date.impl) * file_sample_rate / flicks_per_second<double>;
    return std::llround(frames * ossia::root_tempo / bpm);
  }

  //! Loop and start-offset counts index the material, so model time goes
  //! through the material's rate rather than the graph's.
  double update_stretch(
      const ossia::token_request& t, const ossia::exec_state_facade& e,
      double rate_ratio = 1.) noexcept
  {
    double stretch_ratio = 1.;
    double model_ratio = 1.;
    if(tempo != 0. && m_resampler.stretch())
    {
      model_ratio = ossia::root_tempo / this->tempo;
      stretch_ratio = this->tempo / t.tempo;
    }
    // Raw offsets and loop lengths are material times. Only the playhead
    // (file_sample_for_model_time) follows the transport clock. Re-scaling
    // the window on every tick would move it under tempo automation.
    if(!(rate_ratio > 0.))
      rate_ratio = 1.;
    const double to_material = e.modelToSamples() * model_ratio / rate_ratio;

    // Round only after both tempo and sample-rate conversion: integer model
    // flicks can represent a source frame boundary just below the exact frame.
    m_loop_duration_samples = std::llround(m_loop_duration.impl * to_material);
    m_start_offset_samples = std::llround(m_start_offset.impl * to_material);
    return stretch_ratio;
  }
};

class sound_node
    : public ossia::nonowning_graph_node
    , public sound_processing_info
{
public:
  //! A path received here asks for another file to be played. The node cannot
  //! load it on the audio thread: it hands it to the host through on_file,
  //! which is set before the node runs and must not block.
  ossia::value_inlet file_in;
  std::function<void(const std::string&)> on_file;

  sound_node() { m_inlets.push_back(&file_in); }

  // The host can preallocate the path and request retry on a full UI queue.
  void reserve_file_path(std::size_t bytes)
  {
    m_last_file.reserve(bytes);
    m_path_limit = bytes;
  }
  void retry_file_request() noexcept { m_retry_file = true; }

  void token_missed(const ossia::token_request& t) noexcept override { miss(t); }

  virtual void transport(time_value date) = 0;

  // Tempo-aware overload; resampling subclasses override to seek the file
  // pointer correctly when file_tempo != timeline_tempo. current_tempo == 0
  // means unknown and falls back to the non-stretch path.
  virtual void transport(
      time_value date, const ossia::tick_transport_info& transport_info)
  {
    (void)transport_info;
    transport(date);
  }

protected:
  //! Called first by run(): the paths received this tick go to the host
  void read_file_inlet() noexcept
  {
    if(!on_file)
      return;
    // A File inlet is a selection, not an event stream: the last value wins.
    const std::string* latest{};
    for(const auto& v : file_in->get_data())
      if(auto* path = v.value.target<std::string>())
        latest = path;
    if(latest && latest->size() <= m_path_limit && *latest != m_last_file)
    {
      m_last_file = *latest;
      m_retry_file = true;
    }
    if(m_retry_file)
    {
      m_retry_file = false;
      on_file(m_last_file);
    }
  }

private:
  std::size_t m_path_limit{std::string::npos};
  bool m_retry_file{};
  std::string m_last_file;
};

class dummy_sound_node final : public sound_node
{
public:
  ossia::audio_outlet audio_out;
  dummy_sound_node()
  {
    // Add a dummy outlet so that interval can connect propagation to it
    m_outlets.push_back(&audio_out);
  }

  std::string label() const noexcept override { return "dummy_sound_node"; }

  void transport(time_value date) override { }

  void run(const ossia::token_request& t, ossia::exec_state_facade e) noexcept override
  {
    read_file_inlet();
  }
};

#if defined(OSSIA_SCENARIO_DATAFLOW)
class sound_process final : public ossia::node_process
{
public:
  using ossia::node_process::node_process;

protected:
  void state(const ossia::token_request& req) override
  {
    // TODO here we should also pass the execution state so that we can
    // leverage the timing info & transform loop_duration / start_offset in
    // samples right here...
    auto& snd = static_cast<sound_node&>(*this->node);
    snd.set_loop_info(m_loop_duration, m_start_offset, m_loops);

    // Start offset and looping are done manually inside the sound nodes
    // since it is much more efficient in this case
    // (see fetch_audio)
    // Without stretching, a pass played at two speeds does not end with the
    // sound: the next one starts it again.
    const bool goes_on = std::exchange(m_next_pass, false)
                         && (snd.m_resampler.stretch()
                             || (m_speed == req.speed && m_tempo == req.tempo));
    m_last_date = req.date;
    if(!goes_on)
    {
      node->request(req);
      if(req.discontinuity || req.prev_date == snd.m_repeat_start)
      {
        m_speed = req.speed;
        m_tempo = req.tempo;
      }
      return;
    }

    if(!node->requested_tokens.empty())
    {
      auto& last = node->requested_tokens.back();
      const time_value played = last.date - last.prev_date;
      const time_value plays = req.date - req.prev_date;
      if(last.speed == req.speed && last.tempo == req.tempo && last.length_sample >= 0
         && req.length_sample >= 0
         && last.start_sample + last.length_sample == req.start_sample)
      {
        if(req.forward())
        {
          last.date += plays;
        }
        else
        {
          last.date = req.date;
          last.prev_date = req.date - plays - played;
        }
        last.length_sample += req.length_sample;
        last.end_discontinuous = req.end_discontinuous;
        return;
      }
    }
    auto next = req;
    next.discontinuity = false;
    next.start_discontinuous = false;
    node->request(next);
  }

  // What was requested before the jump has not played yet: the node moves
  // when it runs the next token, which carries the discontinuity.
  void offset_impl(time_value date) override
  {
    m_next_pass = false;
    if(this->node->requested_tokens.empty())
      static_cast<sound_node&>(*this->node).transport(date);
  }
  void
  offset_impl(time_value date, const ossia::tick_transport_info& info) override
  {
    m_next_pass = false;
    if(this->node->requested_tokens.empty())
      static_cast<sound_node&>(*this->node).transport(date, info);
  }
  //! The next token carries the discontinuity, unless it is the next pass of what
  //! the node repeats by itself.
  void loop_to(time_value date) override
  {
    const auto& n = static_cast<const sound_node&>(*this->node);
    const time_value begin = n.m_repeat_start;
    const time_value length = n.m_repeat_duration;
    // From one end to the other: a relaunch can come from anywhere.
    m_next_pass = n.repeats() && (date == begin || date == begin + length)
                  && (m_last_date - begin).impl % length.impl == 0;
  }
  bool can_repeat() const noexcept override { return true; }
  void set_repeat(time_value begin, time_value length) override
  {
    auto& n = static_cast<sound_node&>(*this->node);
    n.m_repeat_start = begin;
    n.m_repeat_duration = length;
  }
  void transport_impl(time_value date) override
  {
    m_next_pass = false;
    if(this->node->requested_tokens.empty())
      static_cast<sound_node&>(*this->node).transport(date);
  }
  void transport_impl(
      time_value date, const ossia::tick_transport_info& info) override
  {
    m_next_pass = false;
    if(this->node->requested_tokens.empty())
      static_cast<sound_node&>(*this->node).transport(date, info);
  }

private:
  time_value m_last_date{};
  //! At the start of the pass
  double m_speed{};
  double m_tempo{};
  bool m_next_pass{};
};
#endif

}
