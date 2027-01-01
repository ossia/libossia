# RIFF / AIFF wire records

These header-only C11 definitions have no Qt, dr_wav, libsndfile or C++ dependency.
Use `wire.h` for both containers, `wav.h` for little-endian RIFF/WAVE,
`aiff.h` for big-endian AIFF and AIFF-C, `vendor.h` for additional observations.
Headers are under `ossia/audio/chunks/` in the installed SDK. Do not copy struct
padding rules from a CPU ABI. The arrays name the **on-disk** order; even an
aligned host integer is not a wire field. Static assertions check layout in C
and C++. `sizeof` is for the fixed part only. Byte arrays and fixed text slots
are not necessarily NUL-terminated. All offsets are from payload start.

```c
#include <ossia/audio/chunks/wav.h>
/* children: a parent-validated span beginning after WAVE, not the RIFF header. */
int first_acid_beats(ossia_chunk_bytes children, uint32_t *beats) {
  ossia_chunk_view c;
  int result;
  while ((result = ossia_next_chunk(&children, OSSIA_RIFF_LE, &c)) == 1) {
    if (!memcmp(c.id, "acid", 4) && c.payload.size >= sizeof(ossia_wav_acid)) {
      ossia_wav_acid a;
      memcpy(&a, c.payload.data, sizeof a);
      *beats = ossia_read_le32(a.beats);
      return 1;
    }
  }
  return result; /* 0 absent, -1 bad framing */
}
```

The cursor consumes one external pad byte for odd-size children. It does not
own the mapping. Validate the parent type and size first, and bound a nested
LIST to its own payload, skipping its four-byte list type. Read a counted table
only after proving `count <= remaining / sizeof(record)`. Use exact equality
when selecting by stride; a truncated table can otherwise masquerade as another
version. No sample decoding, directory scanning, tempo decisions or allocation
is part of this layer.

## Layout and evidence index

