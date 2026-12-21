#ifndef OSSIA_AUDIO_CHUNKS_WAV_H
#define OSSIA_AUDIO_CHUNKS_WAV_H
#include "wire.h"

/* Microsoft/IBM RIFFMCI and RIFFNEW. fmt : WAVEFORMAT, WAVEFORMATEX and
 * WAVEFORMATEXTENSIBLE. The last contains a GUID with mixed byte order. */
typedef struct
{
  ossia_le16 format, channels;
  ossia_le32 sample_rate, bytes_per_second;
  ossia_le16 block_align, bits_per_sample;
} ossia_wav_fmt;
typedef struct
{
  ossia_wav_fmt base;
  ossia_le16 extra_size;
} ossia_wav_fmt_ex;
typedef struct
{
  ossia_wav_fmt_ex base;
  ossia_le16 valid_bits_or_samples_per_block;
  ossia_le32 channel_mask;
  uint8_t sub_format[16];
} ossia_wav_fmt_extensible;
typedef struct
{
  ossia_le32 frames;
} ossia_wav_fact;
typedef struct
{
  ossia_le32 clipboard_format;
} ossia_wav_disp;
OSSIA_WIRE_SIZE(ossia_wav_fmt, 16);
OSSIA_WIRE_SIZE(ossia_wav_fmt_ex, 18);
/* PCM writers also emit cbSize=0 followed by two unused bytes. */
typedef struct
{
  ossia_wav_fmt_ex base;
  uint8_t unused[2];
} ossia_wav_fmt20;
OSSIA_WIRE_SIZE(ossia_wav_fmt20, 20);
OSSIA_WIRE_SIZE(ossia_wav_fmt_extensible, 40);
OSSIA_WIRE_SIZE(ossia_wav_fact, 4);
OSSIA_WIRE_SIZE(ossia_wav_disp, 4);

/* cue , plst, tlst, bmrk and dtbt have this prefix before their records. */
typedef struct
{
  ossia_le32 count;
} ossia_wav_count;
typedef struct
{
  ossia_le32 id, position;
  ossia_fourcc target;
  ossia_le32 chunk_start, block_start, sample_offset;
} ossia_wav_cue;
typedef struct
{
  ossia_le32 cue_id, length, repeats;
} ossia_wav_playlist_entry;
/* LIST/adtl labl and note: text follows. ltxt can also have trailing text. */
typedef struct
{
  ossia_le32 cue_id;
} ossia_wav_label;
typedef struct
{
  ossia_le16 country, language, dialect, code_page;
} ossia_wav_locale;
typedef struct
{
  ossia_le32 cue_id, length;
  ossia_fourcc purpose;
  ossia_wav_locale locale;
} ossia_wav_ltxt;
typedef struct
{
  ossia_le32 cue_id;
  ossia_fourcc media_type;
} ossia_wav_file;
OSSIA_WIRE_SIZE(ossia_wav_count, 4);
OSSIA_WIRE_SIZE(ossia_wav_cue, 24);
OSSIA_WIRE_SIZE(ossia_wav_playlist_entry, 12);
OSSIA_WIRE_SIZE(ossia_wav_label, 4);
OSSIA_WIRE_SIZE(ossia_wav_ltxt, 20);
OSSIA_WIRE_SIZE(ossia_wav_file, 8);

typedef struct
{
  uint8_t unity_note;
  int8_t fine_cents, gain_db;
  uint8_t low_note, high_note, low_velocity, high_velocity;
} ossia_wav_inst;
typedef struct
{
  ossia_wav_inst inst;
  uint8_t pad;
} ossia_wav_inst8;
/* Followed by loop_count records, then sampler_data_bytes raw bytes. */
typedef struct
{
  ossia_le32 manufacturer, product, sample_period_ns, unity_note, pitch_fraction;
  ossia_le32 smpte_format, smpte_offset, loop_count, sampler_data_bytes;
} ossia_wav_smpl;
typedef struct
{
  ossia_le32 cue_id, type, first, last_inclusive, fraction, play_count;
} ossia_wav_smpl_loop;
OSSIA_WIRE_SIZE(ossia_wav_inst, 7);
OSSIA_WIRE_SIZE(ossia_wav_inst8, 8);
OSSIA_WIRE_SIZE(ossia_wav_smpl, 36);
OSSIA_WIRE_SIZE(ossia_wav_smpl_loop, 24);

