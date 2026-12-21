#pragma once
#include <ossia/audio/chunks/wire.h>
#include <ossia/dataflow/float_to_sample.hpp>

#include <dr_wav.h>

#include <bit>
#include <cstring>
#include <memory>
#include <ranges>
#include <string_view>

#include <ossia-config.hpp>

namespace ossia
{
#pragma pack(push, 1)
struct acid_chunk
{
  // https://github.com/erikd/libsndfile/blob/master/src/wav.c#L1427
  int32_t file_type{};
  int16_t root_note{};
  int16_t fill_0{};
  float fill_1{};
  int32_t num_beats{};
  int16_t meter_denom{};
  int16_t meter_num{};
  float tempo{};
};
#pragma pack(pop)

// dr_wav's const metadata still exposes writable payloads. Project one record
// at a time, keeping the vendor field names and borrowing only const data.
struct wav_sampler_view
{
  drwav_uint32 manufacturerId, productId, samplePeriodNanoseconds, midiUnityNote;
  drwav_uint32 midiPitchFraction, smpteFormat, smpteOffset, sampleLoopCount;
  drwav_uint32 samplerSpecificDataSizeInBytes;
  const drwav_smpl_loop* pLoops;
  const drwav_uint8* pSamplerSpecificData;
};

struct wav_metadata_view
{
  drwav_metadata_type type;
  union payload
  {
    drwav_acid acid;
    drwav_inst inst;
    wav_sampler_view smpl;
    struct
    {
      drwav_uint32 cuePointCount;
      const drwav_cue_point* pCuePoints;
    } cue;
    struct
    {
      const char *pDescription, *pOriginatorName, *pOriginatorReference;
      char pOriginationDate[10], pOriginationTime[8];
      drwav_uint64 timeReference;
      drwav_uint16 version;
      const char* pCodingHistory;
      drwav_uint32 codingHistorySize;
      const drwav_uint8* pUMID;
      drwav_uint16 loudnessValue, loudnessRange, maxTruePeakLevel;
      drwav_uint16 maxMomentaryLoudness, maxShortTermLoudness;
    } bext;
    struct
    {
      drwav_uint32 cuePointId, stringLength;
      const char* pString;
    } labelOrNote;
    struct
    {
      drwav_uint32 cuePointId, sampleLength;
      drwav_uint8 purposeId[4];
      drwav_uint16 country, language, dialect, codePage;
      drwav_uint32 stringLength;
      const char* pString;
    } labelledCueRegion;
    struct
    {
      drwav_uint32 stringLength;
      const char* pString;
    } infoText;
    struct
    {
      drwav_uint8 id[4];
      drwav_metadata_location chunkLocation;
      drwav_uint32 dataSizeInBytes;
      const drwav_uint8* pData;
    } unknown;
  } data;

  explicit wav_metadata_view(const drwav_metadata& m) noexcept : type{m.type}
  {
    // Copy only the active member, never alias vendor storage as a view.
    switch(type)
    {
      case drwav_metadata_type_acid: data.acid = m.data.acid; break;
      case drwav_metadata_type_inst: data.inst = m.data.inst; break;
      case drwav_metadata_type_smpl:
        data.smpl = std::bit_cast<wav_sampler_view>(m.data.smpl);
        break;
      case drwav_metadata_type_cue:
        data.cue = std::bit_cast<decltype(data.cue)>(m.data.cue);
        break;
      case drwav_metadata_type_bext:
        data.bext = std::bit_cast<decltype(data.bext)>(m.data.bext);
        break;
      case drwav_metadata_type_list_label:
      case drwav_metadata_type_list_note:
        data.labelOrNote = std::bit_cast<decltype(data.labelOrNote)>(m.data.labelOrNote);
        break;
      case drwav_metadata_type_list_labelled_cue_region:
        data.labelledCueRegion
            = std::bit_cast<decltype(data.labelledCueRegion)>(m.data.labelledCueRegion);
        break;
      case drwav_metadata_type_unknown:
        data.unknown = std::bit_cast<decltype(data.unknown)>(m.data.unknown);
        break;
      default:
        data.infoText = std::bit_cast<decltype(data.infoText)>(m.data.infoText);
        break;
    }
  }
};

inline auto wav_metadata_views(const drwav* wav) noexcept
{
  const auto* records = wav ? wav->pMetadata : nullptr;
  return std::views::iota(drwav_uint32{}, wav ? wav->metadataCount : drwav_uint32{})
         | std::views::transform([records](drwav_uint32 i) {
             return wav_metadata_view{records[i]};
           });
}

struct drwav_handle final
{
public:
  static const constexpr drwav_allocation_callbacks drwav_allocs{
      nullptr, [](size_t sz, void* pUserData) { return malloc(sz); },
      [](void* p, size_t sz, void* pUserData) { return realloc(p, sz); },
      [](void* p, void* pUserData) { return free(p); }};
  drwav_handle() noexcept = default;
  drwav_handle(const void* data, size_t dataSize) noexcept
  {
    open_memory(data, dataSize);
  }

