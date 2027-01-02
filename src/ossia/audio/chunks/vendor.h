#ifndef OSSIA_AUDIO_CHUNKS_VENDOR_H
#define OSSIA_AUDIO_CHUNKS_VENDOR_H
#include "wire.h"

/* Evidence-based prefixes only. No default byte swapping of private chunks.
 * These are NOT contracts that every version will have the same size. */

/* Bitwig BWBM v1: header followed by count pairs of IEEE binary64.
 * Observed with two (40 bytes) and three (56 bytes) anchor points. */
typedef struct
{
  ossia_le32 version, count;
} ossia_wav_bwbm;
typedef struct
{
  ossia_le64 beat_f64, seconds_f64;
} ossia_wav_bwbm_point;
OSSIA_WIRE_SIZE(ossia_wav_bwbm, 8);
OSSIA_WIRE_SIZE(ossia_wav_bwbm_point, 16);

/* Logic LGWV overview. The file's frame count and payload size must agree
 * with the header before using any bins. The final bin may be partial. */
typedef struct
{
  ossia_le32 frames, checksum;
} ossia_wav_lgwv;
typedef struct
{
  ossia_be32 frames, checksum;
} ossia_aiff_lgwv;
typedef struct
{
  int8_t minimum, maximum;
} ossia_lgwv_bin;
OSSIA_WIRE_SIZE(ossia_wav_lgwv, 8);
OSSIA_WIRE_SIZE(ossia_aiff_lgwv, 8);
OSSIA_WIRE_SIZE(ossia_lgwv_bin, 2);

/* LGBM in WAVE uses big-endian fields. All 14 examples satisfy the size
 * equation. Do not equate any of these values with the clip's BPM yet. */
typedef struct
{
  ossia_be32 signature, version, count, value_bits;
  uint8_t unknown[1008];
} ossia_logic_lgbm;
typedef struct
{
  ossia_be32 words[9];
} ossia_logic_lgbm_entry;
OSSIA_WIRE_SIZE(ossia_logic_lgbm, 1024);
OSSIA_WIRE_SIZE(ossia_logic_lgbm_entry, 36);

/* Pro Tools-style umid, minf, regn and elm1. The first 16 bytes of umid
 * recur at regn +4. Observed one-region files only: +20 is always zero,
 * +28 equals the audio length, +60 holds a Pascal name. Do not assume a
 * 92-byte stride for multiple regions. Not the 64-byte Broadcast WAV UMID. */
typedef struct
{
  uint8_t id[16], tail[8];
} ossia_wav_umid;
typedef struct
{
  uint8_t opaque[16];
} ossia_wav_minf;
typedef struct
{
  ossia_le32 count;
  uint8_t id[16];
  ossia_le64 zero, frames;
  uint8_t unknown[24], name_length, name_and_tail[31];
} ossia_wav_regn92;
typedef struct
{
  uint8_t opaque[338];
} ossia_wav_elm1;
OSSIA_WIRE_SIZE(ossia_wav_umid, 24);
OSSIA_WIRE_SIZE(ossia_wav_minf, 16);
OSSIA_WIRE_SIZE(ossia_wav_regn92, 92);
OSSIA_WIRE_SIZE(ossia_wav_elm1, 338);

/* Sony metadata / workstation records. Only the repeated prefixes or fixed
 * widths have been established. Variable tails must be retained as bytes. */
typedef struct
{
  ossia_le32 unknown[4];
} ossia_wav_mudp_prefix;
typedef struct
{
  ossia_be32 length_word;
} ossia_wav_smed_prefix;
typedef struct
{
  uint8_t opaque[512];
} ossia_wav_saur;
typedef struct
{
  uint8_t opaque[12];
} ossia_wav_chrp;
typedef struct
{
  uint8_t opaque[128];
} ossia_wav_muma128;
typedef struct
{
  uint8_t opaque[176];
} ossia_wav_muma176;
OSSIA_WIRE_SIZE(ossia_wav_mudp_prefix, 16);
OSSIA_WIRE_SIZE(ossia_wav_smed_prefix, 4);
OSSIA_WIRE_SIZE(ossia_wav_saur, 512);
OSSIA_WIRE_SIZE(ossia_wav_chrp, 12);
OSSIA_WIRE_SIZE(ossia_wav_muma128, 128);
OSSIA_WIRE_SIZE(ossia_wav_muma176, 176);

/* dpas: Mac alias prefix (observed version 2). The path is not a request to
 * open another file. dprn stores a separate Pascal string at offset 53. */
typedef struct
{
  ossia_fourcc application;
  ossia_be16 record_size, version, kind;
  uint8_t volume_length, volume[27];
} ossia_wav_dpas_v2_prefix;
typedef struct
{
  uint8_t unknown[53], name_length;
} ossia_wav_dprn_prefix;
typedef struct
{
  uint8_t opaque[4];
} ossia_wav_dpte;
OSSIA_WIRE_SIZE(ossia_wav_dpas_v2_prefix, 38);
OSSIA_WIRE_SIZE(ossia_wav_dprn_prefix, 54);
OSSIA_WIRE_SIZE(ossia_wav_dpte, 4);
#endif
