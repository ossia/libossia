#pragma once
#include <ossia/detail/config.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#if defined(OSSIA_ENABLE_RUBBERBAND)
#if __has_include(<RubberBandStretcher.h>)
#include <RubberBandStretcher.h>
#elif __has_include(<rubberband/RubberBandStretcher.h>)
#include <rubberband/RubberBandStretcher.h>
#endif
#endif

namespace ossia
{
//! What a sound node reads: two starts at the same sample of it are the same.
struct stretcher_content
{
  int64_t frames{};
  int64_t offset{};
  //! 0 when it does not loop
  int64_t loop{};
  //! See sound_repeat
  int64_t repeat_begin{};
  double repeat_frames{};
};

//! All that what a stretcher holds when it starts depends on.
struct stretcher_start
{
  int64_t sample{};
  double ratio{1.};
  stretcher_content content;
  bool forward{true};

  //! Of a tempo this close, the start is the same but for a few samples of
  //! alignment: the stretcher then follows the tempo as it does while it plays.
  static constexpr double close = 0.02;

  //! \param read how many frames `other` read from the sample it starts at
  [[nodiscard]] bool
  starts_as(const stretcher_start& other, int64_t read) const noexcept
  {
    // A file still being loaded is the same as far as it was read.
    const auto has_all = [&](const stretcher_content& c) {
      return c.frames >= std::max<int64_t>(c.offset, 0) + std::abs(sample) + read;
    };
    return sample == other.sample && forward == other.forward
           && content.offset == other.content.offset && content.loop == other.content.loop
           && content.repeat_begin == other.content.repeat_begin
           && content.repeat_frames == other.content.repeat_frames
           && std::abs(ratio - other.ratio) <= close * other.ratio
           && (content.frames == other.content.frames
               || (has_all(content) && has_all(other.content)));
  }
};

/**
 * A second stretcher, for a sound that is started again while it plays.
 *
 * Starting a stretcher costs too much for a tick once there are many: it is
 * reset, fed and drained until what it gives is aligned. Here this is done in
 * another thread, on the samples that the last start read, and the audio thread
 * only swaps the two. The one that played goes back to be prepared.
 *
 * All the members but `state` belong to one side at a time: to the other thread
 * from request() until it has prepared the stretcher, to the audio thread
 * otherwise. Nothing is allocated nor waited for on the audio thread. When the
 * spare one is not ready, the caller resets its own, which counts as missed.
 */
class stretcher_spare : public std::enable_shared_from_this<stretcher_spare>
{
public:
  //! Has run() called by a thread that is not real-time, soon. Called by the
  //! audio thread; false when it cannot be now, and it is asked for again.
  using post_fn = bool (*)(const std::shared_ptr<stretcher_spare>&) noexcept;

  enum state_t : uint8_t
  {
    empty,     //!< The audio thread's, with no stretcher ready
    requested, //!< The other thread's
    ready      //!< The audio thread's, with one ready for `start`
  };

#if defined(OSSIA_ENABLE_RUBBERBAND)
  static constexpr int64_t initial_frames = 8192;
  static constexpr int64_t ahead_frames = 2048;
  //! Ticks at a tempo before the spare stretcher is prepared again for it
  static constexpr int settled = 32;

  //! The other thread
  void run()
  {
    if(recorded > capacity)
    {
      // The next start will find the room it lacked.
      reserve_start(recorded + recorded / 2);
      recorded = 0;
      state.store(empty, std::memory_order_release);
      return;
    }
    state_t res = empty;
    try
    {
      if(prepare(*this))
        res = ready;
    }
    catch(...)
    {
    }
    state.store(res, std::memory_order_release);
  }

  void reserve_start(int64_t frames)
  {
    capacity = frames;
    samples.assign(capacity * channels, 0.f);
  }

  /// The audio thread ///

  bool take(
      const stretcher_start& at, std::unique_ptr<RubberBand::RubberBandStretcher>& s,
      int64_t& next_sample) noexcept
  {
    if(state.load(std::memory_order_acquire) != ready || !at.starts_as(start, recorded))
      return false;
    std::swap(s, stretcher);
    next_sample = next_sample_to_read;
    start.ratio = at.ratio;
    request();
    return true;
  }

  //! What the next start reads is kept, for the ones after.
  bool begin_recording(const stretcher_start& at) noexcept
  {
    if(state.load(std::memory_order_acquire) == requested)
      return false;
    state.store(empty, std::memory_order_relaxed);
    start = at;
    recorded = 0;
    return true;
  }

  void request() noexcept
  {
    pending = false;
    state.store(requested, std::memory_order_release);
    if(!post(shared_from_this()))
    {
      state.store(empty, std::memory_order_relaxed);
      pending = true;
    }
  }

