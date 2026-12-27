#pragma once
#include <ossia/dataflow/graph_node.hpp>

#include <atomic>
#include <ossia/dataflow/nodes/sound.hpp>
#include <ossia/dataflow/nodes/sound_utils.hpp>

namespace ossia::nodes
{

struct sound_sampler
{
  void set_start(std::size_t v) { start = v; }

  void set_upmix(std::size_t v) { upmix = v; }

  [[nodiscard]] std::size_t channels() const { return m_sound ? m_sound->data.size() : 0; }

  [[nodiscard]] std::size_t duration() const
  {
    return channels() ? m_sound->data.front().size() : 0;
  }

  void transport(time_value date)
  {
    // No transport info: the live tempo is unknown, but the stretching seek
    // only needs the file's own tempo (see file_sample_for_model_time).
    info->m_resampler.transport(
        info->file_sample_for_model_time(date, 0., m_dataSampleRate));
  }

  void transport(time_value date, const ossia::tick_transport_info& tinfo)
  {
    info->m_resampler.transport(info->file_sample_for_model_time(
        date, tinfo.current_tempo, m_dataSampleRate));
  }

  // Prepare channel views before publication. The decoder owns the suffix;
  // it never resizes the storage or writes a published frame again.
  struct material
  {
    audio_handle owner;
    std::shared_ptr<const std::atomic<std::size_t>> published;
    audio_span<float> data;
    std::size_t rate{};

    void refresh() noexcept
    {
      if(!published || data.empty())
        return;
      const auto frames = published->load(std::memory_order_acquire);
      if(frames != data.front().size())
        for(std::size_t i = 0; i < data.size(); ++i)
        {
          const auto& channel = owner->data[i];
          data[i] = {channel.data(), std::min(frames, channel.size())};
        }
    }
  };

  static std::unique_ptr<material> prepare_sound(
      const audio_handle& handle, int rate,
      std::shared_ptr<const std::atomic<std::size_t>> published = {})
  {
    if(!handle)
      return {};
    auto sound = std::make_unique<material>();
    sound->owner = handle;
    sound->rate = rate;
    sound->published = std::move(published);
    sound->data.reserve(handle->data.size());
    for(const auto& channel : handle->data)
      sound->data.emplace_back(channel.data(), sound->published ? 0 : channel.size());
    sound->refresh();
    return sound;
  }

  void swap_sound(std::unique_ptr<material>& prepared) noexcept
  {
    m_sound.swap(prepared);
    m_dataSampleRate = m_sound ? m_sound->rate : 0;
  }

  // Used for testing only
  void set_sound(audio_array data)
  {
    auto handle = std::make_shared<audio_data>();
    handle->data = std::move(data);
    set_sound(handle, handle->data.size(), 44100);
    info->m_resampler.reset(0, audio_stretch_mode::None, channels(), 44100, 44100);
  }

  void set_sound(const audio_handle& hdl, int, int sampleRate)
  {
    auto prepared = prepare_sound(hdl, sampleRate);
    swap_sound(prepared);
  }

  void refresh() noexcept
  {
    if(m_sound)
      m_sound->refresh();
  }

  //! At no cost: a stretcher may read further than it plays.
  static constexpr bool reads_anywhere = true;
  [[nodiscard]] stretcher_content start_content() const noexcept
  {
    return info->start_content(int64_t(duration()));
  }

  template <typename T>
  void fetch_audio(
      const int64_t start, const int64_t samples_to_write,
      T** const audio_array) const noexcept
  {
    if(!m_sound)
      return;
    read_audio_from_buffer(
        m_sound->data, start, samples_to_write, info->m_start_offset_samples,
        info->m_loop_duration_samples, info->m_loops, audio_array);
  }

  template <typename T>
  void fetch_audio_backward(
      const int64_t start, const int64_t samples_to_write,
      T** const audio_array) const noexcept
  {
    if(!m_sound)
      return;
    read_audio_from_buffer_backward(
        m_sound->data, start, samples_to_write, info->m_start_offset_samples,
        info->m_loop_duration_samples, info->m_loops, audio_array);
  }

