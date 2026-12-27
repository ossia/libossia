#pragma once
#include <ossia/detail/config.hpp>

#include <ossia/audio/audio_parameter.hpp>
#include <ossia/dataflow/audio_stretch_mode.hpp>
#include <ossia/dataflow/graph_node.hpp>
#include <ossia/dataflow/nodes/media.hpp>
#include <ossia/dataflow/nodes/sound.hpp>
#include <ossia/dataflow/port.hpp>
#include <ossia/detail/libav.hpp>
#include <ossia/detail/pod_vector.hpp>

#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <type_traits>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
#include <libswresample/swresample.h>
}

namespace ossia::nodes
{
class libav_sound_state final
{
  friend class sound_libav;
  // History for stretchers re-reading behind what they consumed. Split larger
  // requests rather than reallocating the window on the audio thread.
  static constexpr int64_t chunk_size = 16384;
  static constexpr int64_t window_size = 32768 + 2 * chunk_size;

  libav_handle m_handle;
  ossia::pod_vector<float> m_tmp{};

  //! A window rather than a queue: the stretchers do not read strictly
  //! forwards. m_window_start is its first frame, in the handle's output rate.
  boost::circular_buffer<float> m_channel_q;
  int64_t m_window_start{};
  //! Frames before this one are not content, or not yet decoded right.
  int64_t m_discard_before{};

  //! The last seek: where it aimed, where the decoder landed, and how far
  //! before a frame the decoder must start for that frame to be right.
  int64_t m_seek_target{};
  int64_t m_landed_at{};
  int64_t m_preroll{};

  static constexpr int64_t no_end = std::numeric_limits<int64_t>::max();
  //! Where the stream ended, and the size that its file had then: both hold
  //! until it is opened again.
  int64_t m_end{no_end};
  int64_t m_file_end{no_end};
  //! A seek in [m_failed_at, m_failed_until) failed on an error: what follows
  //! can still be readable, and what is there can be later.
  int64_t m_failed_at{no_end};
  int64_t m_failed_until{no_end};

  //! The most frames that one decoded frame ever gave.
  int64_t m_largest_push{};

  //! The file was read further than m_file_end.
  bool m_grown{};
  bool m_positioned{};
  bool m_drained{};
  //! Drained because the file ended, and not on an error.
  bool m_at_eof{};
  //! The next decoded frame anchors the window.
  bool m_placing{};
  AVPacket* packet{};
  AVFrame* frame{};

  explicit libav_sound_state(libav_handle hdl)
      : m_handle{std::move(hdl)}
      , m_channel_q(std::size_t(window_size) * channels())
  {
    m_tmp.reserve(std::size_t(chunk_size) * channels());
    packet = av_packet_alloc();
    frame = av_frame_alloc();
  }

public:
  ~libav_sound_state()
  {
    av_frame_free(&frame);
    av_packet_free(&packet);
  }

private:
  std::size_t channels() const noexcept { return m_handle.channels(); }

  //! False at end of stream. `pts` is in the stream's time base, unset if the
  //! frame carried none.
  bool decode_one(std::optional<int64_t>& pts) noexcept
  {
    auto fmt_ctx = m_handle.format;
    auto codec_ctx = m_handle.codec;
    auto stream = m_handle.stream;
    const std::size_t channels = this->channels();
    if(!fmt_ctx || !codec_ctx || !stream || channels == 0)
      return false;

    for(;;)
    {
      // Drain first: a packet can hold several frames.
      int ret = avcodec_receive_frame(codec_ctx, frame);
      if(ret == 0)
      {
        const int in_samples = frame->nb_samples;
        if(frame->best_effort_timestamp != AV_NOPTS_VALUE)
          pts = frame->best_effort_timestamp;

        if(m_placing)
        {
          // seek_window() gives up on a first frame without a timestamp.
          if(!pts)
            return true;
          place_window(*pts);
        }

        const int capacity = m_handle.out_capacity_for(in_samples);
        m_tmp.resize(std::size_t(capacity) * channels, boost::container::default_init);
        float* out_ptr = m_tmp.data();
        const int out_samples = swr_convert(
            m_handle.resample, (uint8_t**)&out_ptr, capacity,
            (const uint8_t**)frame->extended_data, in_samples);

        if(out_samples > 0)
          push_window(out_ptr, out_samples);
        return true;
      }
      if(ret != AVERROR(EAGAIN))
        return false;

      if(m_drained)
        return false;

      av_packet_unref(packet);
      ret = av_read_frame(fmt_ctx, packet);
      while(ret >= 0 && packet->stream_index != stream->index)
      {
        av_packet_unref(packet);
        ret = av_read_frame(fmt_ctx, packet);
      }
      // Without a packet, a seek beyond the end is all that moved it
      if(ret >= 0 && fmt_ctx->pb && fmt_ctx->pb->pos > m_file_end)
        m_grown = true;

      if(ret < 0)
      {
        // Flush, or the tail of the file is lost.
        m_drained = true;
        const bool file_ended = fmt_ctx->pb && fmt_ctx->pb->eof_reached;
        const int64_t file_end = file_ended ? fmt_ctx->pb->pos : no_end;
        m_at_eof = ret == AVERROR_EOF || (fmt_ctx->pb && avio_feof(fmt_ctx->pb));
        // eof_reached is also set by an error
        if(fmt_ctx->pb && fmt_ctx->pb->error < 0)
          m_at_eof = false;
        if(m_at_eof)
          m_file_end = std::min(m_file_end, file_end);
        avcodec_send_packet(codec_ctx, nullptr);
      }
      else if(avcodec_send_packet(codec_ctx, packet) < 0)
      {
        return false;
      }
    }
  }

