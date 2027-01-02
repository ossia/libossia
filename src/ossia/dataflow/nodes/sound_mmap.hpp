#pragma once
#include <ossia/audio/audio_parameter.hpp>
#include <ossia/audio/drwav_handle.hpp>
#include <ossia/dataflow/audio_stretch_mode.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/nodes/media.hpp>
#include <ossia/dataflow/nodes/sound.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/detail/pod_vector.hpp>

#include <algorithm>
#include <type_traits>

namespace ossia::nodes
{

class sound_mmap : public ossia::sound_node
{
public:
  sound_mmap() { m_outlets.push_back(&audio_out); }

  ~sound_mmap() = default;

  std::string label() const noexcept override { return "sound_mmap"; }

  void set_start(std::size_t v) { start = v; }

  void set_upmix(std::size_t v) { upmix = v; }

  void set_sound(drwav_handle hdl) { swap_sound(hdl); }

  //! Leave the old cursor with the caller for off-thread retirement.
  void swap_sound(drwav_handle& hdl) noexcept
  {
    using namespace snd;
    std::swap(m_handle, hdl);
    m_converter = nullptr;
    if(m_handle)
    {
      switch(m_handle.translatedFormatTag())
      {
        case DR_WAVE_FORMAT_PCM: {
          switch(m_handle.bitsPerSample())
          {
            case 8:
              m_converter = read_u8;
              break;
            case 16:
              m_converter = read_s16;
              break;
            case 24:
              m_converter = read_s24;
              break;
            case 32:
              m_converter = read_s32;
              break;
          }
          break;
        }
        case DR_WAVE_FORMAT_IEEE_FLOAT: {
          switch(m_handle.bitsPerSample())
          {
            case 32:
              m_converter = read_f32;
              break;
            case 64:
              m_converter = read_f64;
              break;
          }
          break;
        }
        default:
          m_converter = nullptr;
          break;
      }
    }
  }

  void transport(time_value date) override
  {
    // No transport info: the live tempo is unknown, but the stretching seek
    // only needs the file's own tempo (see file_sample_for_model_time).
    if(m_handle)
      m_resampler.transport(
          file_sample_for_model_time(date, 0., m_handle.sampleRate()));
  }

  void transport(time_value date, const ossia::tick_transport_info& tinfo) override
  {
    if(m_handle)
      m_resampler.transport(file_sample_for_model_time(
          date, tinfo.current_tempo, m_handle.sampleRate()));
  }

  //! At no cost: a stretcher may read further than it plays.
  static constexpr bool reads_anywhere = true;
  [[nodiscard]] stretcher_content start_content() const noexcept
  {
    return sound_processing_info::start_content(int64_t(duration()));
  }

  //! See sound_processing_info::prepare_start()
  void prepare_start(
      double timeline_tempo, ossia::exec_state_facade e, time_value from = {})
  {
    if(m_handle && m_converter)
      sound_processing_info::prepare_start(
          *this, timeline_tempo, e, int(m_handle.sampleRate()), from);
  }

