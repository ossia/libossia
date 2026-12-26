// The libav streaming sound node (what score streams large files and video
// soundtracks with) on compressed files: FLAC, MP3, AAC, Opus, Vorbis,
// encoded here with libav from a chirp, so that a stretch of signal names
// where in the file it comes from.
//
// Frame 0 of the node is frame 0 of the signal that was encoded: whatever the
// codec adds in front of it (encoder delay, priming, pre-skip) is not part of
// the content, and a read anywhere, after any seek, lands on the signal with
// no silence of its own.

#include "include_catch.hpp"

#include <ossia/dataflow/nodes/sound_libav.hpp>
#include <ossia/dataflow/nodes/sound_utils.hpp>
#include <ossia/detail/libav.hpp>
#include <ossia/detail/thread.hpp>

#include <algorithm>
#include <cmath>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/log.h>
#include <libavutil/mem.h>
}

namespace
{
constexpr double seconds = 3.;

struct Codec
{
  const char* encoder;
  const char* muxer;
  const char* extension;
  int rate;
  bool lossless;
};

const Codec codecs[] = {
    {"flac", "flac", "flac", 44100, true},
    {"libmp3lame", "mp3", "mp3", 44100, false},
    {"aac", "mp4", "m4a", 44100, false},
    {"libopus", "ogg", "opus", 48000, false},
    {"libvorbis", "ogg", "ogg", 44100, false},
};

//! A rising chirp: every stretch of it is unlike every other.
std::vector<float> chirp(int rate)
{
  const int n = int(seconds * rate);
  std::vector<float> s(n);
  const double f0 = 200., f1 = 3000., T = seconds;
  for(int i = 0; i < n; i++)
  {
    const double t = double(i) / rate;
    const double phase = 2. * M_PI * (f0 * t + (f1 - f0) * t * t / (2. * T));
    s[i] = float(0.5 * std::sin(phase));
  }
  return s;
}

void put_sample(AVFrame* f, AVSampleFormat fmt, int i, float v)
{
  switch(fmt)
  {
    case AV_SAMPLE_FMT_FLT:
    case AV_SAMPLE_FMT_FLTP:
      reinterpret_cast<float*>(f->data[0])[i] = v;
      break;
    case AV_SAMPLE_FMT_S16:
    case AV_SAMPLE_FMT_S16P:
      reinterpret_cast<int16_t*>(f->data[0])[i] = int16_t(std::lround(v * 32767.));
      break;
    case AV_SAMPLE_FMT_S32:
    case AV_SAMPLE_FMT_S32P:
      reinterpret_cast<int32_t*>(f->data[0])[i]
          = int32_t(std::llround(double(v) * 2147483647.));
      break;
    case AV_SAMPLE_FMT_DBL:
    case AV_SAMPLE_FMT_DBLP:
      reinterpret_cast<double*>(f->data[0])[i] = v;
      break;
    default:
      break;
  }
}

//! Encodes a mono signal; an empty string when it worked, else why not.
std::string
encode(const std::string& path, const Codec& codec, const std::vector<float>& sig)
{
  const AVCodec* enc = avcodec_find_encoder_by_name(codec.encoder);
  if(!enc)
    return std::string{"no encoder "} + codec.encoder;

  AVFormatContext* fmt{};
  if(avformat_alloc_output_context2(&fmt, nullptr, codec.muxer, path.c_str()) < 0
     || !fmt)
    return "no muxer";
  AVStream* st = avformat_new_stream(fmt, nullptr);
  AVCodecContext* c = avcodec_alloc_context3(enc);
  c->sample_rate = codec.rate;
  av_channel_layout_default(&c->ch_layout, 1);
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
  const void* cfg{};
  int nfmt{};
  avcodec_get_supported_config(c, enc, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, &cfg, &nfmt);
  const auto* fmts = static_cast<const AVSampleFormat*>(cfg);
  c->sample_fmt = (fmts && nfmt > 0) ? fmts[0] : AV_SAMPLE_FMT_FLTP;
#else
  c->sample_fmt = enc->sample_fmts ? enc->sample_fmts[0] : AV_SAMPLE_FMT_FLTP;
#endif
  if(!codec.lossless)
    c->bit_rate = 160000;
  c->time_base = AVRational{1, codec.rate};
  c->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
  if(fmt->oformat->flags & AVFMT_GLOBALHEADER)
    c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  if(avcodec_open2(c, enc, nullptr) < 0)
  {
    avcodec_free_context(&c);
    avformat_free_context(fmt);
    return "could not open the encoder";
  }
  avcodec_parameters_from_context(st->codecpar, c);
  st->time_base = c->time_base;
  if(avio_open(&fmt->pb, path.c_str(), AVIO_FLAG_WRITE) < 0
     || avformat_write_header(fmt, nullptr) < 0)
  {
    avcodec_free_context(&c);
    avformat_free_context(fmt);
    return "could not write the header";
  }

  AVPacket* pkt = av_packet_alloc();
  auto drain = [&] {
    while(avcodec_receive_packet(c, pkt) == 0)
    {
      av_packet_rescale_ts(pkt, c->time_base, st->time_base);
      pkt->stream_index = st->index;
      av_interleaved_write_frame(fmt, pkt);
    }
  };

  const bool variable
      = (enc->capabilities & AV_CODEC_CAP_VARIABLE_FRAME_SIZE) || c->frame_size <= 0;
  const int frame_size = c->frame_size > 0 ? c->frame_size : 1024;
  const bool small_last = enc->capabilities & AV_CODEC_CAP_SMALL_LAST_FRAME;
  AVFrame* f = av_frame_alloc();
  f->format = c->sample_fmt;
  av_channel_layout_copy(&f->ch_layout, &c->ch_layout);
  f->sample_rate = codec.rate;
  f->nb_samples = frame_size;
  av_frame_get_buffer(f, 0);

  const int total = int(sig.size());
  for(int pos = 0; pos < total; pos += frame_size)
  {
    const int n = std::min(frame_size, total - pos);
    av_frame_make_writable(f);
    f->nb_samples = (n < frame_size && !(variable || small_last)) ? frame_size : n;
    for(int i = 0; i < f->nb_samples; i++)
      put_sample(f, c->sample_fmt, i, i < n ? sig[pos + i] : 0.f);
    f->pts = pos;
    avcodec_send_frame(c, f);
    drain();
  }
  avcodec_send_frame(c, nullptr);
  drain();
  av_write_trailer(fmt);
  avio_closep(&fmt->pb);
  av_frame_free(&f);
  av_packet_free(&pkt);
  avcodec_free_context(&c);
  avformat_free_context(fmt);
  return {};
}

//! Where the first packet from `pos` on starts, and its size.
std::pair<int64_t, int> packet_after(const std::string& path, int64_t pos)
{
  std::pair<int64_t, int> found{-1, 0};
  AVFormatContext* fmt{};
  if(avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0)
    return found;
  AVPacket* pkt = av_packet_alloc();
  while(found.first < 0 && av_read_frame(fmt, pkt) >= 0)
  {
    if(pkt->pos >= pos)
      found = {pkt->pos, pkt->size};
    av_packet_unref(pkt);
  }
  av_packet_free(&pkt);
  avformat_close_input(&fmt);
  return found;
}

struct TempDir
{
  std::filesystem::path path;
  TempDir()
  {
    std::random_device rd;
    path = std::filesystem::temp_directory_path()
           / ("ossia-libav-codecs-" + std::to_string(rd()));
    std::filesystem::create_directories(path);
  }
  ~TempDir()
  {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

//! A node on the file, as a Sound process would have it.
struct Reader
{
  ossia::nodes::sound_libav node;
  Reader(const std::string& path, int rate)
  {
    ossia::libav_handle h;
    h.open(path, 0, rate);
    REQUIRE(bool(h));
    node.set_sound(std::move(h));
  }
  std::vector<float> read(int64_t start, int64_t n)
  {
    std::vector<float> buf(n, 12345.f);
    float* out[1] = {buf.data()};
    node.fetch_audio(start, n, out);
    return buf;
  }
};

//! Counts how often the files opened in its lifetime are repositioned.
struct SeekCounter
{
  static inline int seeks = 0;
  static inline int sizes = 0;
  static inline bool failing = false;

  SeekCounter()
  {
    seeks = 0;
    sizes = 0;
    failing = false;
    ossia::libav_custom_open() = &open;
  }
  ~SeekCounter() { ossia::libav_custom_open() = nullptr; }

  static int read(void* f, uint8_t* data, int n)
  {
    if(failing)
      return AVERROR(EIO);
    const auto got = std::fread(data, 1, n, static_cast<std::FILE*>(f));
    return got > 0 ? int(got) : AVERROR_EOF;
  }

  static int64_t seek(void* opaque, int64_t offset, int whence)
  {
    auto f = static_cast<std::FILE*>(opaque);
    if(!(whence & AVSEEK_SIZE))
    {
      seeks++;
      return std::fseek(f, long(offset), whence & ~AVSEEK_FORCE) == 0 ? std::ftell(f)
                                                                      : -1;
    }
    sizes++;
    const long at = std::ftell(f);
    std::fseek(f, 0, SEEK_END);
    const long size = std::ftell(f);
    std::fseek(f, at, SEEK_SET);
    return size;
  }

  static AVFormatContext* open(const char* path, void*& owner, void (*&free)(void*))
  {
    // Smaller than what a seek skips, or it stays within the buffer unseen
    constexpr int buffer_size = 256;
    std::FILE* f = std::fopen(path, "rb");
    if(!f)
      return nullptr;
    AVIOContext* io = avio_alloc_context(
        static_cast<unsigned char*>(av_malloc(buffer_size)), buffer_size, 0, f, read,
        nullptr, seek);
    owner = io;
    free = [](void* ptr) {
      auto io = static_cast<AVIOContext*>(ptr);
      std::fclose(static_cast<std::FILE*>(io->opaque));
      av_freep(&io->buffer);
      avio_context_free(&io);
    };
    AVFormatContext* format = avformat_alloc_context();
    format->pb = io;
    if(avformat_open_input(&format, path, nullptr, nullptr) != 0)
      return nullptr;
    return format;
  }
};

//! The shift that best aligns b on a (b[i + lag] ~ a[i]), and how well.
std::pair<int, double>
best_lag(const std::vector<float>& a, const std::vector<float>& b, int max_lag)
{
  int best = 0;
  double best_c = -2.;
  const int n = int(std::min(a.size(), b.size())) - 2 * max_lag;
  for(int lag = -max_lag; lag <= max_lag; lag++)
  {
    double ab = 0, aa = 0, bb = 0;
    for(int i = max_lag; i < max_lag + n; i++)
    {
      const double x = a[i], y = b[i + lag];
      ab += x * y;
      aa += x * x;
      bb += y * y;
    }
    const double c = (aa > 0 && bb > 0) ? ab / std::sqrt(aa * bb) : 0.;
    if(c > best_c)
    {
      best_c = c;
      best = lag;
    }
  }
  return {best, best_c};
}

//! The longest run of samples that are (close to) silent, and where it starts.
std::pair<int, int> longest_silence(const std::vector<float>& v)
{
  int best = 0, best_at = -1, run = 0;
  for(int i = 0; i < int(v.size()); i++)
  {
    if(std::abs(v[i]) < 1e-3f)
    {
      if(++run > best)
      {
        best = run;
        best_at = i - run + 1;
      }
    }
    else
    {
      run = 0;
    }
  }
  return {best, best_at};
}

//! Checks that `got` is the signal from `at` on.
void check_lands(
    const Codec& codec, const std::vector<float>& sig, int64_t at,
    const std::vector<float>& got)
{
  INFO("read at " << at << " of " << got.size() << " frames");
  REQUIRE(at + int64_t(got.size()) <= int64_t(sig.size()));
  const std::vector<float> want(sig.begin() + at, sig.begin() + at + got.size());

  const auto [lag, corr] = best_lag(want, got, 1500);
  const auto [silence, silence_at] = longest_silence(got);
  INFO(
      "lag " << lag << ", correlation " << corr << ", longest silence " << silence
             << " at " << silence_at);
  CHECK(lag == 0);
  CHECK(corr > 0.95);
  // A sine crosses zero in one sample; anything longer is missing content.
  CHECK(silence < 8);

  if(codec.lossless)
  {
    // 16 bits: within half a step of what was encoded.
    int wrong = 0, first_wrong = -1;
    for(std::size_t i = 0; i < got.size(); i++)
      if(std::abs(got[i] - want[i]) > 1e-4f)
        if(wrong++ == 0)
          first_wrong = int(i);
    INFO("first differing sample " << first_wrong);
    CHECK(wrong == 0);
  }
}
}

TEST_CASE(
    "A read of the libav streaming node lands where the signal is, whatever the "
    "codec",
    "[sound][libav][codecs]")
{
  ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
  av_log_set_level(AV_LOG_ERROR);
  TempDir dir;

  int tested = 0;
  for(const auto& codec : codecs)
  {
    const auto sig = chirp(codec.rate);
    const std::string path
        = (dir.path / (std::string{"chirp."} + codec.extension)).string();
    const auto why = encode(path, codec, sig);
    INFO("codec " << codec.encoder);
    if(!why.empty())
    {
      WARN("skipped " << codec.encoder << ": " << why);
      continue;
    }
    tested++;

    constexpr int64_t N = 8192;

    // A first read, at a position
    {
      for(int64_t at :
          {int64_t(0), int64_t(1000), int64_t(20000), int64_t(30000), int64_t(70000),
           int64_t(sig.size() - N)})
      {
        Reader r{path, codec.rate};
        check_lands(codec, sig, at, r.read(at, N));
      }
    }

    // Seeks forward and backward on one node
    {
      Reader r{path, codec.rate};
      check_lands(codec, sig, 0, r.read(0, N));
      check_lands(codec, sig, 70000, r.read(70000, N));
      check_lands(codec, sig, 20000, r.read(20000, N));
      check_lands(codec, sig, 100000, r.read(100000, N));
      check_lands(codec, sig, 512, r.read(512, N));
    }

    // Small sequential reads, as playback makes them
    {
      for(int64_t from : {int64_t(0), int64_t(50000)})
      {
        Reader r{path, codec.rate};
        std::vector<float> all;
        for(int k = 0; k < 24; k++)
        {
          auto b = r.read(from + k * 512, 512);
          all.insert(all.end(), b.begin(), b.end());
        }
        check_lands(codec, sig, from, all);
      }
    }

    // At another rate than the file's, as when the graph runs at 48 kHz
    {
      const int out_rate = codec.rate == 48000 ? 44100 : 48000;
      const auto resampled = chirp(out_rate);
      Reader r{path, out_rate};
      for(int64_t at : {int64_t(0), int64_t(40000), int64_t(9000)})
      {
        INFO("at " << out_rate << " Hz");
        check_lands(
            Codec{codec.encoder, "", "", out_rate, false}, resampled, at, r.read(at, N));
      }
    }

    // The length is the signal's, in frames and not in the stream's time base
    {
      Reader r{path, codec.rate};
      const auto len = int64_t(r.node.duration());
      INFO("duration " << len << " for " << sig.size());
      CHECK(len >= int64_t(sig.size()));
      CHECK(len <= int64_t(sig.size()) + 2048);
    }
  }
  CHECK(tested > 0);
}

TEST_CASE(
    "The libav streaming node goes back over what it reads forwards",
    "[sound][libav][backward]")
{
  ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
  av_log_set_level(AV_LOG_ERROR);
  TempDir dir;
  const Codec& flac = codecs[0];
  const std::string path = (dir.path / "chirp.flac").string();
  if(const auto why = encode(path, flac, chirp(flac.rate)); !why.empty())
    SKIP(why);

  const bool loops = GENERATE(false, true);
  const int64_t offset = GENERATE(0, 5000, -300);
  INFO((loops ? "looping" : "once") << ", offset " << offset);
  Reader r{path, flac.rate};
  r.node.m_loops = loops;
  r.node.m_loop_duration_samples = 1000;
  r.node.m_start_offset_samples = offset;

  // Within a pass, over the start of the loop, over several passes
  for(const auto [start, count] :
      {std::pair{900, 512}, {200, 512}, {0, 512}, {3100, 512}, {-1200, 512}, {4000, 2500}})
  {
    std::vector<float> backward(count, 12345.f);
    float* out[1] = {backward.data()};
    r.node.fetch_audio_backward(start, count, out);
    const auto forward = r.read(start - count + 1, count);
    const auto differs
        = std::mismatch(backward.begin(), backward.end(), forward.rbegin()).first;
    INFO(count << " frames from " << start);
    CHECK(differs - backward.begin() == count);
  }
}

TEST_CASE(
    "The libav streaming node does not look again for what is after the end",
    "[sound][libav][end]")
{
  ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
  av_log_set_level(AV_LOG_QUIET);
  TempDir dir;
  const Codec& codec = GENERATE(from_range(std::begin(codecs), std::end(codecs)));
  const auto sig = chirp(codec.rate);
  const std::string path = (dir.path / (std::string{"end."} + codec.extension)).string();
  INFO("codec " << codec.encoder);
  if(const auto why = encode(path, codec, sig); !why.empty())
    SKIP(why);

  // Shorter than what its header says
  const bool truncated = GENERATE(false, true);
  if(truncated)
    std::filesystem::resize_file(path, std::filesystem::file_size(path) * 7 / 10);
  INFO((truncated ? "truncated" : "whole"));

  SeekCounter counter;
  if(ossia::libav_handle h; h.open(path, 0, codec.rate), !h)
    SKIP("does not open without its end");
  Reader r{path, codec.rate};
  const int64_t loop = GENERATE(0, 48, 1000);
  INFO("loop of " << loop);
  r.node.m_loops = loop > 0;
  r.node.m_loop_duration_samples = loop;
  r.node.m_start_offset_samples = int64_t(sig.size()) + codec.rate / 2;

  const std::vector<float> silence(128, 0.f);
  CHECK(r.read(0, 128) == silence);
  const int once = counter.seeks;
  const int sized = counter.sizes;
  for(int k = 1; k < 50; k++)
    REQUIRE(r.read(k * 128, 128) == silence);
  std::vector<float> back(128, 12345.f);
  float* out[1] = {back.data()};
  for(int k = 50; k > 0; k--)
  {
    r.node.fetch_audio_backward(k * 128 - 1, 128, out);
    REQUIRE(back == silence);
  }
  // A file which ends on an error is tried again from time to time
  CHECK(counter.seeks <= (truncated ? 2 * once : once));
  if(counter.seeks == once)
    CHECK(counter.sizes == sized);

  // What is before the end is still there
  r.node.m_loops = false;
  r.node.m_start_offset_samples = 0;
  check_lands(codec, sig, 20000, r.read(20000, 8192));
}

TEST_CASE(
    "The libav streaming node finds the last frames of a file",
    "[sound][libav][end]")
{
  ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
  av_log_set_level(AV_LOG_QUIET);
  TempDir dir;
  const Codec& flac = codecs[0];
  // Noise: large blocks, which the search of the demuxer steps over
  std::vector<float> sig(int(seconds * flac.rate));
  std::mt19937 random;
  for(float& s : sig)
    s = int(random() % 1000) / 1000.f - 0.5f;
  const std::string path = (dir.path / "last.flac").string();
  if(const auto why = encode(path, flac, sig); !why.empty())
    SKIP(why);

  for(int64_t before = 512; before <= 16384; before += 512)
  {
    INFO(before << " frames before the end");
    Reader r{path, flac.rate};
    const auto got = r.read(int64_t(sig.size()) - before, 512);
    const auto want = sig.end() - before;
    CHECK(std::equal(got.begin(), got.end(), want, [](float a, float b) {
      return std::abs(a - b) < 1e-4f;
    }));
  }
}

TEST_CASE(
    "The libav streaming node plays on in a file that is being written",
    "[sound][libav][end]")
{
  ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
  av_log_set_level(AV_LOG_QUIET);
  TempDir dir;
  const Codec& flac = codecs[0];
  // The decoder reads about ten frames of the file in advance
  const auto part = chirp(flac.rate);
  std::vector<float> sig;
  sig.reserve(8 * part.size());
  for(int k = 0; k < 8; k++)
    sig.insert(sig.end(), part.begin(), part.end());
  const std::string path = (dir.path / "growing.flac").string();
  if(const auto why = encode(path, flac, sig); !why.empty())
    SKIP(why);

  std::string content;
  {
    std::ifstream f{path, std::ios::binary};
    content.assign(std::istreambuf_iterator<char>{f}, {});
  }
  const auto [cut, cut_packet] = packet_after(path, content.size() / 2);
  REQUIRE(cut_packet > 1);
  const bool damaged = GENERATE(false, true);
  INFO((damaged ? "within a packet" : "between two packets"));
  const auto kept = std::size_t(damaged ? cut + cut_packet / 2 : cut);
  std::filesystem::resize_file(path, kept);
  const auto write_rest = [&] {
    std::ofstream f{path, std::ios::binary | std::ios::app};
    f.write(content.data() + kept, content.size() - kept);
  };

  SeekCounter counter;
  Reader r{path, flac.rate};
  const int64_t at = int64_t(sig.size()) - 8192;
  const std::vector<float> silence(4096, 0.f);

  SECTION("read forwards without meeting its end")
  {
    const int64_t before = int64_t(sig.size()) / 4;
    int64_t k = 0;
    for(; k < before; k += 4096)
      r.read(k, 4096);
    write_rest();
    const int seeks = counter.seeks;
    const int sizes = counter.sizes;
    for(; k < at; k += 4096)
      check_lands(flac, sig, k, r.read(k, 4096));
    CHECK(counter.seeks == seeks);
    CHECK(counter.sizes == sizes);
  }

  SECTION("a direct read after its end")
  {
    CHECK(r.read(at, 4096) == silence);
    write_rest();
    const int seeks = counter.seeks;
    const int sizes = counter.sizes;
    for(int k = 0; k < 50; k++)
      REQUIRE(r.read(at, 4096) == silence);
    CHECK(counter.seeks == seeks);
    CHECK(counter.sizes == sizes);

    // Later than when a failed read is tried again
    const int64_t later = at + flac.rate / 10;
    if(damaged)
      check_lands(flac, sig, later, r.read(later, 3072));
    else
      CHECK(r.read(later, 3072) == std::vector<float>(3072, 0.f));

    Reader again{path, flac.rate};
    check_lands(flac, sig, at, again.read(at, 4096));
  }
}

TEST_CASE(
    "The end that the libav streaming node met stays until the file is opened again",
    "[sound][libav][end]")
{
  ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
  av_log_set_level(AV_LOG_QUIET);
  TempDir dir;
  const Codec wav{"pcm_s16le", "wav", "wav", 44100, true};
  const Codec codec = GENERATE_COPY(codecs[0], codecs[1], codecs[3], codecs[4], wav);
  INFO("codec " << codec.encoder);
  const auto sig = chirp(codec.rate);
  const std::string path = (dir.path / (std::string{"met."} + codec.extension)).string();
  if(const auto why = encode(path, codec, sig); !why.empty())
    SKIP(why);

  std::string content;
  {
    std::ifstream f{path, std::ios::binary};
    content.assign(std::istreambuf_iterator<char>{f}, {});
  }
  const auto packet = packet_after(path, content.size() / 2).first;
  const bool within = GENERATE(false, true);
  INFO((within ? "within a packet" : "between two packets"));
  const auto cut = std::size_t(within ? content.size() * 61 / 100 : packet);
  std::filesystem::resize_file(path, cut);

  constexpr int64_t step = 512;
  const auto total = int64_t(sig.size()) / step * step;
  const auto pass = [&](Reader& r) {
    std::vector<float> all;
    all.reserve(total);
    for(int64_t k = 0; k < total; k += step)
    {
      const auto b = r.read(k, step);
      all.insert(all.end(), b.begin(), b.end());
    }
    return all;
  };
  const auto looped = [&](Reader& r) {
    r.node.m_loops = true;
    r.node.m_loop_duration_samples = total;
    auto all = pass(r);
    r.node.m_loops = false;
    return all;
  };

  const std::vector<float> before = [&] {
    Reader r{path, codec.rate};
    return pass(r);
  }();
  const auto end = int64_t(
      std::find_if(before.rbegin(), before.rend(), [](float v) { return v != 0.f; })
          .base()
      - before.begin());
  REQUIRE(end > step);
  REQUIRE(end < total * 3 / 4);

  Reader r{path, codec.rate};
  const int64_t after = total - step;
  const std::vector<float> silence(step, 0.f);
  // A direct read meets an error in a cut FLAC, and in a WAV only shows that
  // the file ended somewhere before.
  const bool direct = std::string_view{codec.extension} != "wav" && !(within && codec.lossless);
  const int met_by = GENERATE_COPY(range(direct ? 0 : 1, 3));
  if(met_by == 0)
  {
    INFO("met by a direct read");
    CHECK(r.read(after, step) == silence);
  }
  else if(met_by == 1)
  {
    INFO("met forwards");
    CHECK(pass(r) == before);
  }
  else
  {
    INFO("met in a loop");
    CHECK(looped(r) == before);
  }

  {
    std::ofstream f{path, std::ios::binary | std::ios::app};
    f.write(content.data() + cut, content.size() - cut);
  }

  INFO("met by " << met_by << ", end at " << end);
  const auto same = [&](const std::vector<float>& got) {
    return std::mismatch(got.begin(), got.end(), before.begin()).first - got.begin();
  };
  for(int k = 0; k < 2; k++)
  {
    INFO("pass " << k);
    CHECK(same(looped(r)) == total);
    CHECK(same(pass(r)) == total);
    for(int64_t at = end; at + step <= total; at += codec.rate / 8)
      CHECK(r.read(at, step) == silence);
    CHECK(r.read(after, step) == silence);
    const auto across = r.read(end - 100, step);
    CHECK(std::equal(across.begin() + 100, across.end(), silence.begin()));
  }

  Reader again{path, codec.rate};
  check_lands(codec, sig, total - 8192, again.read(total - 8192, 8192));
}

TEST_CASE(
    "A read error is not the end of the file for the libav streaming node",
    "[sound][libav][end]")
{
  ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
  av_log_set_level(AV_LOG_QUIET);
  TempDir dir;
  const int index = GENERATE(0, 1, 3, 4);
  const Codec& codec = codecs[index];
  INFO("codec " << codec.encoder);
  const auto sig = chirp(codec.rate);
  const std::string path
      = (dir.path / (std::string{"error."} + codec.extension)).string();
  if(const auto why = encode(path, codec, sig); !why.empty())
    SKIP(why);

  SeekCounter io;
  Reader r{path, codec.rate};
  const std::vector<float> silence(512, 0.f);
  const auto at = int64_t(sig.size()) / 2;
  const bool forwards = GENERATE(false, true);
  INFO((forwards ? "met forwards" : "met by a direct read"));
  if(forwards)
    CHECK(r.read(at - 512, 512) != silence);
  SeekCounter::failing = true;
  for(int64_t k = at; k < at + 8 * 4096; k += 512)
    r.read(k, 512);
  SeekCounter::failing = false;
  const int64_t retry = at + 8 * 4096 + codec.rate / 10;
  r.read(retry, 512);
  const int64_t later = retry + codec.rate / 5;
  check_lands(codec, sig, later, r.read(later, 4096));
}

TEST_CASE(
    "Each pass of a loop of the libav streaming node reads the same samples",
    "[sound][libav][loop]")
{
  ossia::set_thread_pinned(ossia::thread_type::Ui, 0);
  av_log_set_level(AV_LOG_ERROR);
  TempDir dir;
  const Codec& flac = codecs[0];
  const std::string path = (dir.path / "loop.flac").string();
  if(const auto why = encode(path, flac, chirp(flac.rate)); !why.empty())
    SKIP(why);

  constexpr int out_rate = 48000;
  const auto in_memory = chirp(out_rate);

  const int64_t loop = GENERATE(48, 1000, 30000);
  const int64_t offset = GENERATE(0, 20011, -300);
  const int64_t from = GENERATE(0, 700);
  const bool backward = GENERATE(false, true);
  INFO("loop of " << loop << " at " << offset << ", from " << from);
  INFO((backward ? "backwards" : "forwards"));

  SeekCounter counter;
  Reader r{path, out_rate};
  r.node.m_loops = true;
  r.node.m_loop_duration_samples = loop;
  r.node.m_start_offset_samples = offset;

  const int64_t count = 3 * loop;
  std::vector<float> got(count, 12345.f), want(count, 0.f);
  int once{};
  for(int64_t k = 0; k < count; k += 128)
  {
    const int64_t n = std::min<int64_t>(128, count - k);
    float* out[1] = {got.data() + k};
    float* mem[1] = {want.data() + k};
    ossia::audio_span<float> src;
    src.emplace_back(in_memory.data(), in_memory.size());
    if(backward)
    {
      r.node.fetch_audio_backward(from - k, n, out);
      ossia::read_audio_from_buffer_backward(
          src, from - k, n, offset, loop, true, mem);
    }
    else
    {
      r.node.fetch_audio(from + k, n, out);
      ossia::read_audio_from_buffer(src, from + k, n, offset, loop, true, mem);
    }
    if(k < loop)
      once = counter.seeks;
  }

  CHECK(std::equal(got.begin() + loop, got.end(), got.begin()));
  CHECK(counter.seeks == once);
  double error = 0.;
  for(int64_t i = 0; i < count; i++)
    error = std::max(error, std::abs(double(got[i]) - want[i]));
  // The resampler starts anywhere between two samples: half a sample at 3 kHz
  CHECK(error < 0.1);
}
