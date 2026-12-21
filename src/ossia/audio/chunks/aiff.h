#ifndef OSSIA_AUDIO_CHUNKS_AIFF_H
#define OSSIA_AUDIO_CHUNKS_AIFF_H
#include "wire.h"

/* AIFF 1.3 / AIFF-C. Extended 80-bit rate is not a native long double.
 * AIFC compression_name and MARK names are Pascal strings, padded to an
 * even number of bytes INCLUDING the one-byte length. */
typedef struct
{
  ossia_be16 channels;
  ossia_be32 frames;
  ossia_be16 bits_per_sample;
  uint8_t sample_rate_extended[10];
} ossia_aiff_comm;
typedef struct
{
  ossia_aiff_comm base;
  ossia_fourcc compression;
  uint8_t name_length;
} ossia_aifc_comm;
typedef struct
{
  ossia_be32 version;
} ossia_aifc_fver;
typedef struct
{
  ossia_be32 offset, block_size;
} ossia_aiff_ssnd;
typedef struct
{
  ossia_be16 count;
} ossia_aiff_count; /* MARK or COMT */
typedef struct
{
  ossia_be16 id;
  ossia_be32 position; /* boundary between frames, including end-of-file */
  uint8_t name_length;
} ossia_aiff_marker;
typedef struct
{
  ossia_be32 timestamp_1904;
  ossia_be16 marker_id, text_bytes;
} ossia_aiff_comment; /* text_bytes then pad if odd */
typedef struct
{
  ossia_be16 mode, begin_id, end_id;
} ossia_aiff_loop;
typedef struct
{
  uint8_t base_note;
  int8_t detune;
  uint8_t low_note, high_note, low_velocity, high_velocity;
  ossia_be16 gain_db; /* signed */
  ossia_aiff_loop sustain, release;
} ossia_aiff_inst;
OSSIA_WIRE_SIZE(ossia_aiff_comm, 18);
OSSIA_WIRE_SIZE(ossia_aifc_comm, 23);
OSSIA_WIRE_SIZE(ossia_aifc_fver, 4);
OSSIA_WIRE_SIZE(ossia_aiff_ssnd, 8);
OSSIA_WIRE_SIZE(ossia_aiff_count, 2);
OSSIA_WIRE_SIZE(ossia_aiff_marker, 7);
OSSIA_WIRE_SIZE(ossia_aiff_comment, 8);
OSSIA_WIRE_SIZE(ossia_aiff_loop, 6);
OSSIA_WIRE_SIZE(ossia_aiff_inst, 20);

/* Legacy Apple Loops. basc is observed with different tail lengths; the
 * optional type word is read by JUCE and libsndfile with differing semantics. */
typedef struct
{
  ossia_be32 flags, beats;
  ossia_be16 root_note, scale, numerator, denominator;
} ossia_aiff_basc;
typedef struct
{
  ossia_aiff_basc base;
  ossia_be16 type;
} ossia_aiff_basc18;
typedef struct
{
  ossia_aiff_basc18 header;
  uint8_t tail[64];
} ossia_aiff_basc82;
typedef struct
{
  ossia_aiff_basc18 header;
  uint8_t tail[66];
} ossia_aiff_basc84;
typedef struct
{
  uint8_t text[50];
} ossia_aiff_tag;
typedef struct
{
  ossia_be32 unknown;
  ossia_aiff_tag category, subcategory, genre, reserved;
  uint8_t padding[16];
  ossia_be16 descriptor_count; /* ossia_aiff_tag entries follow */
} ossia_aiff_cate;
typedef struct
{
  ossia_be32 unknown;
  uint8_t name[100];
} ossia_aiff_coll;
/* Observed AIFF trns, not CAF mark. */
typedef struct
{
  uint8_t unknown[72];
  ossia_be32 count;
} ossia_aiff_trns;
typedef struct
{
  ossia_be32 unknown, position, tail[4];
} ossia_aiff_transient;
OSSIA_WIRE_SIZE(ossia_aiff_basc, 16);
OSSIA_WIRE_SIZE(ossia_aiff_basc18, 18);
OSSIA_WIRE_SIZE(ossia_aiff_basc82, 82);
OSSIA_WIRE_SIZE(ossia_aiff_basc84, 84);
OSSIA_WIRE_SIZE(ossia_aiff_tag, 50);
OSSIA_WIRE_SIZE(ossia_aiff_cate, 222);
OSSIA_WIRE_SIZE(ossia_aiff_coll, 104);
OSSIA_WIRE_SIZE(ossia_aiff_trns, 76);
OSSIA_WIRE_SIZE(ossia_aiff_transient, 24);
#endif