  //! Frame of the content at timestamp `pts`, in this node's output rate.
  int64_t frame_at(int64_t pts) const noexcept
  {
    return av_rescale_q(
        pts - m_handle.start_pts(), m_handle.stream->time_base,
        AVRational{1, int(m_handle.out_rate())});
  }

  //! Anchors the empty window on the first frame decoded after a seek. What
  //! the decoder gives before it has been fed `m_preroll` frames is warm-up
  //! and is dropped, as is anything before the content's first frame
  //! (priming, pre-skip). From the stream's start nothing needs warming up.
  void place_window(int64_t pts) noexcept
  {
    m_placing = false;
    m_landed_at = frame_at(pts);
    m_window_start = m_landed_at;
    m_discard_before
        = (m_seek_target <= 0) ? 0 : std::max<int64_t>(0, m_landed_at + m_preroll);
  }

  //! Drops the oldest frames to make room.
  void push_window(const float* data, int64_t frames) noexcept
  {
    const int64_t channels = int64_t(this->channels());
    const int64_t capacity = int64_t(m_channel_q.capacity()) / channels;
    const int64_t held = int64_t(m_channel_q.size()) / channels;
    m_largest_push = std::max(m_largest_push, frames);

    if(frames >= capacity)
    {
      // Larger than the whole window: keep its tail.
      const int64_t keep = capacity;
      m_channel_q.clear();
      m_window_start += held + (frames - keep);
      m_channel_q.insert(
          m_channel_q.end(), data + (frames - keep) * channels,
          data + frames * channels);
    }
    else
    {
      const int64_t overflow = std::max<int64_t>(0, held + frames - capacity);
      if(overflow > 0)
      {
        m_channel_q.erase_begin(std::size_t(overflow * channels));
        m_window_start += overflow;
      }
      m_channel_q.insert(m_channel_q.end(), data, data + frames * channels);
    }

    if(m_window_start < m_discard_before)
    {
      const int64_t now_held = int64_t(m_channel_q.size()) / channels;
      const int64_t drop = std::min(m_discard_before - m_window_start, now_held);
      m_channel_q.erase_begin(std::size_t(drop * channels));
      m_window_start += drop;
    }
  }

  void set_end(int64_t frame) noexcept
  {
    m_end = frame;
    if(m_end <= m_failed_at)
      m_failed_at = no_end;
  }

  //! Tried again a tenth of a second after `frame`.
  void set_failed(int64_t at, int64_t frame) noexcept
  {
    m_failed_at = at;
    m_failed_until = frame + m_handle.out_rate() / 10;
  }

  //! Whether a seek to `frame` is known to find nothing.
  bool past_end(int64_t frame) const noexcept
  {
    return frame >= m_end || (frame >= m_failed_at && frame < m_failed_until);
  }

  //! The first frame that is not to be read.
  int64_t readable_end() const noexcept { return m_grown ? m_end : no_end; }