  void fetch_audio(
      int64_t start, int64_t samples_to_write, double** audio_array_base) noexcept
  {
    const int channels = this->channels();
    const int64_t file_duration = this->duration();

    m_resampleBuffer.resize(channels);
    for(auto& buf : m_resampleBuffer)
      buf.resize(samples_to_write);

    float** audio_array = (float**)alloca(sizeof(float*) * channels);
    for(int i = 0; i < channels; i++)
    {
      m_resampleBuffer[i].resize(samples_to_write);
      audio_array[i] = m_resampleBuffer[i].data();
    }

    ossia::mutable_audio_span<float> source(channels);

    double* frame_data{};
    if(samples_to_write * channels > 10000)
    {
      m_safetyBuffer.resize(samples_to_write * channels);
      frame_data = m_safetyBuffer.data();
      // TODO detect if we happen to be in this case often, and if so, garbage
      // collect at some point
    }
    else
    {
      frame_data = (double*)alloca(sizeof(double) * samples_to_write * channels);
    }

    if(m_loops && m_loop_duration_samples > 0)
    {
      for(int k = 0; k < samples_to_write; k++)
      {
        // TODO add a special case if [0; samples_to_write] don't loop around
        // Floor-modulo; a position before the file's first frame (a negative
        // start offset, in each pass) is silence.
        const int64_t raw_pos = start + k;
        const int64_t wrapped_pos
            = ((raw_pos % this->m_loop_duration_samples) + this->m_loop_duration_samples)
              % this->m_loop_duration_samples;
        int64_t pos = this->m_start_offset_samples + wrapped_pos;
        if(pos < 0 || pos >= file_duration)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const bool ok = this->m_handle.seek_to_pcm_frame(pos);
        if(!ok)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const int max = 1;
        const auto count = this->m_handle.read_pcm_frames(max, frame_data);
        if(count >= 0)
        {
          for(int i = 0; i < channels; i++)
            source[i] = std::span(audio_array[i] + k, count);
          m_converter(source, frame_data, count);
        }
        else
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
        }
      }
    }
    else
    {
      for(int i = 0; i < channels; i++)
      {
        source[i] = std::span(audio_array[i], samples_to_write);
      }

      // A negative read position (a negative start offset) is silence up to
      // the file's first frame.
      const int64_t read_start = start + m_start_offset_samples;
      const int64_t silent
          = std::clamp<int64_t>(-read_start, 0, samples_to_write);
      for(int i = 0; i < channels; i++)
        for(int k = 0; k < silent; k++)
          audio_array[i][k] = 0;

      bool ok = silent < samples_to_write && read_start + silent < file_duration;
      if(ok)
        ok = this->m_handle.seek_to_pcm_frame(read_start + silent);

      if(ok)
      {
        for(int i = 0; i < channels; i++)
          source[i] = std::span(audio_array[i] + silent, samples_to_write - silent);
        const auto count
            = this->m_handle.read_pcm_frames(samples_to_write - silent, frame_data);
        m_converter(source, frame_data, count);
        for(int i = 0; i < channels; i++)
          for(int64_t k = silent + count; k < samples_to_write; k++)
            audio_array[i][k] = 0;
      }
      else
      {
        for(int i = 0; i < channels; i++)
          for(int64_t k = silent; k < samples_to_write; k++)
            audio_array[i][k] = 0;
        if(silent == 0)
          return;
      }
    }

    for(int i = 0; i < channels; i++)
      std::copy_n(audio_array[i], samples_to_write, audio_array_base[i]);
  }

