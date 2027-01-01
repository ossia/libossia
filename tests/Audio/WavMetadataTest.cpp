#define DR_WAV_IMPLEMENTATION
#include "include_catch.hpp"

#include <ossia/audio/drwav_handle.hpp>

#include <cstring>
#include <string>

// A WAV cursor is embedded in the public media handle and mmap node.
struct LegacyWavLayout
{
  drwav* cursor;
  ossia::acid_chunk acid;
};
static_assert(sizeof(ossia::drwav_handle) == sizeof(LegacyWavLayout));
static_assert(alignof(ossia::drwav_handle) == alignof(LegacyWavLayout));

TEST_CASE("ACID after the samples survives handle copy and move, not reopen", "[wav]")
{
  // Mono PCM, one frame. A RIFF chunk with an odd byte count has one pad byte.
  using namespace std::string_literals;
  const auto pcm
      = "WAVEfmt \x10\0\0\0\1\0\1\0\x44\xac\0\0\x88\x58\1\0\2\0\x10\0"
        "data\2\0\0\0\x12\x34"s;
  const auto plain = "RIFF\x26\0\0\0"s + pcm;
  const auto tagged = "RIFF\x50\0\0\0"s + pcm + "JUNK\1\0\0\0x\0"s
                      + "acid\x18\0\0\0\0\0\0\0\x30\0\0\x80\0\0\0\0"
                        "\x08\0\0\0\4\0\4\0\0\0\0\x43"s;
  ossia::drwav_handle h{tagged.data(), tagged.size()};
  REQUIRE(h);
  CHECK(h.acid().tempo == 128.f);
  CHECK(h.acid().num_beats == 8);
  int16_t sample{};
  REQUIRE(h.read_pcm_frames_s16(1, &sample) == 1);
  CHECK(sample == 0x3412);
  auto copy = h;
  ossia::drwav_handle other;
  other = std::move(copy);
  CHECK(other.acid().tempo == 128.f);
  other.open_memory(plain.data(), plain.size());
  CHECK(other.acid().tempo == 0.f);
  other = h;
  CHECK(other.acid().tempo == 128.f);
  other = ossia::drwav_handle{};
  CHECK(other.acid().tempo == 0.f);
}

TEST_CASE("Large padding does not evict trailing ACID or alter PCM", "[wav]")
{
  using namespace std::string_literals;
  const auto tagged
      = "RIFF\x4e\0\x40\0WAVEfmt \x10\0\0\0\1\0\1\0\x44\xac\0\0\x88\x58\1\0\2\0\x10\0"
        "JUNK\0\0\x40\0"s + std::string(4 * 1024 * 1024, '\0')
        + "data\2\0\0\0\x12\x34" "acid\x18\0\0\0\1\0\0\0\x30\0\0\x80\0\0\0\0"
          "\x08\0\0\0\4\0\4\0\0\0\0\x43"s;
  const ossia::drwav_handle h{tagged.data(), tagged.size()};
  REQUIRE(h);
  CHECK(h.acid().file_type == 1);
  CHECK(h.acid().tempo == 128.f);
  using Data = decltype(h.metadata()[0].data);
  CHECK(std::is_const_v<std::remove_pointer_t<decltype(Data::unknown.pData)>>);
  CHECK(std::is_const_v<std::remove_pointer_t<decltype(Data::smpl.pLoops)>>);
  CHECK(std::is_const_v<std::remove_pointer_t<decltype(Data::cue.pCuePoints)>>);
  CHECK(std::is_const_v<std::remove_pointer_t<decltype(Data::bext.pUMID)>>);
  auto copy = h;
  CHECK(copy.acid().tempo == 128.f);
  int16_t sample{};
  REQUIRE(copy.read_pcm_frames_s16(1, &sample) == 1);
  CHECK(sample == 0x3412);
}

TEST_CASE("Large padding preserves trailing BWBM in the bounded metadata pass", "[wav]")
{
  using namespace std::string_literals;
  const auto bytes
      = "RIFF\x5e\0\x40\0WAVEfmt \x10\0\0\0\1\0\1\0\x44\xac\0\0\x88\x58\1\0\2\0\x10\0"
        "JUNK\0\0\x40\0"s + std::string(4 * 1024 * 1024, '\0')
        + "data\2\0\0\0\x12\x34" "BWBM\x28\0\0\0\1\0\0\0\2\0\0\0"s + std::string(32, '\0');
  const ossia::drwav_handle h{bytes.data(), bytes.size()};
  REQUIRE(h);
  const auto chunks = h.metadata();
  REQUIRE(chunks.size() == 1);
  REQUIRE(chunks.front().type == drwav_metadata_type_unknown);
  const auto& map = chunks.front().data.unknown;
  CHECK(std::memcmp(map.id, "BWBM", 4) == 0);
  REQUIRE(map.dataSizeInBytes == 40);
  CHECK(map.pData[4] == 2);
}