  //! Positions the window at or before `frame`, the decoder warmed up by
  //! `frame`. False if it cannot be seeked.
  bool seek_window(int64_t frame) noexcept
  {
    m_positioned = false;
    m_placing = false;

    const int64_t orate = m_handle.out_rate();
    if(orate <= 0 || m_handle.rate() <= 0 || !m_handle.stream)
      return false;

    m_preroll
        = av_rescale_rnd(m_handle.seek_preroll(), orate, m_handle.rate(), AV_ROUND_UP);

    // Demuxers can land after the target: MP4 by up to a frame (it searches
    // its index without the edit list's shift), those that seek by estimate
    // (MP3 without a seek table) by more. Then further back.
    const int64_t margins[]
        = {m_preroll, 3 * m_preroll, m_preroll + orate, m_preroll + 8 * orate};
    for(const int64_t margin : margins)
    {
      m_channel_q.clear();
      m_window_start = 0;
      m_discard_before = 0;
      m_drained = false;
      m_at_eof = false;
      m_seek_target = frame - margin;

      // At or before: ensure_window() can only walk forward. The target can be
      // before 0, to reach the stream's own first packets (AAC priming) that
      // the decoder needs to warm up for the content's first frame.
      constexpr auto flicks_tb = AVRational{1, ossia::flicks_per_second<int64_t>};
      const int64_t flicks
          = av_rescale_q(m_seek_target, AVRational{1, int(orate)}, flicks_tb)
            + av_rescale_q(m_handle.start_pts(), m_handle.stream->time_base, flicks_tb);
      // Or an error met before fails the reads of this seek too
      if(auto pb = m_handle.format->pb; pb && pb->error < 0)
      {
        pb->error = 0;
        pb->eof_reached = 0;
      }
      bool landed = ossia::seek_to_flick(
          m_handle.format, m_handle.codec, m_handle.stream, flicks,
          AVSEEK_FLAG_BACKWARD);
      if(landed)
      {
        m_handle.flush_resampler();

        // The timestamp only lines up with the first output sample right after
        // a flush; from here the position is counted.
        m_placing = true;
        std::optional<int64_t> pts;
        landed = decode_one(pts) && !m_placing;
        m_placing = false;
      }

      if(!landed)
      {
        // FLAC finds nothing in its last blocks: walk to them from before.
        if(margin < m_preroll + orate)
          continue;
        if(m_at_eof)
          set_end(std::min(m_end, frame));
        else
          set_failed(frame, frame);
        return false;
      }

      if(m_landed_at <= std::max<int64_t>(m_seek_target, 0))
      {
        m_positioned = true;
        return true;
      }
    }

    // Still after the target: better the decoder's warm-up than seeking again
    // on every read.
    m_discard_before = m_landed_at;
    m_positioned = true;
    return true;
  }

  //! Makes [frame, frame + count) readable, seeking only when out of reach.
  void ensure_window(int64_t frame, int64_t count) noexcept
  {
    const int64_t channels = int64_t(this->channels());
    if(channels == 0 || count <= 0)
      return;

    const int64_t held = int64_t(m_channel_q.size()) / channels;
    const bool in_reach = m_positioned && frame >= m_window_start
                          && frame >= m_discard_before
                          && frame <= m_window_start + held + count;
    if(!in_reach && (past_end(frame) || !seek_window(frame)))
      return;
    if(frame >= readable_end())
      return;

    const auto window_end
        = [&] { return m_window_start + int64_t(m_channel_q.size()) / channels; };

    // Or a stream whose timestamps jump back decodes the rest of the file here.
    const int64_t limit = int64_t(m_channel_q.capacity()) / channels;
    int64_t decoded = 0;
    while(window_end() < std::min(frame + count, readable_end()))
    {
      std::optional<int64_t> pts;
      if(!decode_one(pts))
      {
        if(m_at_eof)
          set_end(std::min(window_end(), readable_end()));
        else if(!in_reach && window_end() <= frame)
          set_failed(window_end(), frame);
        break;
      }
      if(++decoded > limit)
        break;
    }
    // Seeks can land on estimated positions: there was more after all.
    if(window_end() > m_end && !m_grown)
      m_end = no_end;
    if(window_end() > m_failed_at)
      m_failed_at = no_end;
  }

  //! Makes the frames of a loop up to `last` readable from its first one: every
  //! pass then reads the same samples, without a seek at the wrap. Does nothing
  //! if the loop does not fit in the window.
  void ensure_loop(int64_t offset, int64_t loop, int64_t last) noexcept
  {
    if(loop + m_largest_push > window_size)
      return;
    const int64_t first = std::max<int64_t>(offset, 0);
    ensure_window(first, offset + last - first);
  }