/* EBU Tech 3285. Version-specific 254 bytes, then optional coding history.
 * Version 2 loudness fields are signed hundredths (0x7fff = unknown). */
typedef struct
{
  uint8_t description[256], originator[32], reference[32], date[10], time[8];
  ossia_le32 time_reference_low, time_reference_high;
  ossia_le16 version;
} ossia_wav_bext_common;
typedef struct
{
  ossia_wav_bext_common base;
  uint8_t reserved[254];
} ossia_wav_bext0;
typedef struct
{
  ossia_wav_bext_common base;
  uint8_t umid[64], reserved[190];
} ossia_wav_bext1;
typedef struct
{
  ossia_wav_bext_common base;
  uint8_t umid[64];
  ossia_le16 loudness, range, max_true_peak, max_momentary, max_short_term;
  uint8_t reserved[180];
} ossia_wav_bext2;
OSSIA_WIRE_SIZE(ossia_wav_bext_common, 348);
OSSIA_WIRE_SIZE(ossia_wav_bext0, 602);
OSSIA_WIRE_SIZE(ossia_wav_bext1, 602);
OSSIA_WIRE_SIZE(ossia_wav_bext2, 602);

/* ACID: dr_wav / JUCE convention. Preserve both meter words unchanged. */
typedef struct
{
  ossia_le32 flags;
  ossia_le16 root_note, reserved;
  ossia_le32 unknown, beats;
  ossia_le16 denominator, numerator;
  ossia_le32 tempo_f32;
} ossia_wav_acid;
OSSIA_WIRE_SIZE(ossia_wav_acid, 24);

/* Observed Sony-family layouts, not public contracts. Keep unknown words.
 * strc: some 32-byte tables have a trailer, not additional declared rows. */
typedef struct
{
  ossia_le32 header_size, count, unknown[5];
} ossia_wav_strc;
typedef struct
{
  ossia_le32 type, position, unknown[4];
} ossia_wav_strc24;
typedef struct
{
  ossia_le32 type, unknown;
  ossia_le64 position, position2;
  ossia_le32 tail[2];
} ossia_wav_strc32;
typedef struct
{
  ossia_le32 words[5];
} ossia_wav_str2;
typedef struct
{
  ossia_le64 unknown0, unknown1, position, unknown3, position2;
  ossia_le32 unknown5, unknown6, value_f32;
} ossia_wav_bmrk;
typedef struct
{
  ossia_le64 position;
  ossia_le32 value_f32;
} ossia_wav_dtbt;
typedef struct
{
  ossia_fourcc target;
  ossia_le32 cue_id, unknown[4];
} ossia_wav_tlst;
typedef struct
{
  ossia_le32 size, unknown[16];
} ossia_wav_cdif;
OSSIA_WIRE_SIZE(ossia_wav_strc, 28);
OSSIA_WIRE_SIZE(ossia_wav_strc24, 24);
OSSIA_WIRE_SIZE(ossia_wav_strc32, 32);
OSSIA_WIRE_SIZE(ossia_wav_str2, 20);
OSSIA_WIRE_SIZE(ossia_wav_bmrk, 52);
OSSIA_WIRE_SIZE(ossia_wav_dtbt, 12);
OSSIA_WIRE_SIZE(ossia_wav_tlst, 24);
OSSIA_WIRE_SIZE(ossia_wav_cdif, 68);

static inline size_t ossia_wav_strc_stride(const ossia_wav_strc* h, size_t body_bytes)
{
  const size_t count = ossia_read_le32(h->count);
  if(!count || ossia_read_le32(h->header_size) != sizeof(*h))
    return 0;
  if(body_bytes % sizeof(ossia_wav_strc24) == 0
     && body_bytes / sizeof(ossia_wav_strc24) == count)
    return sizeof(ossia_wav_strc24);
  return count <= body_bytes / sizeof(ossia_wav_strc32) ? sizeof(ossia_wav_strc32) : 0;
}
#endif