  void run(const ossia::token_request& t, ossia::exec_state_facade e) noexcept
  {
    if(!channels())
      return;

    refresh();
    const std::size_t chan = channels();
    const std::size_t len = duration();
    ossia::audio_port& ap = *audio_out;
    ossia::snd::undo_start_offset(start, std::max(this->upmix, chan), ap);
    ap.set_channels(std::max(this->upmix, chan));

    if(t.discontinuity)
    {
      if(!info->take_up(t, e, int(m_dataSampleRate)))
      {
        ossia::tick_transport_info at{};
        at.current_tempo = t.tempo;
        transport(t.prev_date, at);
        info->m_repeats = false;
      }
      info->m_prev_date = t.prev_date;
    }

    const auto samples = snd::sample_info(e.bufferSize(), e.modelToSamples(), t);
    const auto samples_to_write = samples.samples_to_write;
    // Only the write count decides whether there is anything to do, as in
    // sound_mmap and sound_libav. The read count is a floor over absolute model
    // time while the write count is a floor over the offset into the buffer, so
    // a tick can legitimately cover a sample without consuming a whole new one;
    // bailing here left a hole and a stale m_prev_date.
    if(samples_to_write <= 0)
      return;

    assert(samples_to_write > 0);

    const auto samples_offset = t.physical_start(e.modelToSamples());

    if(info->repeats())
    {
      // The dates go back at each pass.
    }
    else if(t.forward())
    {
      if(t.prev_date < info->m_prev_date)
      {
        // First run after add_time_process() left the stretcher already
        // primed; calling transport() again would reset it.
        if(info->m_prev_date == ossia::time_value{ossia::time_value::infinite_min})
          info->m_prev_date = t.prev_date;
        else
          transport(t.prev_date);
      }
    }
    else
    {
      if(t.prev_date > info->m_prev_date)
      {
        if(info->m_prev_date == ossia::time_value{ossia::time_value::infinite_min})
          info->m_prev_date = t.prev_date;
        else
          transport(t.prev_date);
      }
    }

    for(std::size_t i = 0; i < chan; ++i)
    {
      ap.channel(i).resize(e.bufferSize());
    }

    const double rate_ratio = snd::rate_ratio(m_dataSampleRate, e.sampleRate());
    const double stretch_ratio = info->update_stretch(t, e, rate_ratio);
    const double abs_stretch_ratio = std::abs(stretch_ratio);

    info->stretch(
        *this, t, e, stretch_ratio, rate_ratio, chan, len, samples, samples_offset,
        ap);

    // Starting at the beginning of the sound needs no fade: its first sample is
    // where the sound starts, and a fade over the buffer would eat the attack.
    const bool start_discontinuous
        = (t.start_discontinuous && t.prev_date.impl != 0) || (m_last_stretch > 70.);
    const bool end_discontinuous = t.end_discontinuous || (abs_stretch_ratio > 70.);
    if(abs_stretch_ratio > 70. && m_last_stretch > 70.)
    {
      [[unlikely]];
      for(std::size_t i = 0; i < chan; i++)
      {
        ossia::snd::do_zero(
            ap.channel(i), samples_offset, samples_offset + samples_to_write);
      }
    }
    else
    {
      [[likely]];
      for(std::size_t i = 0; i < chan; i++)
      {
        ossia::snd::do_fade(
            start_discontinuous, end_discontinuous, ap.channel(i), samples_offset,
            samples_offset + samples_to_write);
      }
    }

    ossia::snd::perform_upmix(this->upmix, chan, ap);
    ossia::snd::perform_start_offset(this->start, ap);

    info->m_prev_date
        = info->repeats() ? ossia::time_value{ossia::time_value::infinite_min} : t.date;
    m_last_stretch = abs_stretch_ratio;
  }

  sound_processing_info* info{};
  ossia::audio_port* audio_out{};

  std::unique_ptr<material> m_sound;

  std::size_t start{};
  std::size_t upmix{};

  std::size_t m_dataSampleRate{};
  double m_last_stretch{1.0};
};
}