  //! Copies [frame, frame + count) out of the window, zeroing what it misses.
  template <typename T>
  void read_window(int64_t frame, int64_t count, T** out) const noexcept
  {
    const int64_t channels = int64_t(this->channels());
    if(channels == 0)
      return;
    int64_t held = int64_t(m_channel_q.size()) / channels;
    if(m_grown && m_end != no_end)
      held = std::min(held, m_end - m_window_start);
    const int64_t offset = frame - m_window_start;

    for(int64_t k = 0; k < count; k++)
    {
      const int64_t i = offset + k;
      if(i >= 0 && i < held)
      {
        auto it = m_channel_q.begin() + std::size_t(i * channels);
        for(int64_t chan = 0; chan < channels; chan++)
          out[chan][k] = T(*it++);
      }
      else
      {
        for(int64_t chan = 0; chan < channels; chan++)
          out[chan][k] = T(0);
      }
    }
  }
};

class sound_libav final : public ossia::sound_node
{
public:
  using prepared_sound = libav_sound_state;

  sound_libav() { m_outlets.push_back(&audio_out); }

  std::string label() const noexcept override { return "sound_libav"; }

  void set_start(std::size_t v) { start = v; }

  void set_upmix(std::size_t v) { upmix = v; }

  //! Open and allocate off audio. A failed open returns no state.
  static std::unique_ptr<prepared_sound>
  prepare_sound(std::string path, int stream, int sampleRate)
  {
    libav_handle hdl;
    hdl.open(path, stream, sampleRate);
    return prepare_sound(std::move(hdl));
  }

  //! Return the entire old decoder to the caller for off-thread retirement.
  void swap_sound(std::unique_ptr<prepared_sound>& state) noexcept
  {
    m_sound.swap(state);
  }

  void set_sound(libav_handle hdl) { m_sound = prepare_sound(std::move(hdl)); }

  void transport(time_value flicks) override { transport_scaled(flicks, 0.); }

  void transport(time_value flicks, const ossia::tick_transport_info& tinfo) override
  {
    transport_scaled(flicks, tinfo.current_tempo);
  }

  //! Only moves the stretcher's position; fetch_audio() does the seeking.
  void transport_scaled(time_value flicks, double timeline_tempo)
  {
    if(!m_sound)
      return;
    m_resampler.transport(
        file_sample_for_model_time(flicks, timeline_tempo, m_sound->m_handle.out_rate()));
  }

  [[nodiscard]] stretcher_content start_content() const noexcept
  {
    return sound_processing_info::start_content(int64_t(duration()));
  }

  //! See sound_processing_info::prepare_start()
  void prepare_start(
      double timeline_tempo, ossia::exec_state_facade e, time_value from = {})
  {
    // swr already outputs at the graph's rate.
    if(m_sound && this->channels())
      sound_processing_info::prepare_start(*this, timeline_tempo, e, e.sampleRate(), from);
  }

  //! Copies file frames [frame, frame + count) into out; before the file's
  //! first frame (a negative start offset) is silence.
  template <typename T>
  void fetch_file_range(int64_t frame, int64_t count, T** out) noexcept
  {
    const int64_t channels = int64_t(this->channels());
    if(channels == 0 || count <= 0)
      return;
    T** dst = (T**)alloca(sizeof(T*) * channels);
    for(int64_t chan = 0; chan < channels; chan++)
      dst[chan] = out[chan];
    if(frame < 0)
    {
      const int64_t silent = std::min(-frame, count);
      for(int64_t chan = 0; chan < channels; chan++)
      {
        std::fill_n(dst[chan], silent, T(0));
        dst[chan] += silent;
      }
      frame += silent;
      count -= silent;
    }
    while(count > 0)
    {
      const auto n = std::min(count, prepared_sound::chunk_size);
      m_sound->ensure_window(frame, n);
      m_sound->read_window(frame, n, dst);
      frame += n;
      count -= n;
      for(int64_t chan = 0; chan < channels; chan++)
        dst[chan] += n;
    }
  }