  //! Each tick that is not a start
  void follow(double ratio) noexcept
  {
    ticks = ratio == last_ratio ? std::min(ticks + 1, settled) : 0;
    last_ratio = ratio;
    if(ticks < settled || state.load(std::memory_order_acquire) == requested)
      return;
    if(recorded > 0 && (pending || start.ratio != ratio))
    {
      start.ratio = ratio;
      request();
    }
  }

  //! Keeps what goes through
  template <typename T>
  struct recorder
  {
    T& source;
    stretcher_spare& spare;
    void fetch_audio(int64_t from, int64_t count, float** out) noexcept
    {
      source.fetch_audio(from, count, out);
      spare.record(count, out);
    }
    void fetch_audio_backward(int64_t from, int64_t count, float** out) noexcept
    {
      source.fetch_audio_backward(from, count, out);
      spare.record(count, out);
    }
  };

  //! Gives it back, in the same order
  struct player
  {
    stretcher_spare& spare;
    int64_t read{};
    void fetch_audio(int64_t, int64_t count, float** out) noexcept
    {
      const int64_t n = std::clamp<int64_t>(spare.recorded - read, 0, count);
      for(std::size_t c = 0; c < spare.channels; c++)
      {
        const float* src = spare.samples.data() + c * spare.capacity + read;
        std::copy_n(src, n, out[c]);
        std::fill_n(out[c] + n, count - n, 0.f);
      }
      read += count;
    }
    void fetch_audio_backward(int64_t from, int64_t count, float** out) noexcept
    {
      fetch_audio(from, count, out);
    }
  };

  // Set before it is shared
  post_fn post{};
  bool (*prepare)(stretcher_spare&){};
  std::size_t channels{};
  std::size_t sample_rate{};
  double pitch_scale{1.};
  uint32_t options{};

  // Of the side `state` gives them to
  std::unique_ptr<RubberBand::RubberBandStretcher> stretcher;
  int64_t next_sample_to_read{};
  stretcher_start start;
  std::vector<float> samples;
  int64_t capacity{};
  int64_t recorded{};

  // Of the audio thread
  double last_ratio{};
  int ticks{};
  bool pending{};

  std::atomic<state_t> state{empty};

private:
  friend struct stretcher_spares;
  void record(int64_t count, float** in) noexcept
  {
    const int64_t n = std::clamp<int64_t>(capacity - recorded, 0, count);
    for(std::size_t c = 0; c < channels; c++)
      std::copy_n(in[c], n, samples.data() + c * capacity + recorded);
    recorded += count;
  }
#endif
};

struct stretcher_spares;
#if defined(OSSIA_ENABLE_RUBBERBAND)
/**
 * What a sound that is started again keeps: a spare stretcher, and another when
 * it starts from two places, as the content of a trimmed clip which loops does.
 *
 * All but the counters belong to the audio thread.
 */
struct stretcher_spares
{
  std::shared_ptr<stretcher_spare> first;
  std::shared_ptr<stretcher_spare> second;

  //! What the one which plays was made ready for, before it did
  stretcher_start current;
  int64_t current_read{};
  int64_t current_next_sample{};
  bool started{};
  bool dirty{};
  bool second_is_last{};

  //! How many starts found a spare one ready, and how many did not
  std::atomic<uint32_t> taken{};
  std::atomic<uint32_t> missed{};

  bool take(
      const stretcher_start& at, std::unique_ptr<RubberBand::RubberBandStretcher>& s,
      int64_t& next_sample) noexcept
  {
    const bool in_first = first->take(at, s, next_sample);
    const bool found = in_first || (second && second->take(at, s, next_sample));
    if(found)
      second_is_last = !in_first;
    auto& count = found ? taken : missed;
    count.store(count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    return found;
  }

  //! The one to prepare for a start that none is for: that of the same place at
  //! another tempo, or else the one which was not used last. Null when it is
  //! with the other thread.
  stretcher_spare* begin_recording(const stretcher_start& at) noexcept
  {
    const auto of_place = [&](const std::shared_ptr<stretcher_spare>& s) {
      return s && s->state.load(std::memory_order_acquire) != stretcher_spare::requested
             && s->start.sample == at.sample && s->start.forward == at.forward
             && s->recorded > 0;
    };
    const bool use_second
        = second && !of_place(first) && (of_place(second) || !second_is_last);
    auto& s = use_second ? *second : *first;
    if(!s.begin_recording(at))
      return nullptr;
    second_is_last = use_second;
    return &s;
  }

  void follow(double ratio) noexcept
  {
    first->follow(ratio);
    if(second)
      second->follow(ratio);
  }
};
#endif
}
