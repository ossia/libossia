#include <ossia/audio/chunks/aiff.h>
#include <ossia/audio/chunks/vendor.h>
#include <ossia/audio/chunks/wav.h>

#define CHECK(x)       \
  do                   \
  {                    \
    if(!(x))           \
      return __LINE__; \
  } while(0)
int main(void)
{
  const uint8_t unaligned[]
      = {0, 'i', 'n', 's', 't', 1, 0, 0, 0, 0xff, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
  ossia_chunk_bytes b = {unaligned + 1, sizeof(unaligned) - 1};
  ossia_chunk_view view;
  CHECK(ossia_next_chunk(&b, OSSIA_RIFF_LE, &view) == 1);
  CHECK(view.payload.size == 1 && *view.payload.data == 255 && b.size == 8);
  CHECK(ossia_next_chunk(&b, OSSIA_RIFF_LE, &view) == 1 && !memcmp(view.id, "data", 4));
  CHECK(!ossia_next_chunk(&b, OSSIA_RIFF_LE, &view));
  for(size_t n = 1; n < 10; ++n)
  {
    b.data = unaligned + 1;
    b.size = n;
    CHECK(ossia_next_chunk(&b, OSSIA_RIFF_LE, &view) == -1 && b.size == n);
  }
  const uint8_t big[] = {'M', 'A', 'R', 'K', 0, 0, 0, 2, 1, 2};
  b.data = big;
  b.size = sizeof(big);
  CHECK(ossia_next_chunk(&b, OSSIA_RIFF_LE, &view) == -1);
  CHECK(ossia_next_chunk(&b, OSSIA_IFF_BE, &view) == 1);
  CHECK(ossia_read_be16(view.payload.data) == 258 && !b.size);
  ossia_wav_strc h = {{28}, {2}, {{0}}};
  CHECK(ossia_wav_strc_stride(&h, 48) == 24);
  CHECK(ossia_wav_strc_stride(&h, 64) == 32);
  CHECK(!ossia_wav_strc_stride(&h, 63));
  memset(h.count, 255, 4);
  CHECK(!ossia_wav_strc_stride(&h, 64));
  CHECK(offsetof(ossia_aiff_cate, descriptor_count) == 220);
  CHECK(offsetof(ossia_wav_bmrk, position2) == 32);
  CHECK(offsetof(ossia_wav_acid, tempo_f32) == 20);
  CHECK(offsetof(ossia_wav_bwbm, count) == 4);
  const ossia_wav_bwbm_point anchor
      = {{0, 0, 0, 0, 0, 0, 32, 64}, {0, 0, 0, 0, 0, 0, 16, 64}};
  CHECK(ossia_read_le64(anchor.beat_f64) == UINT64_C(0x4020000000000000));
  CHECK(ossia_read_le64(anchor.seconds_f64) == UINT64_C(0x4010000000000000));
  return 0;
}