  template <typename T>
  void
  fetch_audio(int64_t start, int64_t samples_to_write, T** audio_array_base) noexcept
  {
    const int64_t channels = int64_t(this->channels());
    if(channels == 0 || samples_to_write <= 0)
      return;

    if(m_loops && m_loop_duration_samples > 0)
    {
      // Wrap the position first, then add the start offset: the same order as
      // the other sound nodes (sound_utils.hpp, sound_mmap.hpp).
      const int64_t loop = m_loop_duration_samples;
      T** dst = (T**)alloca(sizeof(T*) * channels);
      int64_t k = 0;
      while(k < samples_to_write)
      {
        const int64_t wrapped = (((start + k) % loop) + loop) % loop;
        const int64_t chunk = std::min(samples_to_write - k, loop - wrapped);
        for(int64_t chan = 0; chan < channels; chan++)
          dst[chan] = audio_array_base[chan] + k;
        m_sound->ensure_loop(m_start_offset_samples, loop, wrapped + chunk);
        fetch_file_range(m_start_offset_samples + wrapped, chunk, dst);
        k += chunk;
      }
    }
    else
    {
      fetch_file_range(start + m_start_offset_samples, samples_to_write, audio_array_base);
    }
  }

  template <typename T>
  void fetch_audio_backward(
      int64_t start, int64_t samples_to_write, T** audio_array_base) noexcept
  {
    const int64_t channels = int64_t(this->channels());
    if(channels == 0 || samples_to_write <= 0)
      return;

    // `start` is the newest sample; fetch_file_range() zeroes what precedes the
    // file.
    const int64_t loop = m_loops ? m_loop_duration_samples : 0;
    T** dst = (T**)alloca(sizeof(T*) * channels);
    int64_t k = 0;
    while(k < samples_to_write)
    {
      int64_t newest = start - k;
      int64_t chunk = samples_to_write - k;
      if(loop > 0)
      {
        newest = ((newest % loop) + loop) % loop;
        chunk = std::min(chunk, newest + 1);
        m_sound->ensure_loop(m_start_offset_samples, loop, newest + 1);
      }
      for(int64_t chan = 0; chan < channels; chan++)
        dst[chan] = audio_array_base[chan] + k;
      fetch_file_range(m_start_offset_samples + newest - chunk + 1, chunk, dst);
      for(int64_t chan = 0; chan < channels; chan++)
        std::reverse(dst[chan], dst[chan] + chunk);
      k += chunk;
    }
  }

  void run(const ossia::token_request& t, ossia::exec_state_facade e) noexcept override
  {
    read_file_inlet();
    if(!m_sound)
      return;

    const auto channels = m_sound->m_handle.channels();
    const auto len = int64_t(this->duration());

    ossia::audio_port& ap = *audio_out;
    ossia::snd::undo_start_offset(start, std::max((std::size_t)upmix, (std::size_t)channels), ap);
    ap.set_channels(std::max((std::size_t)upmix, (std::size_t)channels));

    if(t.discontinuity)
    {
      if(!take_up(t, e, int(m_sound->m_handle.out_rate())))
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

    for(int chan = 0; chan < channels; chan++)
    {
      ap.channel(chan).resize(e.bufferSize());
    }

    const double stretch_ratio = update_stretch(t, e);
    const double abs_stretch_ratio = std::abs(stretch_ratio);

    // swr already outputs at the graph's rate.
    stretch(
        *this, t, e, stretch_ratio, 1., channels, len, samples, samples_offset, ap);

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
      for(int chan = 0; chan < channels; chan++)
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
    return m_sound ? m_sound->m_handle.channels() : 0;
  }
  //! In this node's output rate, not the file's.
  [[nodiscard]] std::size_t duration() const
  {
    if(!m_sound)
      return 0;
    const int64_t frames = m_sound->m_handle.totalPCMFrameCount();
    const int64_t in_rate = m_sound->m_handle.rate();
    const int64_t out_rate = m_sound->m_handle.out_rate();
    if(in_rate <= 0 || out_rate <= 0 || in_rate == out_rate)
      return std::size_t(frames);
    return std::size_t(av_rescale_rnd(frames, out_rate, in_rate, AV_ROUND_DOWN));
  }

private:
  static std::unique_ptr<prepared_sound> prepare_sound(libav_handle hdl)
  {
    if(!hdl || hdl.channels() <= 0)
      return {};
    std::unique_ptr<prepared_sound> state{new prepared_sound{std::move(hdl)}};
    if(!state->packet || !state->frame)
      return {};
    return state;
  }

  std::unique_ptr<prepared_sound> m_sound;
  ossia::audio_outlet audio_out;

  std::size_t start{};
  std::size_t upmix{};
};

}