  drwav_handle(drwav_handle&&) noexcept = default;
  drwav_handle& operator=(drwav_handle&&) noexcept = default;

  drwav_handle(const drwav_handle& other) noexcept
  {
    if(other.impl)
    {
      const auto& stream = other.impl->memoryStream;
      if(other.impl->metadataCount)
        open_memory(stream.data, stream.dataSize);
      else
        open_audio(stream.data, stream.dataSize);
    }
  }

  drwav_handle& operator=(const drwav_handle& other) noexcept
  {
    if(this != &other)
      *this = drwav_handle{other};
    return *this;
  }

  operator bool() const noexcept { return bool(impl); }

  //! Playback handles need neither a second pass nor a copy of the metadata.
  void open_audio(const void* data, size_t size) noexcept
  {
    m_acid = {};
    auto wav = std::make_unique<drwav>();
    if(drwav_init_memory(wav.get(), data, size, &drwav_allocs))
      impl.reset(wav.release());
    else
      impl.reset();
  }

  void open_memory(
      const void* data, size_t size, drwav_chunk_proc onChunk = nullptr,
      void* context = nullptr) noexcept
  {
    open_metadata(data, size, onChunk, context, nullptr);
  }

  // On retry, collect extras afresh from exactly the selected chunks. Without
  // a reset callback the original chunk callback is never invoked twice.
  bool open_metadata(
      const void* data, size_t size, drwav_chunk_proc onChunk, void* context,
      void (*reset)(void*)) noexcept
  {
    // dr_wav stops at `data` without metadata mode, even with a chunk callback.
    static constexpr drwav_allocation_callbacks allocs{
        nullptr, [](size_t n, void*) -> void* {
      return n <= 4 * 1024 * 1024 ? malloc(n) : nullptr;
    }, nullptr, drwav_allocs.onFree};
    auto wav = std::make_unique<drwav>();
    if(drwav_init_memory_ex(
           wav.get(), data, size, onChunk, context, DRWAV_WITH_METADATA, &allocs))
    {
      impl.reset(wav.release());
      read_acid();
      return true;
    }
    open_audio(data, size);
    if(reset)
      reset(context);
    if(!impl || !recover_metadata(*impl, allocs, reset ? onChunk : nullptr, context))
      return false;
    read_acid();
    return true;
  }

  [[nodiscard]] auto metadata() const noexcept { return wav_metadata_views(impl.get()); }

  auto seek_to_pcm_frame(drwav_uint64 targetFrameIndex) noexcept
  {
    return drwav_seek_to_pcm_frame(impl.get(), targetFrameIndex);
  }

  auto read_pcm_frames(drwav_uint64 framesToRead, void* buffer) noexcept
  {
    return drwav_read_pcm_frames(impl.get(), framesToRead, buffer);
  }

  auto read_pcm_frames_s16(drwav_uint64 framesToRead, int16_t* buffer) noexcept
  {
    return drwav_read_pcm_frames_s16(impl.get(), framesToRead, buffer);
  }

  auto read_pcm_frames_f32(drwav_uint64 framesToRead, float* buffer) noexcept
  {
    return drwav_read_pcm_frames_f32(impl.get(), framesToRead, buffer);
  }

