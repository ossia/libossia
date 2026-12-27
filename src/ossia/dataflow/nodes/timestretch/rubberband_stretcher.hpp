#pragma once
#include <ossia/detail/config.hpp>

#if defined(OSSIA_ENABLE_RUBBERBAND)
#include <ossia/dataflow/audio_port.hpp>
#include <ossia/dataflow/audio_stretch_mode.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/nodes/media.hpp>
#include <ossia/dataflow/nodes/timestretch/stretcher_spare.hpp>
#include <ossia/dataflow/token_request.hpp>

#if __has_include(<RubberBandStretcher.h>)
#include <RubberBandStretcher.h>
#elif __has_include(<rubberband/RubberBandStretcher.h>)
#include <rubberband/RubberBandStretcher.h>
#endif

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace ossia
{
static constexpr auto get_rubberband_preset(ossia::audio_stretch_mode mode)
{
  using opt_t = RubberBand::RubberBandStretcher::Option;
  using preset_t = RubberBand::RubberBandStretcher::PresetOption;
  uint32_t preset = opt_t::OptionProcessRealTime | opt_t::OptionThreadingNever;
  switch(mode)
  {
    case ossia::audio_stretch_mode::RubberBandStandard:
      break;

    case ossia::audio_stretch_mode::RubberBandPercussive:
      preset |= preset_t::PercussiveOptions;
      break;

    case ossia::audio_stretch_mode::RubberBandStandardHQ:
      preset |= RubberBand::RubberBandStretcher::OptionEngineFiner;
      preset |= RubberBand::RubberBandStretcher::OptionPitchHighConsistency;
      break;

    case ossia::audio_stretch_mode::RubberBandPercussiveHQ:
      preset |= preset_t::PercussiveOptions;
      preset |= RubberBand::RubberBandStretcher::OptionEngineFiner;
      preset |= RubberBand::RubberBandStretcher::OptionPitchHighConsistency;
      break;

    default:
      break;
  }

  return preset;
}

struct rubberband_stretcher
{
  // Priming variants exposed for the sound sync test sweeps; production uses
  // BareRecipe, the recipe the RubberBand documentation prescribes for
  // real-time mode: pad the input with getPreferredStartPad() zeros and trim
  // getStartDelay() samples from the output. ZeroPadOnly, the previous
  // default, skips the trim and therefore plays every stretched sound
  // getStartDelay() samples (~23 ms at 44.1 kHz) late - late relative to raw
  // and repitched sounds, and late by a ratio-dependent amount, so two
  // stretched files at different source tempos flam against each other too.
  enum class prime_strategy : uint8_t
  {
    NoPrime,
    ZeroPadOnly,
    BareRecipe,
    ExtendedDrain,
    PreRollRealAudio,
  };
  static inline prime_strategy s_prime_strategy{prime_strategy::BareRecipe};

  rubberband_stretcher(
      uint32_t opt, std::size_t channels, std::size_t sampleRate, int64_t pos)
      : m_rubberBand{std::make_unique<RubberBand::RubberBandStretcher>(
          sampleRate, channels, opt)}
      , next_sample_to_read{pos}
      , options{opt}
  {
    m_channels = channels;
    size_prime_pad();
  }

  //! getPreferredStartPad() moves with the pitch scale, so this has to be
  //! redone whenever that changes or prime() silently gives up.
  void size_prime_pad()
  {
    const std::size_t pad
        = m_rubberBand ? m_rubberBand->getPreferredStartPad() : 0;
    if(m_channels > 0 && pad > 0)
    {
      m_prime_zero_storage.assign(m_channels * pad, 0.f);
      m_prime_zero_ptrs.resize(m_channels);
      for(std::size_t c = 0; c < m_channels; ++c)
      {
        m_prime_zero_ptrs[c] = m_prime_zero_storage.data() + c * pad;
      }
    }
  }

  rubberband_stretcher(const rubberband_stretcher&) = delete;
  rubberband_stretcher& operator=(const rubberband_stretcher&) = delete;
  rubberband_stretcher(rubberband_stretcher&&) = default;
  rubberband_stretcher& operator=(rubberband_stretcher&&) = default;

  std::unique_ptr<RubberBand::RubberBandStretcher> m_rubberBand;
  int64_t next_sample_to_read = 0;
  uint32_t options{};
  bool m_needs_prime{true};

  std::size_t m_channels{};

  // Zero-pad scratch buffer for prime(), sized in the ctor.
  std::vector<float> m_prime_zero_storage;
  std::vector<float*> m_prime_zero_ptrs;

  //! Only for a sound that is started again and again.
  std::unique_ptr<stretcher_spares> m_spare;

  [[nodiscard]] int64_t start_delay() const noexcept
  {
    return m_rubberBand ? int64_t(m_rubberBand->getStartDelay()) : 0;
  }

  //! Off the audio thread: changing the pitch scale makes RubberBand
  //! reconfigure, which allocates.
  void set_rate_ratio(double ratio)
  {
    const double pitch = (ratio != 0.) ? 1. / ratio : 1.;
    if(m_rubberBand && pitch != m_rubberBand->getPitchScale())
    {
      m_rubberBand->setPitchScale(pitch);
      size_prime_pad();
    }
  }

  /**
   * Off the audio thread, once the rate ratio is set. From then on, a start from
   * a place already started from takes a stretcher made ready elsewhere, instead
   * of resetting and priming this one. `post` has it prepared again, see
   * stretcher_spare.
   */
  void make_restartable(stretcher_spare::post_fn post, std::size_t sample_rate)
  {
    m_spare = std::make_unique<stretcher_spares>();
    m_spare->first = make_spare(post, sample_rate);
  }

  //! Off the audio thread, before this plays: what the first start needs is done
  //! here, and the spare one is asked for. Again with another date for a sound
  //! that starts from two places: the last one is where it starts first.
  template <typename T>
  void prepare_start(
      T& audio_fetcher, int64_t date, double tempo_ratio, double rate_ratio, bool forward)
  {
    if(!m_spare)
      return;
    if(const auto& first = *m_spare->first;
       !m_spare->second && m_spare->started && m_spare->current.sample != date)
      m_spare->second = make_spare(first.post, first.sample_rate);
    transport(date);
    start_again(
        audio_fetcher, time_ratio(tempo_ratio, rate_ratio), m_channels, forward);
    m_spare->started = true;
    m_spare->dirty = false;
    m_spare->missed = 0;
    next_sample_to_read = date;
    m_needs_prime = true;
  }

  [[nodiscard]] static double time_ratio(double tempo_ratio, double rate_ratio) noexcept
  {
    return std::min(70., std::abs(tempo_ratio) * std::abs(rate_ratio));
  }

  void transport(int64_t date)
  {
    if(m_spare)
    {
      // The place to start from is known once the next tick runs.
      m_spare->dirty |= !m_needs_prime;
      next_sample_to_read = date;
      m_needs_prime = true;
      return;
    }
    // Nothing was fed since the last reset
    if(!m_needs_prime)
      m_rubberBand->reset();
    next_sample_to_read = date;
    m_needs_prime = true;
  }

  template <typename T>
  void
  run(T& audio_fetcher, const ossia::token_request& t, ossia::exec_state_facade e,
      double tempo_ratio, double rate_ratio, const std::size_t chan,
      const std::size_t len, int64_t samples_to_read, const int64_t samples_to_write,
      const int64_t samples_offset, const ossia::mutable_audio_span<double>& ap) noexcept
  {
    // Fed at the material's rate and drained one frame per graph frame, so a
    // rate conversion is a time ratio; the pitch scale undoes the transposition
    // that comes with it.
    const double abs_tempo_ratio = time_ratio(tempo_ratio, rate_ratio);
    if(m_spare)
    {
      if(m_needs_prime) [[unlikely]]
        start_again(audio_fetcher, abs_tempo_ratio, chan, t.forward());
      else
        m_spare->follow(abs_tempo_ratio);
    }
    if(abs_tempo_ratio != m_rubberBand->getTimeRatio())
    {
      m_rubberBand->setTimeRatio(abs_tempo_ratio);
    }

    // Lazy pre-roll on first run after ctor/transport(); see prime().
    if(m_needs_prime) [[unlikely]]
    {
      prime(audio_fetcher, chan, t.forward());
      m_needs_prime = false;
    }

    // TODO : if T::sample_type == float we could leverage it directly as
    // input
    const int max_chan = std::max(chan, m_rubberBand->getChannelCount());
    const int frames = std::max((int64_t)16, samples_to_read);
    float** const input = (float**)alloca(sizeof(float*) * max_chan);
    float** const output = (float**)alloca(sizeof(float*) * max_chan);
    for(std::size_t i = 0; i < chan; i++)
    {
      input[i] = (float*)alloca(sizeof(float) * frames);
      output[i] = (float*)alloca(sizeof(float) * samples_to_write);
    }
    for(std::size_t i = chan; i < m_rubberBand->getChannelCount(); i++)
    {
      input[i] = (float*)alloca(sizeof(float) * frames);
      std::fill_n(input[i], frames, 0.f);
      output[i] = (float*)alloca(sizeof(float) * samples_to_write);
    }

    if(t.forward())
    {
      while(m_rubberBand->available() < samples_to_write)
      {
        audio_fetcher.fetch_audio(next_sample_to_read, samples_to_read, input);

        m_rubberBand->process(input, samples_to_read, false);

        next_sample_to_read += samples_to_read;
        samples_to_read = 16;
      }

      m_rubberBand->retrieve(
          output, std::min((int)samples_to_write, m_rubberBand->available()));

      for(std::size_t i = 0; i < chan; i++)
      {
        for(int64_t j = 0; j < samples_to_write; j++)
        {
          ap[i][j + samples_offset] = double(output[i][j]);
        }
      }
    }
    else
    {
      // Backward playback:
      while(m_rubberBand->available() < samples_to_write)
      {
        audio_fetcher.fetch_audio_backward(next_sample_to_read - 1, samples_to_read, input);

        m_rubberBand->process(input, samples_to_read, false);

        next_sample_to_read -= samples_to_read;
        samples_to_read = 16;
      }

      const int retrieved = m_rubberBand->retrieve(
          output, std::min((int)samples_to_write, m_rubberBand->available()));

      for(std::size_t i = 0; i < chan; i++)
      {
        for(int64_t j = 0; j < samples_to_write; j++)
        {
          ap[i][j + samples_offset] = double(output[i][j]);
        }
      }
    }
  }

private:
  std::shared_ptr<stretcher_spare>
  make_spare(stretcher_spare::post_fn post, std::size_t sample_rate) const
  {
    auto s = std::make_shared<stretcher_spare>();
    s->post = post;
    s->options = options;
    s->channels = m_channels;
    s->sample_rate = sample_rate;
    s->pitch_scale = m_rubberBand->getPitchScale();
    s->prepare = &rubberband_stretcher::prepare_spare;
    s->reserve_start(stretcher_spare::initial_frames);
    return s;
  }

  template <typename T>
  void
  start_again(T& audio_fetcher, double ratio, std::size_t chan, bool forward) noexcept
  {
    auto& spare = *m_spare;
    stretcher_start at{.sample = next_sample_to_read, .ratio = ratio, .forward = forward};
    if constexpr(requires { audio_fetcher.start_content(); })
      at.content = audio_fetcher.start_content();
    m_needs_prime = false;

    // What prepare_start() did.
    if(std::exchange(spare.started, false))
    {
      if(at.starts_as(spare.current, spare.current_read))
      {
        next_sample_to_read = spare.current_next_sample;
        spare.dirty = false;
        return;
      }
      spare.dirty = true;
    }

    if(spare.take(at, m_rubberBand, next_sample_to_read))
    {
      spare.dirty = false;
      return;
    }

    if(std::exchange(spare.dirty, false))
      m_rubberBand->reset();
    m_rubberBand->setTimeRatio(ratio);
    if(auto next = spare.begin_recording(at))
    {
      stretcher_spare::recorder<T> fetcher{audio_fetcher, *next};
      prime(fetcher, chan, forward);
      spare.current = at;
      spare.current_next_sample = next_sample_to_read;
      if constexpr(requires { audio_fetcher.reads_anywhere; })
        read_ahead(fetcher, forward);
      spare.current_read = next->recorded;
      next->request();
    }
    else
    {
      prime(audio_fetcher, chan, forward);
    }
  }

  //! A faster tempo reads more before the first sample is heard.
  template <typename T>
  void read_ahead(T& fetcher, bool forward) noexcept
  {
    constexpr int chunk = 256;
    const std::size_t channels = m_rubberBand->getChannelCount();
    float** const input = (float**)alloca(sizeof(float*) * channels);
    for(std::size_t i = 0; i < channels; i++)
    {
      input[i] = (float*)alloca(sizeof(float) * chunk);
      std::fill_n(input[i], chunk, 0.f);
    }
    int64_t at = next_sample_to_read;
    for(int64_t n = 0; n < stretcher_spare::ahead_frames; n += chunk)
    {
      if(forward)
        fetcher.fetch_audio(at, chunk, input);
      else
        fetcher.fetch_audio_backward(at - 1, chunk, input);
      at += forward ? chunk : -chunk;
    }
  }

  //! In the thread that prepares the spare ones. False when what was recorded
  //! is too short for this tempo.
  static bool prepare_spare(stretcher_spare& spare)
  {
    // A reset leaves something of the past in the finer engine.
    if(!spare.stretcher
       || (spare.options & RubberBand::RubberBandStretcher::OptionEngineFiner))
      spare.stretcher = std::make_unique<RubberBand::RubberBandStretcher>(
          spare.sample_rate, spare.channels, spare.options);
    else
      spare.stretcher->reset();
    if(spare.pitch_scale != spare.stretcher->getPitchScale())
      spare.stretcher->setPitchScale(spare.pitch_scale);
    spare.stretcher->setTimeRatio(spare.start.ratio);

    rubberband_stretcher s{
        std::move(spare.stretcher), spare.options, spare.channels, spare.start.sample};
    stretcher_spare::player fetcher{spare};
    s.prime(fetcher, spare.channels, spare.start.forward);
    spare.next_sample_to_read = s.next_sample_to_read;
    spare.stretcher = std::move(s.m_rubberBand);
    return fetcher.read <= spare.recorded;
  }

  rubberband_stretcher(
      std::unique_ptr<RubberBand::RubberBandStretcher> s, uint32_t opt,
      std::size_t channels, int64_t pos)
      : m_rubberBand{std::move(s)}
      , next_sample_to_read{pos}
      , options{opt}
  {
    m_channels = channels;
    size_prime_pad();
  }

  // Run the s_prime_strategy variant before the first audible frame.
  template <typename T>
  void prime(T& audio_fetcher, std::size_t chan, bool forward) noexcept
  {
    if(!m_rubberBand || chan == 0)
      return;

    const auto strategy = s_prime_strategy;
    if(strategy == prime_strategy::NoPrime)
      return;

    if(strategy == prime_strategy::PreRollRealAudio)
    {
      // pad ≈ windowSize/2 per RubberBand::getPreferredStartPad docs.
      const int64_t window = 2 * int64_t(m_rubberBand->getPreferredStartPad());

      // Fall through to ZeroPadOnly if there isn't enough past content.
      if(window > 0 && (forward ? next_sample_to_read >= window : true))
      {
        constexpr int prime_fetch_chunk = 256;
        float** const input
            = (float**)alloca(sizeof(float*) * m_rubberBand->getChannelCount());
        float** const output
            = (float**)alloca(sizeof(float*) * m_rubberBand->getChannelCount());
        for(std::size_t i = 0; i < m_rubberBand->getChannelCount(); i++)
        {
          input[i] = (float*)alloca(sizeof(float) * prime_fetch_chunk);
          output[i] = (float*)alloca(sizeof(float) * prime_fetch_chunk);
        }

        if(forward)
          next_sample_to_read -= window;
        else
          next_sample_to_read += window;

        int64_t fed = 0;
        while(fed < window)
        {
          const int64_t chunk
              = std::min<int64_t>(prime_fetch_chunk, window - fed);
          if(forward)
          {
            audio_fetcher.fetch_audio(next_sample_to_read, chunk, input);
            next_sample_to_read += chunk;
          }
          else
          {
            audio_fetcher.fetch_audio_backward(next_sample_to_read - 1, chunk, input);
            next_sample_to_read -= chunk;
          }
          m_rubberBand->process(input, int(chunk), false);
          fed += chunk;
        }

        // Drain pre-K outputs; feed zeros once real input is exhausted
        // to avoid consuming the file beyond K.
        const int64_t target_drain
            = std::max<int64_t>(0, window - int64_t(m_rubberBand->getStartDelay()));
        int64_t drained = 0;
        int safety = 0;
        while(drained < target_drain && safety++ < 4096)
        {
          while(m_rubberBand->available() <= 0)
          {
            std::fill_n(input[0], prime_fetch_chunk, 0.f);
            for(std::size_t i = 1; i < m_rubberBand->getChannelCount(); i++)
              std::fill_n(input[i], prime_fetch_chunk, 0.f);
            m_rubberBand->process(input, prime_fetch_chunk, false);
          }
          const int avail = m_rubberBand->available();
          const int to_take = int(std::min<int64_t>(
              target_drain - drained,
              std::min<int64_t>(avail, prime_fetch_chunk)));
          m_rubberBand->retrieve(output, to_take);
          drained += to_take;
        }
        return;
      }
    }

    const int64_t toPad = int64_t(m_rubberBand->getPreferredStartPad());
    if(toPad <= 0)
      return;

    // Bail without allocating if a later setPitchScale() outgrew the buffer.
    if(int64_t(m_prime_zero_storage.size()) < int64_t(chan) * toPad
       || int64_t(m_prime_zero_ptrs.size()) < int64_t(chan))
    {
      return;
    }

    m_rubberBand->process(
        m_prime_zero_ptrs.data(), int(toPad), /*final=*/false);

    if(strategy == prime_strategy::ZeroPadOnly
       || strategy == prime_strategy::PreRollRealAudio)
      return;

    int64_t drain_target;
    if(strategy == prime_strategy::ExtendedDrain)
    {
      drain_target = 2 * toPad;
    }
    else
    {
      drain_target = int64_t(m_rubberBand->getStartDelay());

      // The R2 engine reports aWindowSize/2 scaled only by the pitch, never
      // by the time ratio, but the sample where input 0 actually surfaces in
      // the output moves with the ratio. Measured with the click-track
      // harness (SoundSyncTest) over ratios 0.52..1.17, the position is
      // startDelay + ~0.375 * pad * (1 - ratio) within R2's own transient
      // jitter, so trim that much more (or less). R3 accounts for the ratio
      // itself.
      if(!(options & RubberBand::RubberBandStretcher::OptionEngineFiner))
      {
        drain_target += int64_t(std::llround(
            0.375 * double(toPad) * (1.0 - m_rubberBand->getTimeRatio())));
      }
      if(drain_target < 0)
        drain_target = 0;
    }
    if(drain_target <= 0)
      return;

    constexpr int prime_fetch_chunk = 256;
    float** const input
        = (float**)alloca(sizeof(float*) * m_rubberBand->getChannelCount());
    float** const output
        = (float**)alloca(sizeof(float*) * m_rubberBand->getChannelCount());
    for(std::size_t i = 0; i < m_rubberBand->getChannelCount(); i++)
    {
      input[i] = (float*)alloca(sizeof(float) * prime_fetch_chunk);
      output[i] = (float*)alloca(sizeof(float) * prime_fetch_chunk);
      std::fill_n(input[i], prime_fetch_chunk, 0.f);
    }

    int64_t drained = 0;
    int safety = 0;
    while(drained < drain_target && safety++ < 4096)
    {
      while(m_rubberBand->available() <= 0)
      {
        if(forward)
        {
          audio_fetcher.fetch_audio(
              next_sample_to_read, prime_fetch_chunk, input);
          next_sample_to_read += prime_fetch_chunk;
        }
        else
        {
          audio_fetcher.fetch_audio_backward(
              next_sample_to_read - 1, prime_fetch_chunk, input);
          next_sample_to_read -= prime_fetch_chunk;
        }
        m_rubberBand->process(input, prime_fetch_chunk, false);
      }

      const int available = m_rubberBand->available();
      const int to_take = int(std::min<int64_t>(
          drain_target - drained, std::min<int64_t>(available, prime_fetch_chunk)));
      m_rubberBand->retrieve(output, to_take);
      drained += to_take;
    }
  }
};
}
#else
#include <ossia/dataflow/nodes/timestretch/raw_stretcher.hpp>

namespace ossia
{
static constexpr uint32_t get_rubberband_preset(ossia::audio_stretch_mode mode)
{
  return 0;
}
using rubberband_stretcher = raw_stretcher;
}
#endif