  void fetch_audio(int64_t start, int64_t samples_to_write, float** audio_array) noexcept
  {
    const int channels = this->channels();
    const int64_t file_duration = this->duration();

    ossia::mutable_audio_span<float> source(channels);

    double* frame_data{};
    if(samples_to_write * channels > 10000)
    {
      m_safetyBuffer.resize(samples_to_write * channels);
      frame_data = m_safetyBuffer.data();
      // TODO detect if we happen to be in this case often, and if so, garbage
      // collect at some point
    }
    else
    {
      frame_data = (double*)alloca(sizeof(double) * samples_to_write * channels);
    }

    if(m_loops && m_loop_duration_samples > 0)
    {
      for(int k = 0; k < samples_to_write; k++)
      {
        // TODO add a special case if [0; samples_to_write] don't loop around
        // Floor-modulo; a position before the file's first frame (a negative
        // start offset, in each pass) is silence.
        const int64_t raw_pos = start + k;
        const int64_t wrapped_pos
            = ((raw_pos % this->m_loop_duration_samples) + this->m_loop_duration_samples)
              % this->m_loop_duration_samples;
        int64_t pos = this->m_start_offset_samples + wrapped_pos;
        if(pos < 0 || pos >= file_duration)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const bool ok = this->m_handle.seek_to_pcm_frame(pos);
        if(!ok)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const int max = 1;
        const auto count = this->m_handle.read_pcm_frames(max, frame_data);
        if(count >= 0)
        {
          for(int i = 0; i < channels; i++)
            source[i] = std::span(audio_array[i] + k, count);
          m_converter(source, frame_data, count);
        }
        else
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
        }
      }
    }
    else
    {
      for(int i = 0; i < channels; i++)
      {
        source[i] = std::span(audio_array[i], samples_to_write);
      }

      // A negative read position (a negative start offset) is silence up to
      // the file's first frame.
      const int64_t read_start = start + m_start_offset_samples;
      const int64_t silent
          = std::clamp<int64_t>(-read_start, 0, samples_to_write);
      for(int i = 0; i < channels; i++)
        for(int64_t k = 0; k < silent; k++)
          audio_array[i][k] = 0;
      if(silent == samples_to_write)
        return;

      const bool ok = this->m_handle.seek_to_pcm_frame(read_start + silent);
      if(!ok)
      {
        for(int i = 0; i < channels; i++)
          for(int64_t k = silent; k < samples_to_write; k++)
            audio_array[i][k] = 0;
        return;
      }

      for(int i = 0; i < channels; i++)
        source[i] = std::span(audio_array[i] + silent, samples_to_write - silent);
      const auto count
          = this->m_handle.read_pcm_frames(samples_to_write - silent, frame_data);
      m_converter(source, frame_data, count);
      for(int i = 0; i < channels; i++)
        for(int64_t k = silent + count; k < samples_to_write; k++)
          audio_array[i][k] = 0;
    }
  }

  // Backward audio fetching - reads samples going backwards from 'start'
  void fetch_audio_backward(
      int64_t start, int64_t samples_to_write, double** audio_array_base) noexcept
  {
    const int channels = this->channels();
    const int64_t file_duration = this->duration();

    m_resampleBuffer.resize(channels);
    for(auto& buf : m_resampleBuffer)
      buf.resize(samples_to_write);

    float** audio_array = (float**)alloca(sizeof(float*) * channels);
    for(int i = 0; i < channels; i++)
    {
      m_resampleBuffer[i].resize(samples_to_write);
      audio_array[i] = m_resampleBuffer[i].data();
    }

    ossia::mutable_audio_span<float> source(channels);

    double* frame_data{};
    if(samples_to_write * channels > 10000)
    {
      m_safetyBuffer.resize(samples_to_write * channels);
      frame_data = m_safetyBuffer.data();
    }
    else
    {
      frame_data = (double*)alloca(sizeof(double) * samples_to_write * channels);
    }

    if(m_loops && m_loop_duration_samples > 0)
    {
      // Looping backward: when we hit 0, wrap to loop_duration
      for(int k = 0; k < samples_to_write; k++)
      {
        int64_t raw_pos = start - k;
        int64_t wrapped_pos
            = ((raw_pos % m_loop_duration_samples) + m_loop_duration_samples)
              % m_loop_duration_samples;
        int64_t pos = m_start_offset_samples + wrapped_pos;

        if(pos < 0 || pos >= file_duration)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const bool ok = this->m_handle.seek_to_pcm_frame(pos);
        if(!ok)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const auto count = this->m_handle.read_pcm_frames(1, frame_data);
        if(count >= 0)
        {
          for(int i = 0; i < channels; i++)
            source[i] = std::span(audio_array[i] + k, count);
          m_converter(source, frame_data, count);
        }
        else
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
        }
      }
    }
    else
    {
      // Non-looping backward: read sample by sample going backwards
      for(int k = 0; k < samples_to_write; k++)
      {
        int64_t pos = m_start_offset_samples + start - k;

        if(pos < 0 || pos >= file_duration)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const bool ok = this->m_handle.seek_to_pcm_frame(pos);
        if(!ok)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const auto count = this->m_handle.read_pcm_frames(1, frame_data);
        if(count >= 0)
        {
          for(int i = 0; i < channels; i++)
            source[i] = std::span(audio_array[i] + k, count);
          m_converter(source, frame_data, count);
        }
        else
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
        }
      }
    }

    for(int i = 0; i < channels; i++)
      std::copy_n(audio_array[i], samples_to_write, audio_array_base[i]);
  }

  void
  fetch_audio_backward(int64_t start, int64_t samples_to_write, float** audio_array) noexcept
  {
    const int channels = this->channels();
    const int64_t file_duration = this->duration();

    ossia::mutable_audio_span<float> source(channels);

    double* frame_data{};
    if(samples_to_write * channels > 10000)
    {
      m_safetyBuffer.resize(samples_to_write * channels);
      frame_data = m_safetyBuffer.data();
    }
    else
    {
      frame_data = (double*)alloca(sizeof(double) * samples_to_write * channels);
    }

    if(m_loops && m_loop_duration_samples > 0)
    {
      // Looping backward
      for(int k = 0; k < samples_to_write; k++)
      {
        int64_t raw_pos = start - k;
        int64_t wrapped_pos
            = ((raw_pos % m_loop_duration_samples) + m_loop_duration_samples)
              % m_loop_duration_samples;
        int64_t pos = m_start_offset_samples + wrapped_pos;

        if(pos < 0 || pos >= file_duration)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const bool ok = this->m_handle.seek_to_pcm_frame(pos);
        if(!ok)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const auto count = this->m_handle.read_pcm_frames(1, frame_data);
        if(count >= 0)
        {
          for(int i = 0; i < channels; i++)
            source[i] = std::span(audio_array[i] + k, count);
          m_converter(source, frame_data, count);
        }
        else
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
        }
      }
    }
    else
    {
      // Non-looping backward
      for(int k = 0; k < samples_to_write; k++)
      {
        int64_t pos = m_start_offset_samples + start - k;

        if(pos < 0 || pos >= file_duration)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const bool ok = this->m_handle.seek_to_pcm_frame(pos);
        if(!ok)
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
          continue;
        }

        const auto count = this->m_handle.read_pcm_frames(1, frame_data);
        if(count >= 0)
        {
          for(int i = 0; i < channels; i++)
            source[i] = std::span(audio_array[i] + k, count);
          m_converter(source, frame_data, count);
        }
        else
        {
          for(int i = 0; i < channels; i++)
            audio_array[i][k] = 0;
        }
      }
    }
  }

  void run(const ossia::token_request& t, ossia::exec_state_facade e) noexcept override
  {
    read_file_inlet();
    if(!m_handle || !m_converter)
      return;

    const auto channels = m_handle.channels();
    const auto len = m_handle.totalPCMFrameCount();

    ossia::audio_port& ap = *audio_out;
    ossia::snd::undo_start_offset(start, std::max((std::size_t)upmix, (std::size_t)channels), ap);
    ap.set_channels(std::max((std::size_t)upmix, (std::size_t)channels));

    if(t.discontinuity)
    {
      if(!take_up(t, e, int(m_handle.sampleRate())))
      {
        ossia::tick_transport_info at{};
        at.current_tempo = t.tempo;
        transport(t.prev_date, at);
        m_repeats = false;
      }
      m_prev_date = t.prev_date;
    }

    const auto samples = snd::sample_info(e.bufferSize(), e.modelToSamples(), t);
    const auto samples_to_write = samples.samples_to_write;
    if(samples_to_write <= 0)
      return;

    assert(samples_to_write > 0);

    const auto samples_offset = t.physical_start(e.modelToSamples());

    if(repeats())
    {
      // The dates go back at each pass.
    }
    else if(t.forward())
    {
      if(t.prev_date < m_prev_date)
      {
        // First run after add_time_process() left the stretcher already
        // primed; calling transport() again would reset it.
        if(m_prev_date == ossia::time_value{ossia::time_value::infinite_min})
          m_prev_date = t.prev_date;
        else
          transport(t.prev_date);
      }
    }
    else
    {
      if(t.prev_date > m_prev_date)
      {
        if(m_prev_date == ossia::time_value{ossia::time_value::infinite_min})
          m_prev_date = t.prev_date;
        else
          transport(t.prev_date);
      }
    }

    for(std::size_t chan = 0; chan < channels; chan++)
    {
      ap.channel(chan).resize(e.bufferSize());
    }

    const double rate_ratio = snd::rate_ratio(m_handle.sampleRate(), e.sampleRate());
    const double stretch_ratio = update_stretch(t, e, rate_ratio);
    const double abs_stretch_ratio = std::abs(stretch_ratio);


    stretch(
        *this, t, e, stretch_ratio, rate_ratio, channels, len, samples, samples_offset,
        ap);

    // Starting at the beginning of the sound needs no fade: its first sample is
    // where the sound starts, and a fade over the buffer would eat the attack.
    const bool start_discontinuous
        = (t.start_discontinuous && t.prev_date.impl != 0) || (m_last_stretch > 70.);
    const bool end_discontinuous = t.end_discontinuous || (abs_stretch_ratio > 70.);
    if(abs_stretch_ratio > 70. && m_last_stretch > 70.)
    {
      [[unlikely]];
      for(std::size_t i = 0; i < channels; i++)
      {
        ossia::snd::do_zero(
            ap.channel(i), samples_offset, samples_offset + samples_to_write);
      }
    }
    else
    {
      [[likely]];
      for(std::size_t chan = 0; chan < channels; chan++)
      {
        // fade
        snd::do_fade(
            start_discontinuous, end_discontinuous, ap.channel(chan), samples_offset,
            samples_offset + samples_to_write);
      }
    }

    ossia::snd::perform_upmix(this->upmix, channels, ap);
    ossia::snd::perform_start_offset(this->start, ap);

    m_prev_date
        = repeats() ? ossia::time_value{ossia::time_value::infinite_min} : t.date;
    m_last_stretch = abs_stretch_ratio;
  }

  [[nodiscard]] std::size_t channels() const
  {
    return m_handle ? m_handle.channels() : 0;
  }
  [[nodiscard]] std::size_t duration() const
  {
    return m_handle ? m_handle.totalPCMFrameCount() : 0;
  }

private:
  drwav_handle m_handle{};

  ossia::audio_outlet audio_out;

  std::size_t start{};
  std::size_t upmix{};

  using read_fn_t
      = void (*)(ossia::mutable_audio_span<float>& ap, void* data, int64_t samples);
  read_fn_t m_converter{};
  std::vector<double> m_safetyBuffer;
  std::vector<std::vector<float>> m_resampleBuffer;
};

}