  [[nodiscard]] auto channels() const noexcept { return impl->channels; }
  [[nodiscard]] auto translatedFormatTag() const noexcept
  {
    return impl->translatedFormatTag;
  }
  [[nodiscard]] auto bitsPerSample() const noexcept { return impl->bitsPerSample; }
  [[nodiscard]] auto sampleRate() const noexcept { return impl->sampleRate; }
  [[nodiscard]] auto totalPCMFrameCount() const noexcept
  {
    return impl->totalPCMFrameCount;
  }

  [[nodiscard]] ::drwav* wav() const noexcept { return impl.get(); }

  [[nodiscard]] acid_chunk acid() const noexcept { return impl ? m_acid : acid_chunk{}; }

private:
  void read_acid() noexcept
  {
    m_acid = {};
    for(const auto& m : metadata())
      if(m.type == drwav_metadata_type_acid)
      {
        m_acid = std::bit_cast<acid_chunk>(m.data.acid);
        break;
      }
  }

  // dr_wav charges even JUNK and artwork to its single metadata allocation.
  // On failure, feed just bounded musical chunks back through its parser;
  // the original cursor, format and PCM offsets must stay untouched.
  static bool recover_metadata(
      drwav& audio, const drwav_allocation_callbacks& allocs, drwav_chunk_proc onChunk,
      void* context)
  {
    const auto& stream = audio.memoryStream;
    if(audio.container != drwav_container_riff || stream.dataSize < 12)
      return false;

    // Minimal one-frame PCM envelope. Leave space for ACID, inst and smpl
    // regardless of the order or total size of optional extension tables.
    static constexpr char header[]
        = "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\1\0\1\0\x44\xac\0\0\x88\x58\1\0\2\0\x10\0"
          "data\2\0\0\0\0\0";
    constexpr size_t budget = 512 * 1024;
#if defined(__cpp_lib_smart_ptr_for_overwrite) && __cpp_lib_smart_ptr_for_overwrite >= 202002L
    auto bytes = std::make_unique_for_overwrite<uint8_t[]>(budget);
#else
    std::unique_ptr<uint8_t[]> bytes{new uint8_t[budget]};
#endif
    size_t used = sizeof(header) - 1;
    std::memcpy(bytes.get(), header, used);
    ossia_chunk_bytes cursor{stream.data + 12, stream.dataSize - 12};
    ossia_chunk_view chunk;
    size_t optional = 0;
    bool acid = false, sampler = false, instrument = false;
    while(ossia_next_chunk(&cursor, OSSIA_RIFF_LE, &chunk) > 0)
    {
      const std::string_view id{reinterpret_cast<const char*>(chunk.id), 4};
      const size_t n = 8 + chunk.payload.size + (chunk.payload.size & 1);
      // These three records are singletons in RIFF. Bound each independently.
      if(id == "acid" && !acid && chunk.payload.size == sizeof(drwav_acid))
        acid = true;
      else if(id == "smpl" && !sampler && n >= 44 && n <= 256 * 1024)
        sampler = true;
      else if(id == "inst" && !instrument && n == 16)
        instrument = true;
      else if(id == "iXML" || id == "strc" || id == "bmrk" || id == "dtbt"
              || id == "AFmd" || id == "BWBM" || id == "LIST")
      {
        // A LIST can expand into many separate metadata records.
        if(n > 128 * 1024 - optional)
          continue;
        optional += n;
      }
      else
        continue;
      if(n > budget - used)
        continue;
      std::memcpy(bytes.get() + used, chunk.payload.data - 8, n);
      used += n;
    }
    for(int i = 0; i < 4; ++i)
      bytes[4 + i] = uint8_t((used - 8) >> (8 * i));
    drwav tags{};
    if(!drwav_init_memory_ex(
           &tags, bytes.get(), used, onChunk, context, DRWAV_WITH_METADATA, &allocs))
      return false;
    audio.metadataCount = tags.metadataCount;
    audio.pMetadata = drwav_take_ownership_of_metadata(&tags);
    drwav_uninit(&tags);
    return true;
  }

  struct deleter
  {
    void operator()(drwav* p) const noexcept
    {
      drwav_uninit(p);
      delete p;
    }
  };
  // Keep the SDK cursor + ACID layout, including for old inline acid() callers.
  std::unique_ptr<drwav, deleter> impl;
  acid_chunk m_acid{};
};
}