**Standard:** [RIFFMCI](https://www.mmsp.ece.mcgill.ca/Documents/AudioFormats/WAVE/Docs/riffmci.pdf),
[RIFFNEW (inst, smpl)](https://www.mmsp.ece.mcgill.ca/Documents/AudioFormats/WAVE/Docs/RIFFNEW.pdf),
[WAVEFORMATEXTENSIBLE](https://learn.microsoft.com/en-us/windows/win32/api/mmreg/ns-mmreg-waveformatextensible),
[EBU Tech 3285](https://tech.ebu.ch/docs/tech/tech3285.pdf),
[AIFF 1.3](https://www.mmsp.ece.mcgill.ca/Documents/AudioFormats/AIFF/Docs/AIFF-1.3.pdf),
[AIFF-C](https://www.mmsp.ece.mcgill.ca/Documents/AudioFormats/AIFF/Docs/AIFF-C.9.26.91.pdf).
Checked against [WAVRef](https://wavref.til.cafe/chunk/), [ExifTool](https://exiftool.org/TagNames/RIFF.html),
[FFmpeg WAVE](https://github.com/FFmpeg/FFmpeg/blob/master/libavformat/wavdec.c),
[AIFF](https://github.com/FFmpeg/FFmpeg/blob/master/libavformat/aiffdec.c),
[dr_wav](https://github.com/mackron/dr_libs/blob/master/dr_wav.h) and
[libsndfile](https://github.com/libsndfile/libsndfile/tree/master/src).

In the FourCCs below, `␠` denotes a literal ASCII space (0x20).

| Chunk | Fixed prefix / repeated unit (bytes) | Notes |
|---|---|---|
| `RIFF`, `LIST`, `FORM` | 12 / 8 | Container header includes type; children have only FourCC and size. |
| `fmt␠`, `fact`, `data` | 16/18/20/40, 4, none | The observed 20 is PCM with four extra zero bytes (4,573 files), not necessarily a meaningful extension. `data` need not be last. |
| `cue␠`, `plst` | 4 / 24, 4 / 12 | Positions and sample offsets are distinct. |
| `LIST/adtl` | `labl`/`note` 4, `ltxt` 20, `file` 8 | Cue IDs correlate records. Some authors include two terminal NULs. |
| `inst`, `smpl` | 7 or 8, 36 / 24 | 8 counts a pad. `smpl` last frame **inclusive**. Only 84-byte 1-loop records with declared 48, available 24 tail bytes get the observed recovery. |
| `bext`, `DISP` | 602 (v0, v1, v2), 4 | Optional coding history; clipboard payload after its format. |
| `COMM`, `FVER`, `SSND` | 18 or 23+name, 4, 8 | Respect `SSND.offset`; samples do not necessarily start immediately. |
| `MARK`, `COMT`, `INST` | 2 / 7+name, 2 / 8+text, 20 | Pascal name includes a length byte when computing parity. Loop endpoints are marker IDs referring to boundaries **between** frames. |

**Reader-supported, not standardized:**

* `acid` 24: [JUCE](https://github.com/juce-framework/JUCE/blob/2c30378c68f3a28774cb91b27bd2321992767d96/modules/juce_audio_formats/codecs/juce_WavAudioFormat.cpp#L841-L900)
  and dr_wav. One-shot bit 0, root valid bit 1, stretch bit 2, disk bit 3,
  ACIDizer bit 4. The two meter words are not reliable beat-unit conversions.
* `strc`: [Silver](https://github.com/janusmiracle/silver/blob/c844cd3d0f2a4def725e502a229648e5340f0465/silver/audio/wave/wave.py#L1278-L1325)
  corroborates the 28 + N × 32 (`IIQQII`) layout. Of 6,042 tables, 5,912
  match that exactly, 63 have extra bytes and 67 use the observed 24-byte
  record (only one verified position, at +4). Do not read the trailer as rows.
* `basc`: [JUCE](https://github.com/juce-framework/JUCE/blob/2c30378c68f3a28774cb91b27bd2321992767d96/modules/juce_audio_formats/codecs/juce_AiffAudioFormat.cpp#L139-L211)
  interprets type 2 as one-shot, [libsndfile](https://github.com/libsndfile/libsndfile/blob/9d22c2a71d06a2d23c6c2e1bf55a4b806368f25a/src/aiff.c#L165-L169)
  uses 1. Keep the raw value. A 16-byte common prefix, optional type and
  variable tail: [82 bytes reported externally](https://github.com/Creme74/AppleLoopEditor/blob/adba4a2c734fb6791685f0c9a4e263d9ebf438fe/AppleLoopEditor/Engine/BascChunk.swift), 84 locally.
* `cate`: [independent parser](https://github.com/Creme74/AppleLoopEditor/blob/adba4a2c734fb6791685f0c9a4e263d9ebf438fe/AppleLoopEditor/Engine/CateChunk.swift).
  All 4,170 have a 222-byte prefix plus 50 bytes per descriptor. This is
  **not** the Apple CAF `uuid` or `mark` layout.
* `LGWV`: [Logic writer tests](https://github.com/jonkubis/LogicProFormatWriter/blob/9935ca88a3fad4c4232eb9dd755149e9cc9b9b65/test_lgwv.py#L63-L75).
  `8 + 2 * ceil(frames/256)` matched 1,756/1,757 WAVs and 318/318 AIFFs.
  One WAV had 156 extra bytes. The checksum algorithm and validity relative
  to today's PCM are unverified. No automatic waveform substitution.
* `AFAn`, `AFmd`: [typedstream header](https://github.com/dgelessus/python-typedstream/blob/master/src/typedstream/stream.py),
  then variable archived objects; no assumed fixed dictionary layout.
* `iXML`: [Gallery](https://www.gallery.co.uk/ixml/iXML_chunk.html) specifies
  text, **not** a binary record. The Steinberg `ATTR` names are observations.
* `dpas`: the [Mac alias v2 prefix](https://github.com/al45tair/mac_alias/blob/master/src/mac_alias/alias.py#L324)
  matches the two examples. No alias resolution.

**Corpus observations, not format guarantees:** `str2` 20; `bmrk` 4 + N × 52
(only the first position is validated as a source frame); `dtbt` 4 + N × 12
(records not always sorted); `tlst` 4 + N × 24; `CDif` 68; `trns` 76 + N × 24;
`coll` 104; `LGBM` 1024 + N × 36, count BE at +8 even in RIFF. `regn` contains
a repeated `umid` prefix in all 55 examples. `minf`, `elm1`, `SAUR`, `chrp`,
`muma`, `mudp`, `SMED`, `dprn`, `dpte`: only observed bytes, sizes or leading
fields are recorded. No unstated meaning for a float or word; a position pair
is **not** a verified warp map.

**Generic payload views:** `LIST/INFO` (all IDs, including nonstandard names),
`NAME`, `AUTH`, `ANNO`, `(c)␠`, `iXML`, audio, `JUNK`, `junk`, `PAD␠` and `FLLR`
need no extra fixed struct. Isolated anomalous IDs (`ytme`, `LIPP`, `dtbp`,
`bmRk`, `stb#`, `dtB\x04`, `@\0\0\0`, `\0\0\0\0`) remain opaque. FourCCs are
case-sensitive. Never silently reinterpret these as their nearest known name.
