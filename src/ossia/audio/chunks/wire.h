#ifndef OSSIA_AUDIO_CHUNKS_WIRE_H
#define OSSIA_AUDIO_CHUNKS_WIRE_H

/* C11 wire layouts. All fields have alignment 1. Copy a complete, checked
 * record with memcpy: do not cast the mapping or rely on compiler packing.
 * Sizes exclude chunk header, trailing variable data and outer word pad.
 * RIFF WAVE is LE, FORM AIFF/AIFC is BE. Not RF64, Wave64, RIFX or CAF. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
#define OSSIA_WIRE_SIZE(T, N) static_assert(sizeof(T) == (N) && alignof(T) == 1, #T)
#else
#define OSSIA_WIRE_SIZE(T, N) _Static_assert(sizeof(T) == (N) && _Alignof(T) == 1, #T)
#endif

typedef uint8_t ossia_le16[2];
typedef uint8_t ossia_le32[4];
typedef uint8_t ossia_le64[8];
typedef uint8_t ossia_be16[2];
typedef uint8_t ossia_be32[4];
typedef uint8_t ossia_fourcc[4];

static inline uint16_t ossia_read_le16(const uint8_t* b)
{
  return (uint16_t)(b[0] | (b[1] << 8));
}
static inline uint16_t ossia_read_be16(const uint8_t* b)
{
  return (uint16_t)((b[0] << 8) | b[1]);
}
static inline uint32_t ossia_read_le32(const uint8_t* b)
{
  return ossia_read_le16(b) | ((uint32_t)ossia_read_le16(b + 2) << 16);
}
static inline uint32_t ossia_read_be32(const uint8_t* b)
{
  return ((uint32_t)ossia_read_be16(b) << 16) | ossia_read_be16(b + 2);
}
static inline uint64_t ossia_read_le64(const uint8_t* b)
{
  return ossia_read_le32(b) | ((uint64_t)ossia_read_le32(b + 4) << 32);
}

typedef struct
{
  ossia_fourcc id;
  ossia_le32 size;
} ossia_riff_chunk;
typedef struct
{
  ossia_fourcc id;
  ossia_be32 size;
} ossia_iff_chunk;
typedef struct
{
  ossia_riff_chunk chunk;
  ossia_fourcc type;
} ossia_riff_list;
typedef struct
{
  ossia_iff_chunk chunk;
  ossia_fourcc type;
} ossia_iff_form;
OSSIA_WIRE_SIZE(ossia_riff_chunk, 8);
OSSIA_WIRE_SIZE(ossia_iff_chunk, 8);
OSSIA_WIRE_SIZE(ossia_riff_list, 12);
OSSIA_WIRE_SIZE(ossia_iff_form, 12);

/* Runtime views, not wire types. Unknown, text, XML, padding and audio chunks
 * require no invented header. A LIST's first four payload bytes are its type. */
typedef struct
{
  const uint8_t* data;
  size_t size;
} ossia_chunk_bytes;
typedef struct
{
  ossia_fourcc id;
  ossia_chunk_bytes payload;
} ossia_chunk_view;
typedef enum
{
  OSSIA_RIFF_LE,
  OSSIA_IFF_BE
} ossia_chunk_order;

/* Start at the first child, bounded to the parent's declared body. Returns
 * 1 on success, 0 at end, -1 on truncation (cursor unchanged on failure). */
static inline int ossia_next_chunk(
    ossia_chunk_bytes* cursor, ossia_chunk_order order, ossia_chunk_view* out)
{
  if(!cursor->size)
    return 0;
  if(cursor->size < 8)
    return -1;
  const uint8_t* p = cursor->data;
  const size_t n
      = order == OSSIA_IFF_BE ? ossia_read_be32(p + 4) : ossia_read_le32(p + 4);
  const size_t left = cursor->size - 8;
  if(n > left || (n & 1u) > left - n)
    return -1;
  memcpy(out->id, p, 4);
  out->payload.data = p + 8;
  out->payload.size = n;
  cursor->data = p + 8 + n + (n & 1u);
  cursor->size = left - n - (n & 1u);
  return 1;
}

/* Apple AFmd / AFAn: 04 0b followed by typedstream or streamtyped. Variable
 * archive follows, NOT a flat dictionary or a host-native object graph. */
typedef struct
{
  uint8_t version, length, signature[11];
} ossia_typedstream_prefix;
OSSIA_WIRE_SIZE(ossia_typedstream_prefix, 13);
#endif
