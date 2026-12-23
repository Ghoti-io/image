@page api_options API options
<a id="md_documentation_2api-options"></a>
<a id="md_libs_2image_2documentation_2api-options"></a>


This page documents the main option structures and enumerations used by the codec load, save, and decode APIs. Header-level documentation is generated from the source; here we summarize behavior and cross-references.

Options belonging to an *operation* rather than to a codec are documented with
that operation. `GIMG_Resize_Options`, `GIMG_Resample_Filter` and
`GIMG_Resample_Space` are in [Geometry: cropping, resizing and compositing](modules/geometry.md), which also says which filter answers which
question and why the default does not change with the scale.

<a id="api_options_struct_header"></a>
## Initialising options and limits

Every options or limits struct a caller fills in and hands to the library -
**GIMG_Limits**, **GIMG_Load_Options**, **GIMG_Decode_Options**,
**GIMG_Save_Options**, **GIMG_Save_Report**, **GIMG_Resize_Options**,
**GIMG_Color_Transform_Options** and **GIMG_Quantize_Options** - and the two
the library writes into or calls through for the caller, **GIMG_Diagnostics**
and **GIMG_Stream_Callbacks**, begins with a header of two fields,
`struct_size` and `struct_magic`, and only the struct's initialiser writes
them:

```c
GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;   /* a declaration, static storage included */
opts.jpeg_quality = 90;

GIMG_Decode_Options dec;
gimg_decode_options_default(&dec);                 /* a struct that already exists */
```

Each type has both forms (`GIMG_LIMITS_INIT` and `gimg_limits_default()`,
`GIMG_DIAGNOSTICS_INIT` and `gimg_diagnostics_default()`,
`GIMG_STREAM_CALLBACKS_INIT` and `gimg_stream_callbacks_default()`, and so on),
except **GIMG_Color_Transform_Options**, whose default destination is
the colour library's and only a call can fill in:
`gimg_color_transform_options_default()` or
`gimg_color_transform_options_srgb()`. Every field past the header starts at
zero, which is each field's default.

**A struct made any other way is refused.** Every call that reads one of these
structs - `gimg_doc_load()` (its options and its diagnostics),
`gimg_item_decode()` and `gimg_item_ensure_decoded()` (the options and the
diagnostics they point to), `gimg_doc_save()` (its options, its report and the
report's diagnostics), `gimg_diagnostics_append()`, `gimg_stream_create_callbacks()`,
the operations that take options, and every `_with_limits` call - checks the
header first, and the `limits` an options struct points to as well, and returns
`GIMG_ERR_INVALID`
having done nothing else when it is not the header its initialiser writes: no
other field read, nothing allocated, no stream touched, no output written
(a refused report keeps what the caller left in it). So a struct left
uninitialised, zeroed by hand (`= {0}`, `memset`) or filled in field by field
is refused, rather than having stack garbage read as a pointer, an allocator
or a policy. Until 2026-11 a zeroed struct was the documented way to ask for
the defaults, and a struct that was not zeroed was silently misread; a
diagnostics list or a callbacks struct that was not zeroed was appended to
through, or called through, whatever its pointers held.
`gimg_diagnostics_clear()` and `gimg_diagnostics_destroy()` leave a list their
initialiser did not make untouched, since its pointers cannot be trusted to
free.

**Why a size and a magic.** The magic, a constant per type, is what makes a
garbage struct detectable: stack contents that happen to spell it are not
plausible. The size, the caller's `sizeof` at the time it was compiled, is what
lets a struct grow without breaking a program built against an older header,
which is the reason Win32's `cbSize` and the Linux kernel's extensible structs
carry one. A field is only ever appended. A later library accepts each earlier
layout's size, reads the fields that layout has and takes the default for the
rest, so it never reads past the caller's struct; a size larger than any layout
it knows (a program built against a newer header than the library it runs
with) is refused. The initialiser functions take the caller's size too - the
`gimg_..._default()` macros pass `sizeof *(p)` to the exported
`gimg_..._init(p, size)` - so a library newer than its caller never writes past
the caller's struct, and given a size it does not know an initialiser zeroes
only the two header fields, leaving a struct that is refused where it is used.
Until the library's first release each struct has one layout.

In C the `_INIT` macros are designated initialisers; in C++ they are a constant
expression (the struct value-initialised, then its header), so that neither
form leaves a field for `-Wmissing-field-initializers` to report.

## Probe and codec dispatch

- **GIMG_Probe_Result** — Filled by `gimg_probe()`. Contains `format_name` (e.g. `"png"`) and `confidence` (0–100). Used to select the codec for `gimg_doc_load()` or to report format detection. **Lifetime:** `format_name` is valid only until the next call that mutates the codec registry (e.g. `gimg_codec_register()`). Do not store the pointer long-term; copy the string if you need to keep it.
- **GIMG_Codec** — Opaque codec descriptor. Create stubs with `gimg_codec_create_stub()` or `gimg_codec_create_stub_with_allocator()`, register with `gimg_codec_register()`. Look up by name with `gimg_codec_by_name()`. **Ownership:** a stub is the caller's until `gimg_codec_register()` returns `GIMG_OK`, and the registry then holds it for the life of the process. A stub never registered, or whose registration failed (a name already taken, `GIMG_ERR_OOM`), stays the caller's and is freed with `gimg_codec_destroy()`; that call leaves a registered codec alone, since its pointer may be in use elsewhere.

<a id="api_options_codec_capabilities"></a>
### Codec capabilities (GIMG_CAP_*)

Codec capability bits (see `ghoti.io/image/codec.h`) form a bitmask returned by `gimg_codec_capabilities()`. They indicate what a codec supports so callers can check before using load/save/decode or format-specific options.

| Bit | Meaning |
|-----|---------|
| **GIMG_CAP_READ** | Codec can load documents (probe + load). |
| **GIMG_CAP_WRITE** | Codec can save documents. |
| **GIMG_CAP_ANIMATION** | Format supports multiple frames (e.g. APNG); document may have multiple items with frame timing. |
| **GIMG_CAP_PALETTE** | Codec supports palette/indexed color. |
| **GIMG_CAP_ICC** | Codec supports ICC profile (e.g. iCCP in PNG, APP2 in JPEG, `PROFILE_EMBEDDED` in a BMP V5 header). |
| **GIMG_CAP_16BPC** | Codec supports 16-bit-per-channel samples. |
| **GIMG_CAP_CMYK** | Codec supports four ink channels (`GIMG_PIXEL_CMYK8`). |

What the registered codecs declare:

| Codec | READ | WRITE | ANIMATION | PALETTE | ICC | 16BPC | CMYK |
|---|---|---|---|---|---|---|---|
| PNG | yes | yes | yes (APNG) | yes | yes | yes | no |
| JPEG | yes | yes | no | no | yes | yes | yes |
| BMP | yes | yes | no | yes | yes | no | no |
| GIF | yes | yes | yes | yes | no | no | no |
| TIFF | yes | yes | no | yes | no | yes | yes |
| ICO / CUR | yes | yes | no | no | no | no | no |
| WebP | yes | yes (VP8L, VP8) | yes | no | yes | no | no |

BMP's absences are the format's, not the codec's: a BMP holds one image, its
samples are a byte at most - a deeper raster is restated at 8 bits rather than
refused - and its writer reports `GIMG_ERR_UNSUPPORTED` for a CMYK raster
rather than reinterpreting four ink channels as colour. JPEG has no palette:
T.81 describes none. WebP write is VP8L by default and VP8 when asked; a lossy picture with alpha also writes an `ALPH` chunk. A document of several items is written as an animation; each frame is the rectangle that differs from the canvas already showing.

<a id="api_options_values"></a>
## Every option value is one its field defines

**A value outside a field's defined set or documented range is refused with
`GIMG_ERR_INVALID`, and no value is clamped.** This holds for every field of
**GIMG_Load_Options**, **GIMG_Decode_Options** and **GIMG_Save_Options**, for
every format, and it is checked before the call does anything else:

| Call | What a value out of range does |
|------|--------------------------------|
| `gimg_doc_load()` | `GIMG_ERR_INVALID` before a byte is read: no document, nothing appended to the diagnostics. |
| `gimg_item_decode()`, `gimg_item_ensure_decoded()` | `GIMG_ERR_INVALID` before anything is decoded: no raster, nothing appended to the options' diagnostics. |
| `gimg_doc_save()` | `GIMG_ERR_INVALID` before any writer runs, with nothing written and one `GIMG_DIAG_ERROR` in `GIMG_Save_Report.diagnostics` whose sentence names the field and says what it holds (see [Why a save was refused](#api_options_save_refusals)); `codec_name` is the format the save was to. |

**Refuse, not clamp, and why.** A value past a field's range is a caller's
misunderstanding - a quality on a 0-255 scale, a flag set to a count, an enum
from a newer header - and the file a clamp writes is not the one the caller
asked for, with nothing to say so. So the rule is one rule: nothing is clamped
anywhere, and no field is read as its nearest valid value. Until 2026-11 the
writers each decided, and they did not agree: TIFF refused a compression above
3 with `GIMG_ERR_UNSUPPORTED`, PNG wrote an interlace of 2 as Adam7, BMP wrote
a wrapper of 3 as PNG, GIF read a threshold above 255 as "every partly
transparent pixel becomes transparent", JPEG clamped a quality of 150 to 100
and read a chroma subsampling of 3 as 4:2:0, and WebP clamped an effort of 10
to 9. A header that once said a value was clamped would be the exception to
name here; none does.

**For every format.** "Ignored for non-PNG" in a field's description means
that a valid value does not change another format's file, not that the field
goes unread: `png_interlaced` 2 is refused by a JPEG save too, and
`jpeg_cmyk_transform` 1 for a gray raster. The same options are then valid or
not whichever writer they are handed to. A progressive scan script
(`jpeg_progressive_config`) is checked whenever `jpeg_progressive` is 1.

**What stays the writer's.** A value a field defines that one writer cannot
honour - for this raster (a CMYK raster as PNG, a 16-bit raster in a
hierarchical JPEG), or together with another defined value (`bmp_top_down`
with `GIMG_BMP_RLE_AUTO`) - is that writer's refusal, `GIMG_ERR_UNSUPPORTED`
unless its field says otherwise, and still writes nothing and says why.

**A flag is 0 or 1.** Every field described as a yes-or-no choice
(`jpeg_progressive`, `bmp_top_down`, `webp_exact`, `tiff_big_endian`, ...)
accepts 0 and 1 only; 2 is not a stronger yes.

**The operations' options too.** **GIMG_Resize_Options** (a `filter` or
`space` past its enum), **GIMG_Quantize_Options** (`max_colors` above 256, a
`method` or `dither` past its enum), **GIMG_Color_Transform_Options** (an
`intent` past `GCOL_INTENT_COUNT`, a `flags` bit libs/color does not define),
and the arguments of the same kind - `gimg_ops_palette_from_raster()`'s
`max_colors`, `gimg_ops_palette_apply()`'s palette `count` and `dither` - are
`GIMG_ERR_INVALID` before anything is read. Until 2026-11 these were
`GIMG_ERR_UNSUPPORTED` (resize), `GIMG_ERR_INTERNAL` (quantize, apply) or,
for a `max_colors` above 256, read as 256.

**`_reserved` is zero.** Every struct a caller fills - the load, decode and
save options, **GIMG_Limits**, **GIMG_Pixel_Format**, **GIMG_Palette**, the
resize, quantize and colour-transform options, and the **GCOL_Color_Info** a
caller hands this library (the transform's `dest`, and
`gimg_raster_set_color_info()`'s) - has a `_reserved` array that is the room a
later field takes. A byte set there is a field this build does not have, set
by a caller who expected it to mean something, so it is `GIMG_ERR_INVALID` at
the entry point that takes the struct, before anything is read (a save also
puts a `GIMG_DIAG_ERROR` naming it in its report). The initialisers -
`GIMG_*_INIT`, `gimg_*_init()`, `gimg_*_default()`,
`gcol_color_info_default()`, the built-in pixel formats,
`gimg_pixel_format_multichannel()` and the palette builders - zero it. Until
2026-11-30 it was not read. What the library writes and the caller only reads
(**GIMG_Diagnostic**, **GIMG_Save_Report**, **GIMG_Probe_Result**) is not
judged.

**Not checked:** the fields whose every value is defined - `jpeg_restart_interval`,
`gif_loop_count`, `tiff_rows_per_strip` (a count at least a page's height
writes the page as one strip), the pointers and the limits (whose header is
checked, [Initialising options and limits](#api_options_struct_header)).

## Load options

**GIMG_Load_Options** (see `ghoti.io/image/codec.h`):

| Field        | Description |
|-------------|-------------|
| `struct_size`, `struct_magic` | The header; set by `GIMG_LOAD_OPTIONS_INIT` or `gimg_load_options_default()` (see [Initialising options and limits](#api_options_struct_header)). |
| `limits`    | Pointer to **GIMG_Limits**; `NULL` = the library's defaults, which are finite. Enforced during load and decode (chunk size, decoded pixels, frame count). |
| `strict` | `0` (default): recover from the load-time damage and the valid content this library cannot hold listed in [What a decode or a load recovers from](#api_options_decode_diagnostics) and succeed, appending a warning for each to the diagnostics passed to `gimg_doc_load()`. `1`: refuse the load with no document and the result the recovery's cause names - `GIMG_ERR_CORRUPT` when the file is damaged anywhere, otherwise `GIMG_ERR_UNSUPPORTED` for a valid file the model cannot hold (or `GIMG_ERR_LIMIT` for a part past a limit's default) - leaving one `GIMG_DIAG_ERROR` that names the first damage, or the first recovery when there is none. Any other value is `GIMG_ERR_INVALID`. The same values and refusal as `GIMG_Decode_Options.strict`, and independent of it (see below). |
| `jpeg_tables` | For JPEG: tables to install before reading an abbreviated stream (T.81 B.4). Ignored by other codecs. |
| `bmp_rgb32_alpha` | For BMP: what the undefined fourth byte of a 32-bit `BI_RGB` pixel means. `GIMG_BMP_RGB32_ALPHA_IGNORE` (0, default) decodes such an image opaque; `GIMG_BMP_RGB32_ALPHA_HEURISTIC` (1) reads the byte as alpha when any pixel sets it. A file that *declares* its alpha is unaffected either way. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored by other codecs. |
| `tiff_narrowing` | For TIFF: how a sample of 17 to 32 bits becomes a code of the sixteen-bit raster it is read into. `GIMG_TIFF_NARROW_ROUND` (0, default) takes the code nearest the fraction v / (2^n - 1) the sample states, as TIFF 6.0 defines a sample and as narrower samples are widened; `GIMG_TIFF_NARROW_TRUNCATE` (1) takes the code at or below it, which is ImageMagick's reading of these depths (the two references disagree, so both are offered). Depths of sixteen bits and fewer are not affected. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored by other codecs. Until 2026-11-30 truncation was the only reading. |
| `webp_late_alph` | For WebP: what becomes of an `ALPH` chunk after the `VP8 ` bitstream it would be the alpha of, which RFC 9649 section 2.7's order does not allow (damage, reported under either value, and refused by a strict load). `GIMG_WEBP_LATE_ALPH_IGNORE` (0, default) ignores it, as dwebp does; `GIMG_WEBP_LATE_ALPH_APPLY` (1) applies it in a still image whose VP8X declares alpha, which is image-rs's reading (the two references disagree there, so both are offered). In a frame, in the simple format and under a VP8X without the alpha flag every reference that reads the file ignores it, and so does this under either value. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored by other codecs. Until 2026-11-30 such an ALPH was applied everywhere, without a report. |
| `jpeg_duplicate_jfif` | For JPEG: which of several JFIF APP0 segments is the document's. JFIF has one, so a second is damage under either value (reported, refused by a strict load), and every one is kept as a raw block, the document's first and the rest behind it in file order (`gimg_meta_raw_get_at()`). No specification says which a reader takes, and the readers that choose agree: `GIMG_JPEG_DUPLICATE_JFIF_LAST` (0, default) takes the last, which is what djpeg, Pillow and ImageMagick read (ExifTool lists every one); `GIMG_JPEG_DUPLICATE_JFIF_FIRST` (1) takes the first. The document's gives the density and the JFIF thumbnail. A second Exif APP1 is not affected: the first is the document's, as Pillow and ImageMagick read it. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored by other codecs. Until 2026-11-30 a later JFIF APP0 replaced the earlier without a report. |
| `jpeg_app_after_scan` | For JPEG: what becomes of a JFIF APP0 or Exif APP1 after a scan. Both specifications put theirs directly after SOI, so one after any segment that is not an APP segment is damage (reported, refused by a strict load); before the first scan every reader reads it, and so does this under either value. After a scan the readers part: djpeg and ExifTool read a JFIF one, ExifTool and ImageMagick an Exif one, Pillow neither. `GIMG_JPEG_APP_AFTER_SCAN_READ` (0, default) reads it; `GIMG_JPEG_APP_AFTER_SCAN_IGNORE` (1) leaves it out, as Pillow does. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored by other codecs. Until 2026-11-30 it was read without a report. |
| `png_duplicate_chunk` | For PNG: which of two copies of a chunk PNG 5.6 allows once is used. A second is damage under either value (reported, refused by a strict load), the other copy is not kept and a save writes one. `GIMG_PNG_DUPLICATE_CHUNK_FIRST` (0, default) takes the first, as libpng and image-rs do; `GIMG_PNG_DUPLICATE_CHUNK_LAST` (1) the last, as Pillow does. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored by other codecs. See [PNG](formats/png.md), "Chunks repeated or out of order". |
| `png_misplaced_chunk` | For PNG: what becomes of a chunk outside the place PNG 5.6 gives it. Damage under either value. `GIMG_PNG_MISPLACED_CHUNK_IGNORE` (0, default) ignores it and a save does not write it (libpng); `GIMG_PNG_MISPLACED_CHUNK_APPLY` (1) reads it and a save writes it in its place (Pillow). An eXIf after IDAT is read under both. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored by other codecs. Until 2026-11-30 it was read without a report. |
| `png_apng_errors` | For PNG: how far an APNG with an error in its animation's chunks is read. Every such error is damage (reported, refused by a strict load). `GIMG_PNG_APNG_ERRORS_STATIC` (0, default) reads the static image (PNG 13.1); `GIMG_PNG_APNG_ERRORS_IGNORE_EXTRA` (1) is as 0 but plays the declared count when there are more frames, as Pillow and image-rs do; `GIMG_PNG_APNG_ERRORS_PLAY` (2) plays what can be played, as ffmpeg does. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored by other codecs. See [PNG](formats/png.md). |
| `png_bad_data` | For PNG: image data that does not decode. The load inflates every APNG frame's data to find it. Damage under every value. Rows that are all there under a wrong or missing Adler-32 are not such data: they are read, as damage, under every value (Chrome, image-rs). `GIMG_PNG_BAD_DATA_STATIC` (0, default): an APNG with such a frame is read as its static image (PNG 13.1), and a still image's decode fails. `GIMG_PNG_BAD_DATA_SKIP` (1) leaves the frame out, as ffmpeg does, and with it a frame whose Adler-32 is wrong under all its rows. `GIMG_PNG_BAD_DATA_READ` (2) reads the rows the data gives, in a still image too, the missing rows zero samples (Pillow, ffmpeg). Data that only goes on past the image is ignored under every value. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored by other codecs. |
| `ico_png_orientation` | For ICO and CUR: whether the orientation a PNG entry's eXIf states is applied. No specification says and the readers differ. `GIMG_ICO_PNG_ORIENTATION_IGNORE` (0, default) decodes the entry as stored (Pillow, Chrome); `GIMG_ICO_PNG_ORIENTATION_APPLY` (1) turns it, a quarter turn swapping width and height (ImageMagick with `-auto-orient`; Firefox for a half turn). Any other value is `GIMG_ERR_INVALID`, for every format. Ignored by other codecs. See [ICO](formats/ico.md). |
| `icc_resolver` | Called when a file names an ICC profile rather than carrying one - BMP's `PROFILE_LINKED` is the case. The library never opens the path itself; it hands the path over and takes bytes back, so the decision sits with the code that knows where the image came from. Return `GIMG_OK` with the bytes to attach them, or anything else to leave the image untagged, which is not an error. The bytes are copied before the call returns. Unset (the default) means no profile is resolved and the path is reported as `GCOL_Color_Info.icc_linked_path`. |
| `icc_resolver_user` | Passed to `icc_resolver` untouched. |
| `_reserved` | Reserved; zero. Any other byte is `GIMG_ERR_INVALID` ([Every option value is one its field defines](#api_options_values)). |

A file held inside another is loaded with the caller's options: a BMP's
`BI_PNG` or `BI_JPEG` stream and an OS/2 array's entries at the load, an
icon's payloads at their decode (and at the load when it is strict or has an
`icc_resolver`; see [ICO and CUR](formats/ico.md)). A TIFF's JPEG strips and
tiles are coded data of the page, not files: they are decoded under the decode
options (`strict`, `jpeg_chroma_upsampling`,
`jpeg_zero_fill_truncated_scans`, `jpeg_hierarchical_unclamped`) and the
load's limits.

Used by `gimg_doc_load()`.

## Save options

**GIMG_Save_Options** (see `ghoti.io/image/codec.h`):

Every field below is read and honoured, and holds one of the values given for
it or the save is refused with `GIMG_ERR_INVALID` for every format (see
[Every option value is one its field defines](#api_options_values)). The one-line summaries here are a reference;
`codec.h` carries the full reasoning for each, and the format pages say what a
given option costs in a real file.

| Field | Description |
|-------|-------------|
| `struct_size`, `struct_magic` | The header; set by `GIMG_SAVE_OPTIONS_INIT` or `gimg_save_options_default()` (see [Initialising options and limits](#api_options_struct_header)). |
| `metadata_policy` | **GIMG_Meta_Policy** — which metadata to write (see [Metadata policy](#api_options_meta_policy)). |
| `png_interlaced` | For PNG: `0` = non-interlaced (default), `1` = Adam7 interlaced. |
| `jpeg_quality` | For JPEG: `1`–`100` (100 = finest). `0` = unspecified, codec default (85). 101 and above are `GIMG_ERR_INVALID` (they were clamped to 100 until 2026-11). Ignored by a lossless frame, which reconstructs exactly. Ignored by other codecs. |
| `exif_thumbnail_format` | IFD1 thumbnail compression: `0` = default (6), or `1` (uncompressed) or `6` (JPEG), the two Exif 2.3 defines for IFD1 (4.6.5). `7`, TIFF TechNote 2's JPEG, is `GIMG_ERR_INVALID`: Exif does not define it for a thumbnail, and ExifTool's `-validate` calls such an IFD1 invalid, so the writer does not make one. A file's own Compression 7 thumbnail is read, as damage, and written back as Compression 6 even untouched (from its own JPEG data where that can be made one complete stream - joined to JPEGTables, with the Huffman tables it was read with supplied, its strips joined at restart markers - so no coefficient changes; else re-encoded), with a "Thumbnail form changed" warning in the save report ([What a save could not carry](#api_options_save_loss)). Until 2026-11-30 `7` was written, `GIMG_EXIF_THUMB_FORMAT_TIFF_JPEG` named it, and an untouched Compression 7 thumbnail went back as it came. A loaded JPEG's own Exif thumbnail, unchanged, is written as it came unless this or `exif_thumbnail_quality` is set (see [JPEG](formats/jpeg.md), Saving thumbnails). |
| `exif_thumbnail_quality` | Thumbnail JPEG quality `1`–`100` when the format is 6; `0` = default (85). |

**JPEG.** Ignored by other codecs.

| Field | Description |
|-------|-------------|
| `jpeg_chroma_subsampling` | `GIMG_JPEG_CHROMA_420` (default), `GIMG_JPEG_CHROMA_422`, `GIMG_JPEG_CHROMA_444`. Ignored by a lossless or hierarchical frame, and by a raw CMYK frame, which has no chrominance. |
| `jpeg_fdct_method` | `GIMG_JPEG_FDCT_LOEFFLER` (0, default) = libjpeg-compatible Loeffler integer DCT, for an exact match against it; `GIMG_JPEG_FDCT_REF` (1) = float reference implementation. |
| `jpeg_quant_method` | `GIMG_JPEG_QUANT_RECIP` (0, default) = reciprocal-based, matching libjpeg; `GIMG_JPEG_QUANT_DIV` (1) = integer division. |
| `jpeg_progressive` | `0` = baseline (default), `1` = progressive (Annex G). |
| `jpeg_progressive_config` | When `jpeg_progressive` is 1: `NULL` or `scan_count` 0 = default progression (DC + AC scan(s)); otherwise a **GIMG_JPEG_Progressive_Config** giving a custom scan script. Ignored for baseline. |
| `jpeg_restart_interval` | Restart interval in MCUs; `0` = none. Non-zero writes a DRI segment and injects RST0–RST7 every N MCUs. In a non-interleaved scan an MCU is a single block (A.2.3), so that is what N counts. |
| `jpeg_precision` | Output precision. `0` = derive from the raster; `8` or `12` = write at that precision; `16` for a lossless frame. Table B.2 allows no other value in a DCT frame, so `16` there returns `GIMG_ERR_UNSUPPORTED` and a 16-bit raster is written at 12-bit when this is `0`. Any value but 0, 8, 12 and 16 is `GIMG_ERR_INVALID`. A differing raster depth is converted by the library (`gimg_ops_convert_bit_depth`). |
| `jpeg_arithmetic` | `1` writes arithmetic entropy coding (Annex D) — SOF9/SOF10, a DAC segment and no DHT — instead of Huffman. Both are normative; arithmetic is a few per cent smaller and understood by far fewer decoders, so Huffman stays the default. |
| `jpeg_lossless_predictor` | `0` (default) writes a DCT frame; `1`–`7` write a lossless frame (Annex H, SOF3) with that predictor from Table H.1. Reconstruction is exact, so `jpeg_quality` and `jpeg_chroma_subsampling` have no meaning; colour is stored as RGB because the YCbCr conversion is not reversible. Precision follows the raster (8, 12 or 16). |
| `jpeg_hierarchical_levels` | `0` (default) writes one frame; *n*, up to 31, writes a hierarchical sequence (Annex J) with *n* resolution doublings. Sampling is 4:4:4 throughout and the raster must be 8-bit. Combines with `jpeg_arithmetic`. |
| `jpeg_non_interleaved` | `1` writes a sequential frame as one non-interleaved scan per component (A.2.3) rather than one interleaved scan (A.2.2). Same blocks, same picture, different order — a decoder wanting only luminance can stop after the first scan. Refused with `jpeg_progressive`, a lossless frame, or `jpeg_hierarchical_levels`. |
| `jpeg_cmyk_transform` | Adobe APP14 transform for a four-component raster. `0` (default) writes CMYK unchanged, so a CMYK JPEG survives a load and save; `2` writes YCCK. Only 0 and 2 are defined: anything else is `GIMG_ERR_INVALID` whatever the raster and the format. A defined value changes nothing unless the raster is `GIMG_PIXEL_CMYK8` and the format JPEG. Until 2026-11 this said an invalid value was ignored unless the raster was CMYK8, while the writer refused it for every raster (`GIMG_ERR_UNSUPPORTED`). |
| `jpeg_abbreviated` | `0` (default) writes a complete file. `1` writes the frame with its tables left out (B.4), read back by passing `GIMG_Load_Options.jpeg_tables`. `2` writes the tables alone, with no frame — the raster is read only for its shape. Refused with `jpeg_hierarchical_levels` and with a lossless frame. |

**PNG.** Ignored by other codecs.

| Field | Description |
|-------|-------------|
| `png_filter` | Row filter (11.2.4). `GIMG_PNG_FILTER_ADAPTIVE` (0, default) chooses per row by the heuristic PNG 12.8 recommends; the other values force one filter on every row, which is mainly useful for testing that each of the five reconstructs. |
| `png_palette` | Whether the writer may build a palette for a raster that did not arrive with one (colour type 3). `GIMG_PNG_PALETTE_AUTO` (0, default) builds one when the image has at most 256 distinct colours and the palette form is smaller — a lossless choice, not quantization. `GIMG_PNG_PALETTE_NEVER` refuses to build one; a frame that *arrived* as a palette image is still written back as one either way. |

**BMP.** Ignored by other codecs.

| Field | Description |
|-------|-------------|
| `bmp_palette` | Whether the writer may store an image through a palette. `GIMG_BMP_PALETTE_AUTO` (0, default) writes an indexed bitmap when the image is fully opaque, has at most 256 distinct colours, and the indexed form is the smaller file — at the smallest depth that holds the indices, 1, 4 or 8 bits. Unlike PNG's, which form is smaller is arithmetic rather than a measurement, so both need not be written to find out. `GIMG_BMP_PALETTE_NEVER` always writes 24- or 32-bit colour. Transparency rules the palette out whatever the colour count: a BMP palette has no alpha. |
| `bmp_rle` | For BMP: `GIMG_BMP_RLE_NEVER` (0, default) writes plain rows. `GIMG_BMP_RLE_AUTO` writes `BI_RLE8` or `BI_RLE4` - whichever matches the depth chosen - when the encoded rows come out smaller than the plain ones, which is measured rather than assumed. RLE24 needs `bmp_allow_rle24` as well. Refused together with `bmp_top_down`. Ignored by other codecs. |
| `bmp_allow_2bit` | For BMP: 0 (default) uses 1, 4 or 8 bits for an indexed image. 1 also allows 2, which holds up to four colours. 2 bits per pixel is a Windows CE addition: Pillow refuses such a file outright, so it is never chosen unless the caller says they can read it back. Ignored by other codecs. |
| `bmp_allow_rle24` | For BMP: 0 (default) never writes the OS/2 RLE24 encoding. 1 allows a true-colour image to be written as an OS/2 bitmap with RLE24 when that is smaller. The header changes vocabulary with it - compression 4 means RLE24 in a `BITMAPCOREHEADER2` and `BI_JPEG` in a Windows header - so this is not a side effect but the whole of what the option means. Requires `bmp_rle` to be `GIMG_BMP_RLE_AUTO`. Ignored by other codecs. |
| `bmp_allow_huffman` | For BMP: 0 (default) never writes the OS/2 Huffman 1D encoding. 1 allows a two-colour image to be written that way when the encoded stream is smaller than the packed rows. Like RLE24 it lives only in an OS/2 header - compression 3 there is CCITT Group 3 coding, where a Windows reader sees `BI_BITFIELDS` - and of the decoders reachable here only bmplib reads one. Requires `bmp_rle` to be `GIMG_BMP_RLE_AUTO`. Ignored by other codecs. |
| `bmp_wrapper` | For BMP: `GIMG_BMP_WRAPPER_NONE` (0, default) writes pixels. `GIMG_BMP_WRAPPER_JPEG` and `GIMG_BMP_WRAPPER_PNG` write that format's whole stream as the pixel data, with `biCompression` saying which and `biBitCount` zero because the payload states its own depth. The payload is produced by this library's codec for that format at its defaults, so that codec's save options do not reach it. Most readers refuse these files; they were meant for spooling to printers, not interchange. Ignored by other codecs. |
| `bmp_top_down` | `0` (default) writes rows bottom-up with a positive `biHeight`, the layout every reader handles. `1` writes them top-down with a negative `biHeight`, legal from `BITMAPINFOHEADER` onwards and what a caller wants when something downstream reads the file as a memory-mapped framebuffer. Refused together with `GIMG_BMP_RLE_AUTO`: the format does not allow compression and top-down rows together. |
| `tiff_compression` | `GIMG_TIFF_COMPRESS_NONE` (`0`, default) stores the strips, which is the format's own default and what a caller who chose TIFF for an uncompressed archive master expects. `PACKBITS` (`1`), `LZW` (`2`) and `DEFLATE` (`3`) are lossless and one option away. PackBits can *expand* photographic data - that is the method, not a defect. |
| `tiff_predictor` | `0` and `1` both mean no differencing. `2` subtracts each sample from the one a pixel to its left, which usually shrinks a photograph markedly under LZW or Deflate, and is written with `LZW` and `DEFLATE` only: TIFF readers undo it under those two and ignore it under any other compression (TIFF 6.0 section 14 ties it to LZW; libtiff 4.7.0, measured, applies it under LZW and Deflate), so with `NONE` or `PACKBITS` the save is refused with `GIMG_ERR_UNSUPPORTED` and one `GIMG_DIAG_ERROR` in the save report rather than written as a file that reads back as its differences. A value above `2` is `GIMG_ERR_INVALID`. |
| `tiff_big_endian` | `0` (default) writes `"II"`, `1` writes `"MM"`. Both are the format, equally. |
| `tiff_rows_per_strip` | `0` (default) puts about eight kilobytes in each strip, which is libtiff's rule and for the same reason: a strip is the unit a reader has to hold at once. Any other value is the rows wanted in a strip; one at least a page's height writes that page as one strip. |
| `tiff_bigtiff` | `GIMG_TIFF_BIG_AUTO` (`0`, default) writes version 43 only when an offset does not fit in 32 bits, and version 42 otherwise. A small image saved this way comes back as classic TIFF. `GIMG_TIFF_BIG_FORCE` always writes BigTIFF. `GIMG_TIFF_BIG_CLASSIC` always writes classic TIFF, and returns `GIMG_ERR_LIMIT` when an offset does not fit. Any other value is `GIMG_ERR_INVALID`. |
| `gif_interlace` | For GIF: `0` (default) writes rows top to bottom. `1` writes them in the four-pass interlaced order (89a 20), which lets a reader show a coarse version before the whole file arrives. It changes no pixel. Ignored by other codecs. |
| `gif_alpha_threshold` | For GIF: what to do with a pixel that is neither fully opaque nor fully transparent. GIF has one bit of transparency (89a 23), so an alpha of 128 cannot be stored, only decided about. `0` (default) refuses such a raster with `GIMG_ERR_UNSUPPORTED` rather than choosing silently; `1`–`255` is a threshold, alpha at or above it becoming opaque. Fully opaque and fully transparent pixels are unaffected. Ignored by other codecs. |
| `gif_loop_count` | For GIF: how many times a written animation repeats, as the NETSCAPE2.0 Application Extension every decoder reads for this. **An override, not the source** - the count normally comes from `gimg_doc_set_loop_count()`, so a loaded animation keeps what it declared. Non-zero wins; `0` (the default) means the caller did not ask and the document answers. Zero cannot mean "forever" here because it cannot also mean "not set"; say that on the document, which has a spelling for both. A document declaring no count gets no block at all, which browsers play once. Ignored by other codecs. |
| `ico_payload` | For ICO/CUR: how each entry's image is stored. **GIMG_ICO_PAYLOAD_AUTO** (0, default) writes a PNG when either dimension is greater than 128, when the source has non-trivial alpha, or when its colour info states a profile or a colour model under a `metadata_policy` that keeps colour (a DIB entry has no colour fields; until 2026-11-30 that colour was dropped), and a DIB otherwise. **GIMG_ICO_PAYLOAD_DIB** and **GIMG_ICO_PAYLOAD_PNG** force one kind for every entry; a DIB entry's colour is reported dropped. See [ICO and CUR](formats/ico.md). Ignored by other codecs. |
| `webp_lossless` | For WebP: **GIMG_WEBP_COMPRESS_LOSSLESS** (0, default) writes VP8L. **GIMG_WEBP_COMPRESS_LOSSY** writes a VP8 keyframe; a non-opaque picture also writes an `ALPH` chunk, VP8L of the green channel when that is shorter than the raw plane, and the colour stays straight (RGB is zeroed only where alpha is 0). Ignored by other codecs. |
| `webp_effort` | For WebP: 0–9; 10 and above are `GIMG_ERR_INVALID` (they were clamped to 9 until 2026-11). Lossless: search budget; effort ≥ 1 applies subtract-green. Lossy: the quantizer ladder, coarser at 0. Effort 4 is index 26, the single-segment index `cwebp` writes at quality 75. When `options` is NULL the codec uses 4; a zero in a present struct means effort 0. Ignored by other codecs. |
| `webp_exact` | For WebP: `1` keeps RGB under fully transparent pixels (libwebp `-exact`). `0` clears them. Until 2026-11 any non-zero value meant 1; now 2 and above are `GIMG_ERR_INVALID`, as for every flag. Ignored by other codecs. |
| `cmyk_unstated` | For JPEG and TIFF: what a CMYK raster whose `cmyk_polarity` is `GCOL_CMYK_POLARITY_UNKNOWN` holds. **GIMG_CMYK_UNSTATED_NO_INK** (0, default): 0 is no ink, as `GCOL_CMYK_POLARITY_REFLECTION` says; **GIMG_CMYK_UNSTATED_FULL_INK** (1): 0 is full ink, Adobe's JPEG convention, as `GCOL_CMYK_POLARITY_INK` says. Both writers read it the same way, so one raster is one picture in either file (see [Color info](#api_options_color_info), `cmyk_polarity`). A raster that states its polarity is not affected. Any other value is `GIMG_ERR_INVALID`, for every format. Until 2026-11-30 the JPEG writer took an unstated raster to be 0 for full ink and the TIFF writer 0 for no ink. |
| `limits` | Resource limits for this save, or NULL. Only `max_memory` is read. NULL uses the limits the document was loaded with, and a document built in memory the defaults; a struct that is present overrides them whole, a zero field being the default and `GIMG_LIMIT_NONE` lifting the cap. A refusal is `GIMG_ERR_LIMIT` with nothing written. See the Limits section below. |

**GIMG_JPEG_Progressive_Config** holds `scan_count` and `scans` (array of **GIMG_JPEG_Progressive_Scan**). Each scan has `Ss`, `Se` (spectral selection, 0–63), `Ah`, `Al` (successive approximation). Caller keeps the array valid for the duration of `gimg_doc_save()`. **When `jpeg_progressive_config` is NULL or `scan_count` is 0:** the encoder uses the default scan script (one DC scan Ss=0, Se=0 then one AC scan Ss=1..63, Ah=0, Al=0). **Custom script:** non-NULL with `scan_count` > 0 uses the given sequence of scans. Initial AC spectral bands (Ah=0, Ss≥1) must not overlap (T.81 Annex G); overlapping [Ss,Se] ranges are rejected with **GIMG_ERR_INVALID**, as is every script the "Why a save was refused" table lists, whenever `jpeg_progressive` is 1 and whatever the format. Refinement passes (Ah>0) are supported: DC refinement (Ss=0, Se=0, Ah>0) and AC refinement (Ah>0 for band Ss..Se) with successive-approximation encoding and optional refinement DHT (Th=2).

Used by `gimg_doc_save()`.

<a id="api_options_meta_policy"></a>
### Metadata policy (GIMG_Meta_Policy)

Controls which ancillary metadata is written on save. Defined in `ghoti.io/image/meta.h`. No silent stripping: the policy is explicit.

| Value | Meaning |
|-------|--------|
| **GIMG_META_PRESERVE_ALL** | Emit all ancillary from the loaded document (and eXIf from doc meta_raw when doc was not loaded from PNG). |
| **GIMG_META_DROP_ALL**     | No ancillary; only signature, IHDR, PLTE/tRNS if palette, IDAT, IEND. |
| **GIMG_META_STRIP_GPS**    | Like PRESERVE_ALL except eXIf is parsed, GPS IFD (and tag 0x8825) are removed, and the remaining Exif is re-serialized and written as eXIf; text chunks with GPS-related keywords are omitted. |
| **GIMG_META_NORMALIZE_EXIF** | Pass through ancillary; Exif normalization (orientation, duplicates) may be applied when Exif parsing exists. |
| **GIMG_META_KEEP_RAW_ONLY**  | Emit only ancillary chunks that are *not* known semantic (no iCCP, sRGB, gAMA, cHRM, eXIf, tEXt, zTXt, iTXt), and no unrecognized chunk that is unsafe to copy (PNG 14.2). |
| **GIMG_META_KEEP_COMMON_ONLY** | Emit only metadata that maps to common metadata (e.g. one color chunk from raster color info; no eXIf or text). Every writer keeps the raster's color under it (a PNG's color chunk, a JPEG's APP2, a WebP's `ICCP`, a TIFF's or BMP's profile or colorimetry, a GIF's ICCRGBG1 extension), and reports what its format cannot state, as under `GIMG_META_PRESERVE_ALL`; the WebP writer wrote no `ICCP` under it until 2026-11-30. |

Format-specific behavior is described on the format's own page: [PNG and APNG](formats/png.md) (save metadata policies), [JPEG](formats/jpeg.md) (APP segment handling), [BMP](formats/bmp.md) (the resolution and an embedded profile are all it has to write, and the policies that drop common metadata drop them).

<a id="api_options_save_loss"></a>
### What a save could not carry

Each writer stores what its format has a place for, so a document loaded from
one format and saved as another meets the difference. The save still returns
`GIMG_OK` and writes the same bytes it always did; what is new is that, when
`GIMG_Save_Report.diagnostics` points to a **GIMG_Diagnostics**, the save
appends one `GIMG_DIAG_WARNING` for each kind of metadata that

1. the document holds,
2. the writer did not write, and
3. the metadata policy did not ask to have removed.

The sentence is in `recommended_action` (`"XMP dropped: the BMP format has no
XMP"`), the writer's codec name in `codec_name`, and the warnings come in the
order of the table's rows. A save that fails appends nothing. A removal the
caller asked for is not a loss: under `GIMG_META_DROP_ALL` nothing is warned
that the policy removes, and only the playback and item rows below can still
appear.

| Kind | JPEG | PNG | TIFF | WebP | GIF | BMP | ICO |
|---|---|---|---|---|---|---|---|
| Exif | own | own | no | own | no | no | no |
| XMP | yes | yes | yes | yes | no | no | no |
| ICC profile | yes | yes | yes | yes | no | yes | no |
| Resolution | yes | yes | yes | no | no | yes (not as a wrapper) | no |
| Description | yes (not under `GIMG_META_KEEP_COMMON_ONLY`) | yes (not under `GIMG_META_KEEP_COMMON_ONLY`) | yes | no | yes | no | no |
| Additional comments | own | no | no | no | own | no | no |
| Text fields (PNG text chunks, TIFF text tags) | no | own | own | no | no | no | no |
| Other format-specific blocks | own | own | no | no | no | no | no |
| Loop count | no | animation | no | animation | yes | no | no |
| Frame delays | no | animation | no | animation | yes | no | no |
| Cursor hotspot | no | no | no | no | no | no | yes |
| Item roles | thumbnail | no | level | no | no | n/a | n/a |
| Items | first, and the thumbnails of a JPEG's own Exif, JFIF and JFXX segments (each written back as it came while unchanged, from its raster once changed; a hand-built document's second item as the Exif one) | all | all | all | all | first only | image and alternate |
| Item metadata (an item's own, see [Per-item metadata](#api_options_item_meta)) | no | no | each page's | no | no | no | no |
| Background color | no | yes (a color the image's bKGD can name) | no | animation | yes (with room in the Global Color Table) | no | no |
| Pixel aspect ratio | the document's (in the JFIF header, without a resolution) | the document's (without a resolution) | each page's (without a resolution) | no | the document's (16/64 to 270/64) | no | no |
| Frame disposal | no | animation | no | animation | the writer's own | no | no |
| Frame blending | no | no | no | no | no | no | no |
| Alpha (transparency) | no (reported) | yes | yes | yes | one bit, by `gif_alpha_threshold` | yes (not as a `BI_JPEG` wrapper, which is reported) | yes |

*yes*: written from the document's common metadata or the raster, whatever
format it came from. *own*: written only when it arrived in that format's own
form - the writers read raw metadata by the format id it was loaded under, so a
JPEG's Exif is not converted into a PNG's `eXIf` chunk, and is reported as
dropped. XMP is *yes* for the four writers that carry it: each writes the one
packet `gimg_meta_raw_xmp()` gives, whatever format it arrived in, and reports
it dropped only when a JPEG's main and extended XMP cannot be joined (the
sentence says so). *animation*: written when the document has more than one item; a
single-frame PNG or WebP has nowhere to put it. *no*: the writer has no place
for it. *Item roles*: a thumbnail, level or alternate item that the writer
stores as a plain page or animation frame. *Item metadata*: an item after the
first with metadata of its own that the policy keeps (common fields, unless
the policy is `GIMG_META_DROP_ALL` or `GIMG_META_KEEP_RAW_ONLY`; raw blocks,
unless it is `GIMG_META_DROP_ALL` or `GIMG_META_KEEP_COMMON_ONLY`). Every
writer but TIFF's writes the document's metadata only and reports it; the TIFF
writer writes each page's and reports what one page cannot carry under the row
of the kind it is (an Exif block on page 3 is the Exif row), once per kind
however many pages lost it. A *yes* with a condition is
reported when the condition fails for this document: a background color a
palette or grayscale PNG cannot name, a GIF whose table is full or absent, an
aspect ratio beside a resolution (they share the fields, and the resolution is
written) or outside the GIF byte's range, a JPEG frame written without a JFIF
header. The background color counts only at an alpha above 0 (alpha 0 is the
same statement as none), and the aspect ratio only when it is not square.
*Frame disposal* and *frame blending* count when an item's operation is not
the default (`GIMG_DISPOSE_NONE`, `GIMG_BLEND_SOURCE`). Every animation writer
here writes each item as the whole composited canvas, so it writes frames that
replace and never the item's blend operation; the GIF writer chooses each
frame's disposal for the rectangles it writes and reports an item whose own
operation is not the one written.

What a policy asks to remove, and so does not warn about:

| Policy | Removes (not reported) |
|---|---|
| `GIMG_META_DROP_ALL` | Exif, XMP, ICC profile, resolution, description, comments, text and other blocks, background color, pixel aspect ratio |
| `GIMG_META_KEEP_COMMON_ONLY` | Exif, XMP, comments, text and other blocks, background color, pixel aspect ratio (resolution, description and the profile are kept, so a writer that leaves them out is reported) |
| `GIMG_META_KEEP_RAW_ONLY` | resolution, description and the profile read from the raster, background color, pixel aspect ratio; for PNG also Exif, XMP and text |
| `GIMG_META_STRIP_GPS` | the XMP packet (and the GPS directory inside Exif, which is not a separate kind) |
| `GIMG_META_NORMALIZE_EXIF`, `GIMG_META_PRESERVE_ALL` | nothing |

One warning is not a loss: **Thumbnail form changed**, after the table's
rows, when the JPEG writer had to write a thumbnail in another form than it
came in. That is an Exif IFD1 thumbnail in TIFF TechNote 2's form
(Compression 7), which Exif 2.3 does not define and the writer does not
write, even untouched (in a caller's Exif block without the identifier
too): written as Exif's JPEG (Compression 6) from the same JPEG data, the
sentence says "not re-encoded, so no pixel of it changed", and that "the
Huffman tables it was read with, which its stream left to a reader (T.81
Annex K's for tables 0 and 1), were supplied in it" when they were, and
"its strips were joined into one JPEG stream, a restart marker at each seam"
when it was split (for subsampled color, "no coefficient of it changed" and
that the rows beside a seam may read a little differently through an
interpolating upsampler); re-encoded from its decoded pixels, because no
complete JPEG stream can be made of its strips, it says "it was re-encoded as
Exif's JPEG". One that can be neither (it was not read) is left out and
reported under Items ("Items dropped: the Exif thumbnail was in TIFF
TechNote 2's form ...").
See [JPEG](formats/jpeg.md), Saving thumbnails.

**Lost transparency is reported when there is some to lose.** JPEG has no
alpha channel, so the JPEG writer leaves an RGBA raster's alpha out and stores
the color samples as they are, a fully transparent pixel's included. The save
still returns `GIMG_OK`, and appends one warning, "Alpha dropped: the JPEG
format has no alpha channel, ...", to `GIMG_Save_Report.diagnostics`. The BMP
writer's `BI_JPEG` wrapper, whose payload is a JPEG, says the same in its own
words. No metadata policy removes it: alpha is part of the picture, so
`GIMG_META_DROP_ALL` does not silence it. Nothing is
warned when every pixel is opaque, so an RGBA raster that merely has the
channel saves quietly. A pixel is opaque when its alpha sample is the largest
the channel holds: 255, 4095 or 65535 at 8, 12 or 16 bits (an alpha of 254, or
of 65534, is not opaque), and the largest positive value for a signed integer
channel. A 32-bit or float raster is refused by the JPEG writer
(`GIMG_ERR_UNSUPPORTED`), and a refused save appends no warning. Whether the color samples are straight
or premultiplied makes no difference; a premultiplied raster is saved from a straight copy. Only the picture that is
written is judged: a JPEG writes the first item, so the alpha of an item the
save leaves out is reported under Items and not here, and the alpha of an
embedded thumbnail, which is a preview of the picture and is stored without
alpha in every form the format has, is not reported. The warning is
informational, like every other in the report: it never changes the result of
the save, and the library has no option that turns a save warning into an
error. To choose what shows through, composite the picture over a background
with `gimg_ops_composite()` before saving it. The other writers keep alpha: PNG,
TIFF, WebP and ICO store it, a BMP stores it as 32-bit `BI_BITFIELDS` with an
alpha mask, and a GIF stores one bit of it, the pixels it cannot state being
refused (`GIMG_ERR_UNSUPPORTED`) unless the caller chose a threshold with
`gif_alpha_threshold`, which is that choice and so is not a loss to warn of.

Two things are deliberately not reported. **Orientation** is applied to the
pixels when an item is decoded, so no writer has a loss to report; every one
writes it as 1 or not at all. **GPS** is part of Exif, so it is reported with
it, and its removal under `GIMG_META_STRIP_GPS` is the policy's.

**Limits of the format itself** are reported under the kind they cost, with the
writer's own sentence: a JPEG written without a JFIF header (CMYK, YCCK,
lossless RGB and non-color hierarchical frames) loses its density and aspect
ratio; a JPEG resolution with a term past the 16 bits of a JFIF density field
is left out (it used to be written cut to 16 bits); a description longer than the 65,533 bytes of one JPEG comment segment
is left out (it is not split, because a reader takes the first comment as the
description); a profile past the 255 APP2 segments a JPEG can split one across,
or past the 4 MiB the BMP writer embeds, is left out; a color model a raster
states without a profile, which a JPEG can state only as an ICC profile built
for it, is reported under the ICC profile row when no profile is built: on a
CMYK frame, for half a model (a gamut without a transfer function, or
the reverse, or a white point alone), and so is the part of a description
no PNG chunk states (a white point alone; an unnamed gamut with a curve that is
neither a power curve nor named by H.273, when no profile can be built; see
[PNG](formats/png.md)'s *Color on save*), and of what no BMP header states
(see [BMP](formats/bmp.md)'s *Color on save*) or no TIFF tag states (see
[TIFF](formats/tiff.md)), and the model a WebP or a GIF gets no profile for; an Exif block whose ColorSpace could not be restated for a changed description; a damaged JPEG's second
JFIF APP0 or Exif APP1, kept among the raw blocks, is left out (a JPEG has one
of each, and the writer writes the document's), reported as format-specific
metadata and as Exif; a JPEG thumbnail item changed to one no form of its
segment holds (past 65,533 bytes in every JFIF or JFXX form, or an Exif one
the APP1 cannot take), or in a frame written without a JFIF header, is left
out and reported under the items; a comment block (JPEG or
GIF, as built by hand) whose lengths run past its end is written up to that
point. What a format holds without a limit is written whole: a GIF comment of
any length goes out as a chain of sub-blocks, and a JPEG profile is split
across APP2 segments (ICC.1 Annex B.4). What cannot be written correctly at all
is refused, not reported: a raw Exif block larger than one JPEG APP1 segment
(`GIMG_ERR_LIMIT`; an XMP packet that large is split into extended XMP, see
[JPEG, "Extended XMP"](formats/jpeg.md), and refused only when it cannot be), a
PNG chunk
longer than 2^31-1 bytes, and a WebP file past the 4 GiB its 32-bit RIFF size
can state.

The WebP decoder attaches a file's `ICCP` profile to every raster it returns,
as the PNG, JPEG and TIFF decoders do, and keeps the raw `ICCP` block as well,
so a loaded WebP saved as any other format carries its profile and a WebP saved
as WebP writes one `ICCP` chunk.

<a id="api_options_save_refusals"></a>
### Why a save was refused

A writer that refuses a raster because its format has no form for it returns
`GIMG_ERR_UNSUPPORTED` and, when `GIMG_Save_Report.diagnostics` is set,
appends one `GIMG_DIAG_ERROR` whose `recommended_action` says what the format
cannot hold and what to do instead; `codec_name` is the writer's (a BMP that
wraps a JPEG or PNG stream reports what that stream's writer said). Room for it
is kept with the loss warnings', so it cannot be lost. Nothing is written.
Every writer either keeps what a CMYK or `GIMG_CHANNEL_UNKNOWN` raster's
samples mean - CMYK comes back CMYK, stating a polarity, as the same picture;
inks come back as inks - or refuses it with one of these. The one reading a
save adds is JPEG's for channels that state no meaning at all: one, three and
four such components come back as gray, RGB and Adobe CMYK, the meanings
those counts carry by convention, with the samples unchanged (see
[JPEG](formats/jpeg.md)). The refusals that say why:

| Writer | Refused | Why |
|--------|---------|-----|
| JPEG | A raster wider or taller than 65535 | T.81 B.2.2 gives the frame header's X and Y sixteen bits. Save a larger picture as PNG or TIFF. |
| JPEG | A `GIMG_CHANNEL_UNKNOWN` raster that states a `cmyk_polarity`: inks other than CMYK, of any count | JPEG's only ink statement is the Adobe marker's CMYK; four such inks would read back as Adobe CMYK, one as gray, any other count as components of no meaning. Save them as TIFF (InkSet 2). |
| PNG, WebP, GIF, BMP, ICO (and a BMP wrapping PNG) | A CMYK raster | None of these formats has ink samples. Convert it to RGBA with `gimg_ops_convert_pixel_format`, which reads its `cmyk_polarity`, or save it as JPEG or TIFF. |
| PNG, WebP, GIF, BMP, ICO | A `GIMG_CHANNEL_UNKNOWN` raster | None has a form for channels other than gray, color and alpha. Save it as TIFF when it states a `cmyk_polarity` (its channels are inks), or as JPEG when it states none. |
| PNG, WebP | A raster whose channel count is not the one its model has (gray 1, RGB 3, RGBA and CMYK 4) | `gimg_raster_create()` refuses such a format with `GIMG_ERR_INVALID`, so no raster this library makes has one; a raster that has one anyway is not guessed at. Until 2026-11 WebP read a fourth channel under the RGB model as alpha and PNG wrote two gray channels as one. |
| BMP wrapping JPEG (`bmp_wrapper` `GIMG_BMP_WRAPPER_JPEG`) | A CMYK or `GIMG_CHANNEL_UNKNOWN` raster | `BI_JPEG` is a JPEG image as JFIF specifies it ([MS-WMF] 2.1.1.7), and JFIF has one gray or three YCbCr components only; the JPEG writer would store these as components JFIF does not describe. Convert a CMYK raster to RGBA, or save either as JPEG or TIFF as above. |
| TIFF | A `GIMG_CHANNEL_UNKNOWN` raster that states no `cmyk_polarity` | A separated page says its samples are inks; such a raster claims nothing, and TIFF has no photometric interpretation for channels without a meaning. State the polarity (each channel an ink's coverage) to write it as an InkSet 2 page. |

A save refused for its options does the same: it writes nothing and appends
one `GIMG_DIAG_ERROR` whose sentence names the option and the value or the
pair. There are two kinds (see [Every option value is one its field defines](#api_options_values)).

**A value its field does not define** is `GIMG_ERR_INVALID`, refused by
`gimg_doc_save()` before any writer runs, for every format - `codec_name` is
the format named in the call. Every field with a defined set or range is
checked: `metadata_policy` past the last `GIMG_Meta_Policy`;
`exif_thumbnail_format` other than 0, 1 and 6 (7 with a sentence of its own); `exif_thumbnail_quality`
and `jpeg_quality` above 100; `jpeg_chroma_subsampling`, `png_palette`,
`bmp_wrapper`, `ico_payload`, `tiff_bigtiff` and `jpeg_abbreviated` above 2;
`jpeg_fdct_method`, `jpeg_quant_method`, `bmp_palette`, `bmp_rle`,
`webp_lossless` and every flag (`png_interlaced`, `jpeg_progressive`,
`jpeg_arithmetic`, `jpeg_non_interleaved`, `bmp_allow_2bit`,
`bmp_allow_rle24`, `bmp_allow_huffman`, `bmp_top_down`, `gif_interlace`,
`tiff_big_endian`, `webp_exact`) above 1; `cmyk_unstated` above 1; `jpeg_precision` other than 0, 8,
12 and 16; `jpeg_lossless_predictor` above 7; `jpeg_hierarchical_levels`
above 31; `jpeg_cmyk_transform` other than 0 and 2; `jpeg_arith_dc_l` or
`jpeg_arith_dc_u` above 15, `jpeg_arith_dc_l` above `jpeg_arith_dc_u` (whose 0
means 1), `jpeg_arith_ac_k` above 63 (T.81 B.2.4.3's ranges); `png_filter`
above 5; `gif_alpha_threshold` above 255; `tiff_compression` above 3;
`tiff_predictor` above 2; `webp_effort` above 9; and, when `jpeg_progressive`
is 1, a `jpeg_progressive_config` of more than 1024 scans, a `scan_count`
with no `scans`, a scan with Ss or Se above 63 or Ss above Se, Ah or Al above
15, a refinement whose Al is not its Ah minus one, a coefficient sent in two
first scans, or a refinement of a bit no earlier scan held back (T.81
G.1.1.1: a script no decoder can read is refused here rather than found out
from a decoder). Until 2026-11 the TIFF, PNG and JPEG writers refused some of
these themselves, with `GIMG_ERR_UNSUPPORTED` (a script with no scans with
`GIMG_ERR_FORMAT`), and accepted the rest.

**Defined values a writer cannot honour**, together or for this raster, are
that writer's refusal - `GIMG_ERR_UNSUPPORTED`, except where the table says
otherwise. The ICO and WebP writers have none.

| Writer | Refused | Result, and why |
|--------|---------|-----------------|
| TIFF | `tiff_predictor` 2 with `tiff_compression` NONE or PACKBITS | Readers undo it under LZW and Deflate only, so the file would read back as its differences. |
| TIFF | `tiff_bigtiff` CLASSIC for a file with an offset or a strip length past 4 GiB | `GIMG_ERR_LIMIT`: classic TIFF's fields are 32 bits. AUTO or FORCE writes BigTIFF. |
| PNG | `png_palette` KEEP for an image that holds a color the palette it arrived with does not | KEEP treats the palette as a constraint. AUTO builds one that fits; NEVER writes truecolor. |
| BMP | `bmp_top_down` with `bmp_rle` AUTO | A BMP's run-length rows run bottom-up only. |
| GIF | `gif_alpha_threshold` 0 (the default) for a raster with pixels neither fully opaque nor fully transparent | GIF has one transparent index; the threshold says which way to round them. |
| JPEG | `jpeg_precision` 16 without `jpeg_lossless_predictor` | T.81 Table B.2 gives a DCT-based frame 8 or 12 bits. |
| JPEG | `jpeg_lossless_predictor` with `jpeg_progressive` | T.81 has progression in the DCT-based processes only. |
| JPEG | `jpeg_hierarchical_levels` with a `jpeg_precision` other than 0 or 8; of a raster that is not 8-bit; of a raster of more than four components | The writer builds each frame of a sequence at 8 bits, of at most four components. |
| JPEG | `jpeg_non_interleaved` with `jpeg_lossless_predictor`, `jpeg_hierarchical_levels` or `jpeg_progressive` | Each of those arranges its own scans. |
| JPEG | `jpeg_abbreviated` with `jpeg_hierarchical_levels`; with `jpeg_lossless_predictor` | A hierarchical sequence's frames carry their own tables, and a lossless frame's Huffman table is made from what it codes. |

## Decode options

**GIMG_Decode_Options** (see `ghoti.io/image/codec.h`):

| Field     | Description |
|-----------|-------------|
| `struct_size`, `struct_magic` | The header; set by `GIMG_DECODE_OPTIONS_INIT` or `gimg_decode_options_default()` (see [Initialising options and limits](#api_options_struct_header)). |
| `limits`  | Pointer to **GIMG_Limits**; `NULL` = use defaults. Enforced during decode (e.g. max decoded pixels). |
| `jpeg_chroma_upsampling` | JPEG only: chroma upsampling for 4:2:0/4:2:2. **GIMG_JPEG_CHROMA_UPSAMPLE_DEFAULT** (0) = FANCY; **GIMG_JPEG_CHROMA_UPSAMPLE_FANCY** (1) = triangle filter; **GIMG_JPEG_CHROMA_UPSAMPLE_SIMPLE** (2) = box/replicate. SIMPLE deliberately does not live at zero, so that a default struct and a NULL pointer select the same filter. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored for non-JPEG. |
| `jpeg_precision` | JPEG decode-to precision: `0` = use file precision (8→GRAY8/RGBA8; 12→GRAY16/RGB16, left-justified); `8`, `12`, or `16` = decode to that bit depth (library conversion when different from file). A *file* precision of 16 does not exist in T.81 and is rejected on load; this option is about the output raster. Any other value is `GIMG_ERR_INVALID` before anything is decoded, for every format (until 2026-11 the JPEG decoder alone refused it, with `GIMG_ERR_UNSUPPORTED`, after decoding the frame). Ignored for non-JPEG. |
| `gif_background` | GIF only: what goes where no frame has drawn. **GIMG_GIF_BACKGROUND_TRANSPARENT** (0, default) leaves the logical screen empty and clears disposal method 2 to transparent, which is what browsers do; **GIMG_GIF_BACKGROUND_PAINT** paints the colour the Background Color Index names, which is what GIF89a 18 and 23 say. No effect on a file with no Global Color Table, where 89a 18 says the index is to be ignored. The colour is reported by `gimg_doc_background_color()` under either setting. See [GIF](formats/gif.md) for why the default is the first, and for why the second still does not reproduce ImageMagick or Pillow. Any other value is `GIMG_ERR_INVALID`, for every format. Ignored for non-GIF. |
| `strict` | `0` (default): recover from what is listed in [What a decode or a load recovers from](#api_options_decode_diagnostics) and succeed, reporting each recovery as a warning when `diagnostics` is set. `1`: refuse the first of those the decode meets, with no raster and the result its cause names (`GIMG_ERR_CORRUPT` for damage, `GIMG_ERR_UNSUPPORTED` for a valid file the model cannot hold), appending one `GIMG_DIAG_ERROR` that names the recovery it would have made. Overrides `jpeg_zero_fill_truncated_scans`. A load's recoveries are `GIMG_Load_Options.strict`'s. Any other value is `GIMG_ERR_INVALID`. |
| `jpeg_zero_fill_truncated_scans` | JPEG only: `1` decodes a progressive or multi-scan frame's scan whose entropy-coded data runs out as though it went on with zero bits, and a bit pattern no Huffman code matches as symbol 0, for the rest of that scan - libjpeg's "premature end of data segment". `0` (default) refuses such a scan unless it runs out inside its last block. Each filled scan is reported as a warning. Not read by single-scan sequential frames, lossless frames or arithmetic scans. Any value other than 0 or 1 is `GIMG_ERR_INVALID`. This was the environment variable `GIMG_JPEG_RECOVER_STUFF_ZERO`, which is no longer read. |
| `jpeg_requantized` | JPEG, a damaged file only: a component whose quantization table was changed between two of its own scans (T.81 B.2.2 and B.2.4 forbid it; reported, and refused under `strict`). `GIMG_JPEG_REQUANTIZED_FIRST` (0, default) uses the table of its first scan (libjpeg's reading); `GIMG_JPEG_REQUANTIZED_LAST` (1) the table of its last (stb_image, Go image/jpeg, image-rs jpeg-decoder); `GIMG_JPEG_REQUANTIZED_PER_SCAN` (2) dequantizes each scan's part of a coefficient by the table in force at that scan (libavcodec, ffmpeg), at the cost of six bytes a coefficient while such a component decodes. Any other value is `GIMG_ERR_INVALID`. A table changed between the scans of different components is legal and read the same under either. See [JPEG](formats/jpeg.md). |
| `jpeg_hierarchical_unclamped` | JPEG hierarchical sequences only. `0` (default): a non-differential DCT frame is clamped to 0..2^P - 1 before the frames after it are added to it, as T.81 A.3.1 ends its decoding. `1`: it is kept unclamped until the sequence is complete, which is how the ISO reference codec reads and writes these files; its files decode exactly only so where a base frame leaves the sample range. The two differ nowhere else. Any value other than 0 or 1 is `GIMG_ERR_INVALID`. See [JPEG](formats/jpeg.md). |
| `anim_keep` | GIF, APNG and animated WebP: the most the canvases a document keeps between decodes (the checkpoints, and the window below) may hold together, as a share of this decode's `max_memory`. **GIMG_ANIM_KEEP_DEFAULT** (0) is a quarter; 1 to 100 (**GIMG_ANIM_KEEP_MAX_PERCENT**) is that percentage, rounded down; with `max_memory` `GIMG_LIMIT_NONE` there is no ceiling; **GIMG_ANIM_KEEP_NONE** (255) keeps none. The canvas the last decode ended on, which a forward walk starts from, is kept whatever this says. A canvas is taken only when the cap has room and given back when the decode then runs out of memory, so this changes speed, never whether a decode succeeds or what it returns. Any other value (101 to 254) is `GIMG_ERR_INVALID`, for every format. Until 2026-11-30 the share was a quarter, fixed. |
| `anim_backward` | GIF, APNG and animated WebP: how a decode that steps backwards is served. **GIMG_ANIM_BACKWARD_BOUNDED** (0, default): from the latest checkpoint at or below the frame, so no decode draws more than k = ceil(sqrt(N)) frames in any order, and a reverse walk draws about N(k+1)/2. **GIMG_ANIM_BACKWARD_WINDOW**: a decode that draws up from a checkpoint also keeps the canvases between it and its frame (at most k - 1), so a reverse walk draws about 2N frames, for up to twice the checkpoints' memory, within `anim_keep`'s ceiling (a checkpoint has the first claim). The pixels are the same. Any other value is `GIMG_ERR_INVALID`, for every format. |
| `png_gray_canvas` | APNG: the canvas a grayscale animation (colour type 0, no tRNS) whose frames can leave it transparent is composed on. **GIMG_PNG_GRAY_CANVAS_ALPHA** (0, default): gray with alpha, as the APNG extension's output buffer starts transparent black, so each frame is RGBA with the gray in every colour channel (image-rs's reading; the PNG writer gives it back as colour type 4). **GIMG_PNG_GRAY_CANVAS_OPAQUE** (1): GRAY8 or GRAY16, where those pixels read opaque black (Pillow's reading). The two references disagree, so both are offered. An animation whose frames always cover the canvas is gray under either. Any other value is `GIMG_ERR_INVALID`, for every format. Until 2026-11-30 the opaque canvas was the only reading; see [PNG](formats/png.md). |
| `png_srgb_chrm_gama` | PNG: what cHRM and gAMA say beside an sRGB chunk that is the image's color description (no cICP or iCCP the decoder understands outranks it). **GIMG_PNG_SRGB_CHRM_GAMA_IGNORE** (0, default): nothing - PNG Third Edition 4.3 Table 1 ranks sRGB above both, so the image is sRGB's primaries, white and curve. **GIMG_PNG_SRGB_CHRM_GAMA_APPLY** (1): ImageMagick's reading - a cHRM other than sRGB's own primaries and white replaces the gamut, and a gAMA other than 45455 (the value 11.3.2.5 Table 17 pairs with sRGB) replaces the curve with that power curve; the sRGB chunk states the rest, its rendering intent included. The specification and that reference disagree, so both are offered. A cHRM or gAMA that cannot be used is reported under either, as when nothing outranks it. The `gAMA` and `cHRM` a PNG save writes beside its `sRGB` chunk agree with it, so such a file reads as the whole of sRGB under either value. Any other value is `GIMG_ERR_INVALID`, for every format. See [PNG](formats/png.md)'s *Color on load*. |
| `_reserved` | Reserved; zero. Any other byte is `GIMG_ERR_INVALID` ([Every option value is one its field defines](#api_options_values)). |
| `diagnostics` | Pointer to a caller-initialized **GIMG_Diagnostics**, or `NULL`. The decode appends one `GIMG_DIAG_WARNING` per recovery (or, under `strict`, the `GIMG_DIAG_ERROR` of the one refused) and keeps what the list already holds. Asking for it changes no pixel. If the list cannot grow the decode fails with `GIMG_ERR_OOM` and returns no raster. |

Used by `gimg_item_decode()` and `gimg_item_ensure_decoded()`. A default struct
(`GIMG_DECODE_OPTIONS_INIT`) decodes exactly as `NULL` does. When `gimg_doc_save()` decodes an item
that holds no raster, it does so with no options, so that decode recovers and
reports nothing.

<a id="api_options_decode_diagnostics"></a>
### What a decode or a load recovers from

A decoder that meets damage it has a defined way round, or something a valid
file may hold and this library's model cannot (and leaves out), recovers, and
the decode succeeds; with `GIMG_Decode_Options.diagnostics` set, each recovery
appends one **GIMG_Diagnostic**. A load does the same with the diagnostics
passed to `gimg_doc_load()`. One rule covers both: a recovery is a
`GIMG_DIAG_WARNING` and the call succeeds, and under `strict`
(`GIMG_Decode_Options.strict` for a decode, `GIMG_Load_Options.strict` for a
load) it is the one `GIMG_DIAG_ERROR` and the call returns, with no raster or
document, the result its **cause** names:

| `GIMG_Diagnostic.cause` | What the recovery was from | Strict returns |
|---|---|---|
| `GIMG_DIAG_CAUSE_DAMAGE` | The file breaks its specification: a value it does not define, fields that contradict each other, data that ends early, a requirement it does not meet (among them a TIFF tile size that is not a multiple of 16, section 15; TIFF YCbCr subsampled taller than wide, with a subsampling of 3, or at a size that is not whole data units, section 21; a TIFF Predictor of a value no specification defines, or the floating-point Predictor on integer samples (refused outright where a Predictor applies, under LZW and Deflate); a WebP ALPH beside VP8L where the container does not allow one, without VP8X or after the bitstream; a WebP ALPH after a VP8 bitstream, or in a file without VP8X; a JPEG JFIF APP0 or Exif APP1 behind a segment that is not an APP segment, a second JFIF APP0 or Exif APP1, a JFXX APP0 not directly behind the JFIF APP0 or behind one older than 1.02; a JPEG Exif thumbnail in TIFF TechNote 2's form, IFD1 Compression 7, which Exif 2.3 does not define (read as TechNote 2 has it); a JPEG scan that reads a Huffman table no DHT installed before it, which T.81 B.2.3 requires (tables 0 and 1 read as T.81 Annex K's by class and number, the motion-JPEG convention; tables 2 and 3 with a later definition of the same frame); data after a PNG's IEND, a PNG mDCV with no cICP, a second copy of a PNG chunk allowed once, a PNG chunk out of the place 5.6 gives it, APNG chunks out of order, and any other error in an APNG's animation chunks - a sequence number, a frame count, a chunk or rectangle APNG does not define - which reads as the static image; an uncompressed YCbCr Exif thumbnail without YCbCrSubSampling, with a subsampling or positioning Exif 2.3 reserves, at a size that is not whole subsampling units, or with coefficients or reference levels that are not a conversion, which is read as TIFF 6.0 reads it) | `GIMG_ERR_CORRUPT` |
| `GIMG_DIAG_CAUSE_UNREPRESENTABLE` | A valid file stating what the model cannot hold, which was left out: a TIFF pixel aspect ratio whose terms pass 32 bits, a gamma outside 0.01 to 100 (PNG gAMA, a BMP V4 gamma, a profile's curve), a cICP narrow range or a cICP code point the color library has no description for, samples past a TIFF DotRange (section 16 leaves them to the application), a WebP frame duration past 65535 ms, a TIFF directory in a form this codec does not read, a TIFF TransferFunction table for samples past 16 bits or of floating point, a PNG text longer than the codec reads | `GIMG_ERR_UNSUPPORTED` |
| `GIMG_DIAG_CAUSE_LIMIT` | A part past the default of `GIMG_Limits.max_metadata_size`, which the caller did not set (it is dropped; with the limit set it is refused outright), or past the call's limits | `GIMG_ERR_LIMIT` |
| `GIMG_DIAG_CAUSE_MEMORY` | A part whose memory was refused (see "Strict loads and decodes" below) | `GIMG_ERR_OOM` |

What a valid file states that its specification gives no effect is not a
recovery, and is not reported: nothing is wrong with the file and nothing was
left out. A TIFF Predictor of 2 or 3 under a compression other than LZW and
Deflate (no predictor applies there) and a WebP ALPH between VP8X and a VP8L
bitstream (RFC 9649 says only SHOULD NOT; VP8L carries its own alpha) are
ignored so, by a strict load too; until 2026-11-30 both were reported as
damage.

Until 2026-11-30 every recovery was refused as `GIMG_ERR_CORRUPT`, calling a
valid file the model cannot hold damaged. The two options are independent: a
document loaded under strict is decoded under strict only when the decode
asks, and a strict decode does not revisit what the load recovered. A strict
decode stops at the first recovery it meets. A strict load reads the file to
its end and then refuses it: at its first damage when there is any, since a
file with damage is not a valid one whatever else it holds, and otherwise at
its first recovery; so the work it does (and an `icc_resolver` it calls) is
what a lenient load does. The entry:

| Field | Value |
|---|---|
| `codec_name` | The codec that recovered: `"jpeg"` for a JPEG strip inside a TIFF, `"png"` or `"bmp"` for an icon's payload, and so on. |
| `severity` | `GIMG_DIAG_WARNING`; `GIMG_DIAG_ERROR` for the one `strict` refused. |
| `cause` | What it recovered from, as above; the same on the warning and on the error strict makes of it. `GIMG_DIAG_CAUSE_NONE` on a diagnostic that is not a recovery. |
| `item_index` | The item (page, frame, entry, thumbnail) the recovery is in, as `gimg_doc_item()` numbers them. |
| `part_index` | The part of that item, numbered from 0 in file order: a TIFF page's strip or tile, a JPEG scan (counted over the whole file), a VP8 partition (0 the first partition, 1 + n token partition n). `GIMG_DIAG_NO_INDEX` when the item has no such parts or the recovery is about all of it. |
| `offset` | The byte offset in the file: where the part starts, or where its data ran out, as each format page says. 0 when the stream could not say. An embedded stream's offsets are restated as offsets in the outer file. |
| `chunk_or_tag_id` | The chunk, tag, marker or block concerned: a PNG or WebP fourcc read as a big-endian number, a TIFF tag, the second byte of a JPEG marker, a GIF block's introducer. |
| `recommended_action` | A sentence saying what was wrong and what the decoder did instead. |

The recoveries, by codec (each format page has the full table):

| Codec | Decode recoveries |
|---|---|
| JPEG | Entropy-coded data that ends inside a scan's last block (the rest is zero), in every kind of scan including a refinement scan's EOB-run length; Huffman-coded data left over after a scan's last block, and arithmetic-coded data past the one byte FLUSH may leave after a scan's last decision (not decoded); a scan filled with zeros under `jpeg_zero_fill_truncated_scans`; a restart marker missing or out of turn; a Huffman table 0 or 1 no DHT defined before the scan that reads it (T.81 Annex K's by class and number: DC 0 K.3, DC 1 K.4, AC 0 K.5, AC 1 K.6, in every Huffman frame, whether or not a DHT defines it later); table 2 or 3 defined only after its scan, within its frame (that definition used; never defined, refused); a quantization table defined only after a component's first scan (the definition after it used; never defined, refused), changed between a component's scans (see `jpeg_requantized`), or of 16-bit elements in an 8-bit frame (read as written); a component no scan codes. See [JPEG](formats/jpeg.md). |
| TIFF | A strip or tile that holds fewer rows than its geometry (stored, LZW, Deflate, PackBits, CCITT, ThunderScan, LogLuv, YCbCr: the rows that arrived are kept, the rest are zero); a sparse block with no data; a JPEG strip that decodes smaller than its block; old-style JPEG whose JPEGInterchangeFormat names nothing in the file (the strips are read instead); a separated page's sample outside its DotRange (read as no ink or full ink); and what the JPEG inside a strip recovers from. See [TIFF](formats/tiff.md). |
| PNG, APNG | Image data past the image; every row there under a wrong or missing Adler-32; under `png_bad_data` = `READ`, image data that stops or breaks (zero samples); a palette index past the PLTE entries (opaque black); color chunks that cannot be used and are set aside, the next one in PNG Third Edition 4.3 Table 1's precedence (cICP, iCCP, sRGB, then cHRM and gAMA) speaking instead: cICP with a matrix or range the decoder does not apply (a narrow range is unrepresentable rather than damage), cICP primaries or a transfer the color library has no description for (that half is left unsaid), sRGB intent past 3, an iCCP that is malformed or does not inflate, or whose profile is not usable, a cHRM whose white and primaries are not usable, gAMA of zero or outside 1000 to 10000000 (a gamma outside 0.01 to 100); and, not a recovery but reported as one, an iCCP the decoder finds no memory to inflate into (a strict decode fails with `GIMG_ERR_OOM`; see "Strict loads and decodes" below). See [PNG](formats/png.md). |
| GIF | A colour index past the colour table (the pixel is not drawn), a frame with no colour table at all, LZW data that goes wrong after the frame is full, a background index past the table when painting it. See [GIF](formats/gif.md). |
| WebP | A VP8 partition that runs dry (its missing bytes are read as zeros, within the two the decoder tolerates; a partition shorter than the two bytes the decoder loads first counts those it lacks). See [WebP](formats/webp.md). |
| BMP | Run-length data that ends without an end-of-bitmap marker (the rest is transparent). A run past the edge of its row is what encoders write and is clipped without a report. See [BMP](formats/bmp.md). |
| ICO | A DIB entry with no AND mask (opaque), a 32-bit entry whose alpha is all zero and whose mask is missing or short (made opaque), and what the entry's PNG or DIB payload recovers from. See [ICO](formats/ico.md). |

An animation frame is drawn over what the frames before it left, so a decode of
frame N reports the recoveries in every frame it composes, each under its own
`item_index`, and `strict` refuses frame N when any of them recovered. That
holds whether the frames are decoded again or taken from a canvas a previous
decode left behind.

What a decoder refuses whatever `strict` says - data missing where no recovery
is defined, a checksum that does not match - is refused either way and reported
through the result code. A load's own recoveries (a damaged later TIFF
directory, a chunk set aside, a value out of range replaced; each format page
lists them) have the same fields. JPEG's load also reports bytes after a DQT or DHT segment's last table and an EXP that no differential frame follows ([JPEG](formats/jpeg.md)). PNG's load also recovers from a chunk repeated or out of order ([PNG](formats/png.md), "Chunks repeated or out of order").

## Limits (GIMG_Limits)

**GIMG_Limits** (see `ghoti.io/image/stream.h`) is used by load and decode to cap resource use. Initialize with `GIMG_LIMITS_INIT` or `gimg_limits_default()` (see [Initialising options and limits](#api_options_struct_header)). A field set to `0` means the library's default for that field; `GIMG_LIMIT_NONE` means no limit.

| Field                  | Read by | Use |
|------------------------|---------|-----|
| `struct_size`, `struct_magic` | every call that takes limits | The header. Limits not made by their initialiser are `GIMG_ERR_INVALID` wherever they are passed, directly or through an options struct's `limits`. |
| `max_decoded_pixels`   | PNG, JPEG, BMP, GIF, TIFF, ICO, WebP | Reject if width×height (or the sum over frames) exceeds this. `0` is `GIMG_DEFAULT_MAX_DECODED_PIXELS`, 2^25 (`GIMG_DEFAULT_MAX_MEMORY / 64`; see below for why the two are set together). ICO applies it per entry; WebP applies it to the VP8X canvas. |
| `max_memory`           | every codec | The most live memory a load, a decode or a save may hold: the peak sum of the library's own allocations within one `gimg_doc_load()`, `gimg_item_decode()` or `gimg_doc_save()` call. `0` is `GIMG_DEFAULT_MAX_MEMORY`, two gibibytes. Enforced in the library's allocation path, beneath the codecs. |
| `max_metadata_size`    | PNG, JPEG, BMP, GIF, TIFF, WebP | Cap what is kept that is not pixels, including a *total* across segments. `0` is a four-mebibyte guard, not "no limit". |
| `max_frame_count`      | PNG, GIF, TIFF, WebP | Max frames (APNG, GIF frames, TIFF's IFD chain and its SubIFD pages, WebP ANMF). A BMP bitmap array is several items and is not capped. ICO entries are alternates, not frames; their count is capped at `GIMG_ICO_MAX_ENTRIES` (64) instead. |
| `max_chunk_size`       | PNG, JPEG, GIF, WebP | Reject a declared segment payload larger than this (bomb protection). WebP applies it to every RIFF chunk, nested ANMF bitstreams included. A BMP wrapping a PNG or JPEG, a TIFF whose strips are JPEG, and an icon entry that is a PNG all pass it down. |

Every declared field is read by something. `max_memory` is the one no codec
reads for itself: `gimg_doc_load()`, `gimg_item_decode()` and `gimg_doc_save()`
hold it for the whole call on the calling thread, and every allocation the library makes in
that time is counted against it, so a codec cannot forget it. It bounds the
sum: the library keeps the size of each block it takes inside the call and
drops it when the block is freed, and an allocation that would take the live
total past the cap fails the call with `GIMG_ERR_LIMIT`. Peak live bytes of
the library's own allocations in the call therefore never exceed `max_memory`
(a request is counted at the size asked for; an allocator that moves a block
on `realloc` briefly holds the old and new copy, which is not counted). The
returned raster counts while the call runs and is the caller's afterwards.
Blocks taken before the call (a document's earlier decodes, the rasters a
save is given) and the caller's own allocations are not counted. Each call gets
the whole cap; a cap of `GIMG_LIMIT_NONE` keeps no account at all. Until 2026-11
the cap applied to each allocation separately.

What Ghoti.io Compress takes to decompress or compress a block is among the
library's allocations: the GIF, PNG and TIFF decoders and writers hand it a
registry built on the codec's allocator, so its working memory goes to that
allocator and is counted against the cap (since 2026-11-29; before, it went
to the compress library's default allocator and was counted nowhere).
A refusal in there is `GIMG_ERR_OOM`, or `GIMG_ERR_LIMIT` when the cap made
it. A compress encoder that is refused a working buffer can settle for a
weaker coding and still succeed; a save does not accept that, because a save
that succeeds writes the bytes it writes when nothing fails, and returns
`GIMG_ERR_OOM` instead.

The canvases a GIF, APNG or animated WebP document keeps between decodes (the
one a forward walk starts from, and checkpoints every ceil(sqrt(N)) frames for
any other order, and with `anim_backward` the window) are taken inside the
decode that keeps them and count against its cap while it runs. They are
optional: one is taken only when the cap has room for it, the checkpoints and
the window together never hold more than the share of the `max_memory` of the
decode that takes the latest one that its `anim_keep` names (a quarter by
default), and a decode that runs
out of memory after taking some gives them back and is made again without
them (as is the turn to an Exif orientation that `gimg_item_decode()` makes
after the codec, in the same call, and the copy of a WebP's ICC profile onto
the raster). An APNG frame whose iCCP profile a lenient decode would leave
out for want of memory counts as such a decode, so it is drawn again without
the checkpoints rather than returned untagged while the cache holds them. So
they never change whether a decode succeeds under a given cap, or what it
returns. What
each format holds, at most, is in [GIF](formats/gif.md), [PNG](formats/png.md)
and [WebP](formats/webp.md).

### Which calls the cap bounds

| Call | Bounded by `max_memory` | Limits it takes |
|---|---|---|
| `gimg_doc_load()` | yes | `GIMG_Load_Options.limits` |
| `gimg_item_decode()` | yes | `GIMG_Decode_Options.limits`, else the limits the document was loaded with |
| `gimg_item_ensure_decoded()` | yes, it is a `gimg_item_decode()` (the raster it attaches is the document's afterwards and is not counted again) | as `gimg_item_decode()` |
| `gimg_doc_save()`, all seven writers | yes: working buffers, the file composed in memory, the straight copies a premultiplied raster is saved through, an item decoded for the save, the Exif thumbnail, and the growth of a memory stream given as the destination | `GIMG_Save_Options.limits` when given, else the limits the document was loaded with, else (a document built in memory) the defaults, `GIMG_DEFAULT_MAX_MEMORY`. `GIMG_LIMIT_NONE` lifts it. Only `max_memory` is read |
| `gimg_ops_*` that allocate (convert, resize, crop, quantize, palette, count colours, colour transform, rotate, flip, orientation) | yes, when given limits: the live total of the blocks the call takes, its result raster included (the source is the caller's and is not counted). With no limits a direct call is not capped, because a caller may legitimately transform a very large raster; when a load, decode or save calls one it is counted by that call's scope. `gimg_ops_composite()`, `gimg_alpha_*()` and `gimg_ops_raster_equal()` allocate nothing | `GIMG_Resize_Options.limits`, `GIMG_Color_Transform_Options.limits`, `GIMG_Quantize_Options.limits` (which also covers `gimg_ops_palette_build()`); for the rest a `_with_limits` variant that takes the limits as its last argument. `max_memory` and `max_decoded_pixels` are read |
| `gimg_raster_create*()`, `gimg_raster_copy*()`, `gimg_doc_copy*()`, `gimg_doc_from_raster*()`, `gimg_item_copy()` | yes through `gimg_raster_create_with_limits()`, `gimg_raster_copy_with_limits()`, `gimg_doc_copy_with_limits()`, `gimg_doc_from_raster_with_limits()` and `gimg_item_copy_with_limits()` (all but the item copy also have a `_with_allocator_and_limits` form). The plain functions take no limits: the dimensions and the allocation are the caller's own | the `limits` argument of those. `max_memory` and `max_decoded_pixels` are read |

**Limits on the operations and the constructors.** A call that is given limits
opens the same scope a load opens and holds itself to it, so `max_memory` is the
most it may hold live at once in the blocks it takes (the result, the resampler's
tables, the quantizer's histogram, the copied profile, a document's items and
metadata), counted from the allocation to the free and measured as above. The
source rasters belong to the caller and are not counted. `max_decoded_pixels` is
the most pixels a raster the call makes may have; it is checked as soon as the
arguments are known to be well-formed, before the operation looks at the format,
and nothing has been allocated by then. For an operation that works in place
(a rotation, a mirror, an orientation) it is the size of the raster it rebuilds.
Operations that make no raster (counting colours, choosing a palette) have only
the memory cap to meet. A zero field is the default (`GIMG_DEFAULT_MAX_MEMORY`,
`GIMG_DEFAULT_MAX_DECODED_PIXELS`) and `GIMG_LIMIT_NONE` lifts the cap, so a
default `GIMG_Limits` (`GIMG_LIMITS_INIT`) is a cap of two gibibytes and 2^25 pixels, and
NULL (or an options struct whose `limits` is NULL, which
`gimg_resize_options_default()` and its two siblings leave it) is no cap at all,
as these calls have always been. A refusal is `GIMG_ERR_LIMIT`, with nothing
leaked, no raster handed back, and a raster operated on in place exactly as it
was. A refusal by the pixel cap precedes the operation's own checks of the
format; a malformed argument keeps its own error. Inside the scope of a load, a
decode or a save the limits tighten that call's cap and never loosen it: it is
held to both. The other three fields of `GIMG_Limits` bound what a file can make
a reader allocate and are not read.

The operations' working sets, measured at 512 &times; 384 RGBA8 in multiples of
the 786,432-byte source (the result included): bit depth 8 to 16 2.0, resize to
half 0.8, resize to double 6.1, resize to a third in linear light 3.2, crop to
the middle half 0.25, quantize to 256 colours 4.7 (to 64 with dithering 3.8),
a quarter turn or an orientation 1.0, `gimg_ops_count_colors()` 3.3 at a limit
of 2^20 (its table follows the `limit` argument), and composite and premultiply
none. `tests/unit/test_save_memory.cpp` measures them and checks that each one,
given an allocator that allows exactly that peak, succeeds, and given one byte
less fails without leaking; `tests/unit/test_ops_limits.cpp` checks the same
through the limits the operations and the constructors take, at every cap from
one byte to the peak.

What the scope cannot see: the compression library keeps its own
deflate and inflate state (windows and hash tables, fixed by the algorithm and
not by the picture) and allocates it itself, so it is not counted. The colour
library's blocks (a parsed profile, a transform) are counted, because the
colour transform hands it an allocator that goes through the same path.

A save is the same working set as the load that made the document, so it is
held to the same cap unless the save states its own, and it is held the same way: a save over it returns
`GIMG_ERR_LIMIT`. **A refused save writes nothing to the stream.** ICO and WebP
compose the whole file in one buffer and write it once; GIF and PNG always, and
BMP, JPEG and TIFF whenever a cap is in force, compose the file in a memory
stream and hand it over only when it is complete (a save with no cap is not held
twice). The cost is the file held once more, and a memory stream used as the
destination grows inside the call and is counted too, so saving to one holds the
file twice, once staged and once delivered. A failing sink is still reported as the
error it is, and can leave a partial file; the cap cannot. (A memory stream that
already held bytes before the call is charged in full when it first grows inside
it, because the library cannot tell what it held.)

What a save holds, measured on an incompressible RGBA8 picture of 192 &times; 160
(a 122,880-byte raster) with the destination a memory stream, in multiples of
that raster: JPEG 1.1, BMP 2.1, TIFF 2.1 (3.1 with PackBits or LZW), WebP lossy
2.3, GIF 3.4, ICO 3.4 (at 128 &times; 96), WebP lossless 7.8, PNG 9.4 (10.4
when the raster is premultiplied, which adds a straight copy) and TIFF with
Deflate 9.5. Most of PNG's and Deflate TIFF's is the Deflate encoder's own
working memory, about 840 KiB whatever the picture (a TIFF save holds one
encoder at a time, for one strip after another); past it they grow by about
2.6 and 2.0 rasters. Until 2026-11-29 the compress library's encoders were
counted nowhere, and these read PNG 2.6 and GIF 2.9. The working set grows with the picture, so a document
loaded with the two-gibibyte default reaches the cap in a lossless WebP save at
a raster of about 270 MB (about 67 megapixels of RGBA8) and in a PNG save at
about 800 MB; a picture past that needs a document loaded with a larger
`max_memory`. A compressible
picture holds less. `tests/unit/test_save_memory.cpp` measures these.

`max_metadata_size` at zero is a four-mebibyte guard, because the alternative is that a caller who never
thought about metadata has no bound on it at all. It is also the only cap that
can see an accumulated *total*: `max_chunk_size` bounds one segment as it sits
in the file, and a file of many comment segments - each within that cap -
accumulated without bound before this was honoured.

The two over-size cases are answered differently on purpose. Past a cap the
caller set is `GIMG_ERR_LIMIT`, because they asked to be told. Past the
built-in guard, with no cap set, the object is dropped and the image loads
untagged: a profile larger than any real profile means the file is describing
something other than its own colour, and the picture is not wrong.

`max_recursion` was removed. It was declared for a TIFF codec that did not
exist; that codec exists now and walks SubIFDs with an iterative loop one
level deep, bounded in total by `max_frame_count`, so there is no recursion
depth to cap. A field nothing reads is not a promise.

The compress library’s DEFLATE decoder may use a separate limit (e.g. `limits.max_output_bytes`) for decompression; the image library passes limits where applicable.

### The defaults are finite, and lifting one is a decision the caller makes

`gimg_limits_default()` sets every field past the header to zero, a `NULL`
`limits` pointer means the same thing, and zero means the library's default:

| Field | Default at zero |
|---|---|
| `max_decoded_pixels` | `GIMG_DEFAULT_MAX_DECODED_PIXELS`, 2^25 (8192 &times; 4096, about 33.5 megapixels), which is `GIMG_DEFAULT_MAX_MEMORY / 64` |
| `max_memory` | `GIMG_DEFAULT_MAX_MEMORY`, two gibibytes live at once |
| `max_metadata_size` | a four-mebibyte guard (over it, the object is dropped) |
| `max_frame_count`, `max_chunk_size` | each codec's own built-in bound: 65536 frames for APNG and GIF, 1024 for WebP, 4096 directories for TIFF; `max_chunk_size` is the stream's own length (64 MiB when it has none) |

**An image is a header that names a size, so a file of a hundred bytes can
ask for as much memory as its fields allow.** A BMP of 118 bytes can name a
46340 &times; 46340 picture at 32 bpp, about 8.6 GB; a 78-byte JPEG or a
69-byte PNG can name 65535 &times; 65535, about 17 GB. With the defaults each
of those is `GIMG_ERR_LIMIT` before anything is allocated.

The defaults used to be "no limit", on the reasoning that a library cannot
know whether it is decoding a thumbnail or a satellite image. That made the
documented way to call the library the unbounded one, and every caller who
did not read this page was exposed. The defaults now cover a picture of 2^25
pixels in any format. A larger one needs `max_decoded_pixels` raised (and,
past what the table below allows for its path, `max_memory` too) or set to
`GIMG_LIMIT_NONE`, and a service reading files it did not produce should set
them lower: **set `max_decoded_pixels` to whatever your largest legitimate
input needs.**

### How the pixel default and the memory default relate

The two defaults are set together, so that the pixel cap is a promise the
memory cap keeps: **a picture of up to `GIMG_DEFAULT_MAX_DECODED_PIXELS`
pixels, of up to four channels, that a codec accepts loads and decodes under
`GIMG_DEFAULT_MAX_MEMORY`**, on every decode path and at every shape the
format allows. The pixel default is the memory default divided by 64, the
most bytes a pixel is allowed to cost on any path, and
`tests/unit/test_default_limits_fit.cpp` holds every path to that: it measures
each path's peak (the smallest `max_memory` the load and the decode succeed
under) at moderate sizes in three shapes, square and the widest and tallest
the format allows, and checks that the worst of them, scaled to the pixel cap,
fits.

What a path costs at its worst shape, in bytes per pixel of the picture (the
test's table gives every path and the reason for each figure):

| Path | Bytes a pixel, worst shape | Where they go |
|---|---|---|
| JPEG 8-bit, baseline or arithmetic | 4 to 11 | the raster and one plane per component (Y and two quarter planes for 4:2:0) |
| JPEG progressive, lossless or 12-bit | 12 to 22 | the loader's working-set check, 4 bytes a sample per component; coefficients at 2 bytes a sample, planes and the raster beside them |
| JPEG hierarchical | 24 | the loader's check, 8 bytes a sample per component |
| PNG | 17 to 24 | at one column, a raster row padded to 16 bytes and the scanlines; square, 8 for RGBA8 and 16 for RGBA16 |
| Animated PNG | 52 | at one column, the canvas, the saved canvas and the frame, 16 each; square, 16 |
| TIFF | 4 to 33 | 32.3 for a one-column page of 32-bit RGBA in one Deflate strip: a raster of 16, the expanded strip of 16 and the decoder's own 41 KiB |
| TIFF LogLuv | 20 | an RGBAF32 raster, 16, and the block's codes, 4 |
| WebP | 6 to 11 | the raster, the YUV planes or the ARGB image, and for an animation the canvas |
| GIF | 8 | the raster, the index plane and the canvas |
| BMP | 16 | at one column (4 square): the raster, the rows read where they lie |
| ICO | 202 | an entry is at most 256 &times; 256; a PNG one costs 39 a pixel and the Deflate decoder's own 41 KiB, which over the 256 pixels of a one-row entry is 163 more, so at most 13 MB |
| Any of these turned by its metadata | twice its raster, if more | the turned copy beside the raster |

The figures carry a margin of 2^(1/3) where the peak grows in steps, and fixed
costs counted at 2^16 to 2^18 pixels, so they are bounds rather than exact
costs. One fixed cost is the decompressor's own working memory (41 KiB for
Deflate), which has been counted since 2026-11-29.

A raster's rows are padded to 16 bytes, so a picture one pixel wide costs 16
bytes a pixel in its raster alone whatever its format; that is why the
one-column shape is the worst for PNG, TIFF and BMP, whose pictures may be that
tall, and not for JPEG, WebP or GIF, which cap the height. A turn the metadata
asks for (an Exif orientation of 5 to 8, or a mirror) holds the picture twice
while it is made.

Until 2026-11-29 the pixel default was 2^28 and the two did not agree: a
square 16-bit PNG of that many pixels needs four gibibytes to decode, a
progressive JPEG three, and either was refused by the memory cap that the
pixel cap had admitted it past. The memory default was not raised to meet the
pixel default; the pixel default was lowered to meet it.

Outside the promise:

- A JPEG frame of five or more components, which this library decodes to a
  multi-channel raster: its working set grows with the component count, and
  the loader refuses one whose estimate passes `max_memory` before it
  allocates.
- A file much larger than its picture. A load holds the file's coded data (a
  TIFF load holds the whole file), whose size is the file's: a long animation,
  a multi-page TIFF or a tiled TIFF whose tiles are mostly padding can be
  refused at load under the memory default though each picture in it would
  decode. The load of a file holding one picture is inside the promise, and
  the test measures it on pictures of noise, which code as large as samples
  get (LZW makes noise about a third larger than it was).

A caller decoding only paths that cost less may raise `max_decoded_pixels`
alone, by the ratio of 64 to the path's figure in the table, and keep the
memory default.

Limits set on the **load** are remembered and applied to a later **decode**
that carries none of its own, so setting them once at load is enough - and the
save paths, which re-decode their source item and have no options to pass on,
are covered by the same fallback. They are also what a **save** is held to
unless `GIMG_Save_Options.limits` is given, which overrides them whole (a zero
field is the default and `GIMG_LIMIT_NONE` lifts the cap, as at load): a service
that loads with a small `max_memory` saves under the same one. A document built
in memory remembers none and is held to the default two gibibytes, so a caller
writing a file whose staging passes that (a 4.7 GB TIFF, say) passes limits with
`GIMG_LIMIT_NONE` or a cap that fits. A save reads only `max_memory`: the pixel,
frame, metadata and chunk caps bound what a file can make a reader allocate, and
a writer is handed a raster that already exists, so they are ignored.

## Strict loads and decodes

`GIMG_Load_Options.strict` and `GIMG_Decode_Options.strict` decide whether the
recoveries a load or a decode makes are failures; see
[What a decode or a load recovers from](#api_options_decode_diagnostics).

A part of the file left out because **the memory for it was refused**, or
because it is past the call's limits, is not a recovery: nothing is wrong with
the file. A lenient call that can return what was asked without the part (a
JPEG's thumbnail, a PNG's iCCP profile) goes on and says what it left out in a
warning; a strict call fails with `GIMG_ERR_OOM` (or `GIMG_ERR_LIMIT`, and
`GIMG_ERR_LIMIT` too for an allocation `max_memory` refused), that sentence its
`GIMG_DIAG_ERROR`, exactly as it does for an allocation anywhere else. Until
2026-11-29 a strict call refused both as `GIMG_ERR_CORRUPT`, telling the caller
a good file was damaged and that more memory would not help. They replaced `GIMG_Strictness`, an
enumeration of three levels that no codec read, whose zero value asked for the
strictest and whose third level ("more heuristics") had no defined meaning.

> **Where diagnostics come from.** `gimg_doc_load()` takes a
> `GIMG_Diagnostics *` and every refusal in every codec appends at least one
> item saying which rule was broken - checked over the fuzz corpus by
> `tests/unit/test_refusal_reasons.cpp`, which asserts it for every refused
> file rather than for a sample - and every recovery a load makes appends a
> warning. A decode reports its recoveries through
> `GIMG_Decode_Options.diagnostics`.

## Save report

**GIMG_Save_Report** (see `ghoti.io/image/codec.h`): Output of `gimg_doc_save()`, which every writer accepts as NULL when the caller wants nothing back (the file is the same either way). Made by `GIMG_SAVE_REPORT_INIT` or `gimg_save_report_default()` (see [Initialising options and limits](#api_options_struct_header)); a report made any other way is refused with `GIMG_ERR_INVALID` before anything in it is read or written. Contains `bytes_written`, filled by every save that accepts the report, and `diagnostics`: NULL asks for nothing, and a pointer to an initialized **GIMG_Diagnostics** receives one warning for each kind of metadata the document holds that the file does not, and one when the file has no alpha channel and the picture has transparency to lose (see [What a save could not carry](#api_options_save_loss)) - and one, not a loss, when a thumbnail had to be written in another form than it came in - or, from a save a writer refused for something its format cannot hold, the one error that says what (see [Why a save was refused](#api_options_save_refusals)).

## Result and diagnostics

- **GIMG_Result** — Result codes (e.g. `GIMG_OK`, `GIMG_ERR_FORMAT`, `GIMG_ERR_LIMIT`, `GIMG_ERR_CORRUPT`). See `ghoti.io/image/core.h`.
- **GIMG_Diagnostics** — List of **GIMG_Diagnostic** items (codec name, offset, chunk/tag id, severity, recommended action, and the item and part concerned - `item_index`, `part_index`, `GIMG_DIAG_NO_INDEX` where they do not apply). Filled by `gimg_doc_load()` (the rules a refused file broke, and the recoveries it made), by `gimg_item_decode()` through `GIMG_Decode_Options.diagnostics` (the recoveries a decode made, see [What a decode or a load recovers from](#api_options_decode_diagnostics)) and by `gimg_doc_save()` through `GIMG_Save_Report.diagnostics` (the metadata a save could not carry). See [What a decode or a load recovers from](#api_options_decode_diagnostics). **A list is never left short.** A load or a decode that would succeed but could not append a diagnostic (the list's allocator refused to grow it) fails with `GIMG_ERR_OOM` and returns nothing; a save makes room for every metadata-loss warning it could append before its writer runs, so a list that cannot grow refuses the save before a byte is written. A call that fails for its own reason keeps that result, and its list may then lack the reason. Until 2026-11 the loaders dropped such a diagnostic and succeeded. **Lifecycle:** Make the list with `GIMG_DIAGNOSTICS_INIT` or `gimg_diagnostics_default(d)` (see [Initialising options and limits](#api_options_struct_header)); a list made any other way is refused with `GIMG_ERR_INVALID` by every call it is passed to. To grow it through an allocator of your own, set its `allocator` field before the first append (NULL is the default); growth and release use the same one. When done, call `gimg_diagnostics_clear(d)` to free the entries and keep the list usable, or `gimg_diagnostics_destroy(d)` to free them and zero the whole struct, header included, after which it must be initialised again before it is used. Callers must call clear or destroy to avoid leaks.

<a id="api_options_diagnostics_functions"></a>
### Diagnostics API (lifecycle)

| Function | Description |
|----------|-------------|
| `GIMG_DIAGNOSTICS_INIT`, `gimg_diagnostics_default(d)` | Make an empty list: the header, no entries, the default allocator. The function form overwrites what `d` held without freeing it. Until 2026-11 `gimg_diagnostics_init(d, allocator)` took the allocator and a zeroed struct was a valid list; now `gimg_diagnostics_init(d, size)` is what the macro calls, and the allocator is the `allocator` field. |
| `gimg_diagnostics_append(d, ...)` | Append one diagnostic, with `item_index` and `part_index` set to `GIMG_DIAG_NO_INDEX`; grows list using d's allocator. Returns GIMG_OK, GIMG_ERR_OOM, or GIMG_ERR_INVALID for a NULL list or one its initialiser did not make. |
| `gimg_diagnostics_clear(d)` | Free the entries, set count/capacity to 0. Idempotent if empty. Header and allocator unchanged so append can be used again. A list its initialiser did not make is left untouched. |
| `gimg_diagnostics_destroy(d)` | Same as clear, then zero the whole struct, header and allocator included. The struct can be discarded, or initialised again to be reused. |

<a id="api_options_error_handling"></a>
### Error handling

When to return which result code, when to append diagnostics, and how output parameters behave on error.

### Result codes (GIMG_Result)

| Code | When to use |
|------|-------------|
| **GIMG_OK** | Operation succeeded. |
| **GIMG_ERR_IO** | Stream read/write/seek failed; underlying I/O error. |
| **GIMG_ERR_FORMAT** | Unrecognized format, invalid signature, or structurally invalid (e.g. invalid IHDR field combination). Use when the data is not the expected format or violates format structure. |
| **GIMG_ERR_UNSUPPORTED** | Format recognized but feature not supported (e.g. compression method, bit depth, or option). Use when the format is valid but the library cannot handle this variant. |
| **GIMG_ERR_LIMIT** | A configured limit was exceeded (e.g. max_chunk_size, max_decoded_pixels, max_frame_count). Use when the operation would exceed a safety or resource limit. |
| **GIMG_ERR_CORRUPT** | Data is corrupt or invalid for the format (e.g. CRC mismatch, truncated chunk, invalid DEFLATE, invalid filter). Use when the format is correct but the payload is damaged or inconsistent. |
| **GIMG_ERR_OOM** | Allocation failed. Use when malloc/realloc or allocator callback fails. |
| **GIMG_ERR_INTERNAL** | The library's own invariant failed: a bug in it. Never a caller's argument, a file's bytes or a limit; no argument a caller can pass produces it. |
| **GIMG_ERR_INVALID** | A caller-supplied argument is wrong: NULL where a pointer is required, a zero size or one that leaves the object it describes, an index or enum value out of range, an option value its field does not define, two arguments that must agree and do not (rasters of different formats, a stream of the wrong direction), an object in a state the call cannot start from (an item with no raster and nothing coded behind it), or an options, limits, diagnostics or callbacks struct not made by its initialiser ([Initialising options and limits](#api_options_struct_header)). Returned before the call does anything else. Until 2026-11 most of these were GIMG_ERR_INTERNAL. |

Guideline: Prefer the most specific code that fits (e.g. GIMG_ERR_CORRUPT for bad CRC, GIMG_ERR_LIMIT for pixel count overflow) so callers can handle errors appropriately.

### Calls that change an object, and those that do not return a result

**Every call that changes an object returns a GIMG_Result**, and so does every
query that answers through out-parameters. That takes in the document and item
setters and clearers (`gimg_item_set_role()`, `_set_dispose_op()`,
`_set_blend_op()`, `_set_frame_delay()`, `_set_hotspot()`, `_set_raster()`,
`gimg_item_share_doc_meta()`, `gimg_doc_set_loop_count()` and its clear,
`gimg_doc_set_background_color()` and its clear,
`gimg_doc_set_pixel_aspect_ratio()` and its clear,
`gimg_item_set_pixel_aspect_ratio()`, its clear and
`gimg_item_share_doc_pixel_aspect_ratio()`), the common-metadata setters
`gimg_meta_common_set_orientation()` and `gimg_meta_common_set_dpi()`, and the
queries `gimg_item_frame_delay()`, `gimg_item_hotspot()`,
`gimg_meta_common_dpi()` and `gimg_stream_output_buffer()`. Each is declared
`GIMG_NODISCARD` and returns `GIMG_ERR_INVALID` - having changed nothing, and
written nothing through an out-parameter - for a NULL object or out-parameter,
an enum value past its enum, a zero term of an aspect ratio, a role's subject
that is not another item of the document, a raster another item holds, or a
stream that holds no buffer of the library's. Until 2026-11 they returned
nothing: such a call was ignored without a word, and an orientation past 8 was
stored, to be dropped by every writer and refused by the decode that applied
it.

**An attached raster is the item's.** `gimg_item_set_raster()` makes the item
the raster's owner: attaching it again changes nothing, attaching it to a second
item is refused, and `gimg_raster_destroy()` of it does nothing, because the
item frees it with its document. Until 2026-11 each of those freed a raster the
item still held.

The functions that still return something else are of four kinds, and none can
be handed a mistake that goes unreported:

| Kind | What a wrong argument does |
|------|----------------------------|
| Accessors that return their answer (`gimg_raster_width()`, `gimg_item_role()`, `gimg_doc_item()`, `gimg_doc_loop_count()`, ...) | The argument a caller can get wrong is the object, and an index. A NULL object, or an index out of range, answers what each documents: a value no real answer is (a width of 0, a NULL format or item, `GIMG_STREAM_SIZE_UNKNOWN`), or the answer for an object with nothing set. Nothing changes, so nothing is lost. |
| Initialisers (`*_init`, and the `*_default` macros that call them) | A wrong `struct_size` leaves a header every call taking the struct refuses with `GIMG_ERR_INVALID`, so the first call that would have used it reports it. NULL does nothing. |
| Releasers (`*_destroy`, `gimg_diagnostics_clear()`) | NULL is nothing to release. A list its initialiser did not make, a raster an item holds and a codec the registry holds are left alone. |
| Per-sample conversions (`gimg_bitdepth_*`) | Every input has an answer: a 12-bit sample above 4095 is full scale. `gimg_bitdepth_12_to_16()` wrapped it to its low twelve bits until 2026-11. |

### Diagnostics

- **When to append:** Append a diagnostic when the failure is recoverable or informative and the caller passed a non-NULL diagnostics pointer (e.g. chunk CRC error, limit exceeded, unsupported feature encountered). Load/save/decode may append zero or more items before returning an error.
- **Severity:** Use GIMG_DIAG_ERROR for conditions that cause the function to return an error; use GIMG_DIAG_WARNING for a recovery when the function still returns GIMG_OK, which is what it does unless `strict` is set.
- **recommended_action:** Optional string (e.g. "increase max_chunk_size") to suggest a remedy; stored by reference, may be NULL.

### Output parameters on error

On any error return, **output (out) parameters** (e.g. `GIMG_Doc ** out_doc`, `GIMG_Raster ** out_raster`) are left **unchanged** unless otherwise documented: the caller’s pointer is not written to, so any previous value remains. The implementation must not leak: if it allocated an object before failing later, it frees that object before returning. Callers should not rely on partial fills; on error they should treat all out parameters as unchanged and not use any partially filled state.

<a id="api_options_animation"></a>
### Animation (item frame API)

For multi-frame formats (APNG, GIF, WebP), each **GIMG_Item** carries frame
timing and compositing hints. Defined in `ghoti.io/image/doc.h`:

- **Frame delay:** `gimg_item_frame_delay()` / `gimg_item_set_frame_delay()` — numerator and denominator (e.g. fcTL `delay_num`/`delay_den`, ANMF duration as ms/1000). Delay in seconds = num/den; den 0 is treated as 100 when writing APNG.
- **Dispose:** `gimg_item_dispose_op()` / `gimg_item_set_dispose_op()` — **GIMG_Dispose_Op**: `GIMG_DISPOSE_NONE`, `GIMG_DISPOSE_BACKGROUND`, `GIMG_DISPOSE_PREVIOUS`. How to clear the frame region before the next frame. WebP ANMF has no PREVIOUS, so a WebP save asked for it returns `GIMG_ERR_UNSUPPORTED`. Dispose-to-background clears to transparent.
- **Blend:** `gimg_item_blend_op()` / `gimg_item_set_blend_op()` — **GIMG_Blend_Op**: `GIMG_BLEND_SOURCE`, `GIMG_BLEND_OVER`. How to composite the frame over the canvas. A WebP save writes do-not-blend: the rectangle is the pixels that should appear.

Alongside them, the **document** carries how many times the animation asks to
be played, because that is where the animated formats put it - GIF in a
NETSCAPE2.0 Application Extension, APNG in `acTL`'s `num_plays`, WebP in ANIM:

- **Loop count:** `gimg_doc_loop_count()` / `gimg_doc_set_loop_count()` /
  `gimg_doc_clear_loop_count()`. Three states, not two. `gimg_doc_loop_count()`
  returns 1 when the document declares a count and writes it to the out-param,
  or 0 when it declares none, leaving the out-param untouched. A declared count
  of **0 means repeat forever**, which the animated formats agree on; "declares none"
  is a separate answer, and what to do about it is the player's policy. A GIF
  with no NETSCAPE2.0 block is shown once by every browser, and that convention
  is deliberately not applied here, so that a caller can tell a convention from
  a reading. `gimg_doc_copy()` carries the count; writing it back out is the
  caller's to do through the format's save option.

The document also carries two things about the screen a file is drawn on,
neither of which this library applies - both are reported so that a caller who
wants to honour them can:

- **Background colour:** `gimg_doc_background_color()` / `set` / `clear`.
  Reported as RGBA rather than as the index GIF states (89a 18) or the bKGD
  PNG states (11.3.4.1), because once a raster is decoded the palette an index
  referred to is gone. Filled by GIF (resolved through the Global Color Table),
  by PNG from bKGD, and by WebP from the ANIM chunk; JPEG and BMP have no field
  for one. **The alpha is part of the answer**: GIF cannot leave the field out,
  so an encoder says "nothing is behind this" by naming an entry its first
  frame marks transparent, and that arrives as the colour at alpha 0. **Nothing
  paints it** unless `gif_background` asks - a GIF decodes onto a transparent
  canvas, matching every viewer real files were authored against, and of the
  PNG decoders in common use only ImageMagick composites onto a bKGD at all.
  WebP dispose-to-background clears to transparent rather than painting the
  ANIM colour. Setting or clearing it reaches the file: GIF repoints its index
  and adds a table entry if it must, PNG writes or removes the chunk, and a
  format that cannot state the colour asked for writes nothing rather than the
  nearest thing it could say.
- **Pixel aspect ratio:** `gimg_doc_pixel_aspect_ratio()` / `set` / `clear`,
  as a width-over-height ratio; the document's is its first item's, and an
  item may state its own (`gimg_item_pixel_aspect_ratio()`, see
  [Per-item metadata](#api_options_item_meta)). This is "is a pixel square", which is not a
  physical density: GIF states it in its Pixel Aspect Ratio byte and PNG in
  `pHYs` when the unit specifier says "aspect ratio only", and a density from
  either arrives separately through `gimg_meta_common_dpi()`. A ratio of 1/1 is
  a real answer and is distinguished from the file having said nothing.
  A pixel twice as wide as it is tall is 2/1 in every format. GIF's byte is
  that quotient ((N + 15) / 64, 89a 18). PNG `pHYs` unit 0 (11.3.4.3), the
  JFIF density with units 0, and TIFF XResolution/YResolution with
  ResolutionUnit 1 (TIFF 6.0 section 8) are pixels per unit along X and along
  Y, so a pixel is 1/X wide and 1/Y tall and the ratio is Y/X: the 2/1 pixel
  is written X 1, Y 2 and read back as 2/1. (Until 2026-11-28 PNG and JPEG
  read and wrote X/Y, the inverse of GIF and TIFF.) Equal densities in a JFIF
  or TIFF header are the "nothing to say" both formats are written with, and
  are not reported as a 1/1 ratio. WebP, BMP and ICO cannot state a ratio;
  BMP's `biXPelsPerMeter`/`biYPelsPerMeter` are a resolution and arrive as
  one.

Codecs that support animation (GIMG_CAP_ANIMATION) set these on load and read them on save.

<a id="api_options_raster_formats_12bit"></a>
### Raster formats (12-bit)

**GIMG_PIXEL_GRAY12** and **GIMG_PIXEL_RGBA12** (see `ghoti.io/image/raster.h`): 12 bits per channel, stored as **uint16_t per sample** with value in **0..4095** (clamped; no left-shift in the raster). Used for codecs that support 12-bit precision (e.g. JPEG 12-bit). Conversion to/from 8- or 16-bit uses the library bit-depth API (`gimg_bitdepth_*`, `gimg_ops_convert_bit_depth`).

<a id="api_options_raster_formats_float"></a>
### Raster formats (float)

**GIMG_PIXEL_RGBAF32** and **GIMG_PIXEL_GRAYF32**: one C `float` per channel, linear light, never clamped - above 1 is brighter than the reference white, below 0 is outside the gamut, and the raster's `GCOL_Color_Info` says what 1 means. They exist for samples no integer can hold. A `GIMG_CHANNEL_FLOAT` format at any width but 32 is refused by `gimg_raster_create()`.

What accepts them:

| Operation | Float raster |
|-----------|--------------|
| flips, rotations, `gimg_ops_apply_orientation`, `gimg_ops_crop`, `gimg_raster_copy`, `gimg_ops_composite` with `GIMG_COMPOSITE_SOURCE`, `gimg_ops_convert_pixel_format` to the same format | moved bit for bit |
| `gimg_ops_raster_equal` | compared by bits (a NaN equals itself; 0.0 is not -0.0) |
| `gimg_ops_transform_color` | transformed in float, unbounded, into a float raster of the destination's model (littleCMS's convention); `GCOL_TRANSFORM_CLIP` clips it |
| resize, `GIMG_COMPOSITE_OVER`, bit-depth and pixel-format conversion, premultiply, colour counting, palettes, quantize | `GIMG_ERR_UNSUPPORTED` |
| every encoder | `GIMG_ERR_UNSUPPORTED` |

Turning one into an integer raster is a tone-mapping decision, and this library leaves it to the caller. A transform does not make it: a float result keeps values above 1.

<a id="api_options_color_info"></a>
### Color info (GCOL_Color_Info)

**GCOL_Color_Info** (see `ghoti.io/image/color.h`) is attached to a raster and describes how to interpret color: the gamut, transfer, rendering intent, optional ICC profile, and (for CMYK rasters) channel polarity. Load and save **describe and carry** colour; they do not remap samples. Remapping is `gimg_ops_transform_color`, which parses `icc_bytes` (or uses stated gamut+transfer) through libs/color. Its refusals keep libs/color's meaning: a destination that does not state a usable space (no profile and no primaries, white and transfer; a CMYK profile with no polarity), or a destination description that cannot be one, is the caller's `GIMG_ERR_INVALID`; `GIMG_ERR_UNSUPPORTED` is kept for what libs/color does not implement (perceptual or saturation intent without the tables) and for a source that states no description, which is refused rather than guessed. Until 2026-11 all of these were `GIMG_ERR_UNSUPPORTED`.

**`gimg_raster_set_color_info` refuses a description that cannot be one** with `GIMG_ERR_INVALID`, and the raster keeps the description it had. It judges by the same rule as the transform, the profile included (it parses one to find out; one libs/color parses but does not implement, or one past libs/color's default limits, is kept). So a raster never holds such a description, from a caller or from a decoder, and every operation's check of a raster's description is an invariant: the transform's source side, `gimg_ops_resize` under `GIMG_RESAMPLE_SPACE_LINEAR` and `gimg_ops_convert_pixel_format` from CMYK keep their checks as defence, and a failure there is `GIMG_ERR_INTERNAL`. Until 2026-11-30 the setter stored any description, those three answered `GIMG_ERR_INVALID` for one, and the writers wrote it (a JPEG profile synthesized from it, the profile bytes in a WebP or TIFF, PNG chunks). The linked profile path is not judged: it is bytes as a file stored them.

A description that cannot be one is the same thing wherever it is judged: a white point or primary whose y is not above zero or whose coordinates are not finite; three primaries on one line, or a white on the line through two of them (the gamut then has no inverse); a `GCOL_TRANSFER_GAMMA` exponent, or a `GCOL_TRANSFER_PARAMETRIC` curve's exponent, outside 0.01 to 100 (libs/color would apply no curve at all for a gamma of zero; libpng applies none outside that range, and the range is symmetric under the reciprocal, so a PNG `gAMA` is held to the same chunk values whichever exponent it is read as; until 2026-11 any exponent above zero was used); any number in the description that is not finite, whether or not the conversion reads it (an unstated white point, the parametric terms beside a gamma); a transfer, reference, sample scale, rendering intent or CMYK polarity past its enum, whether or not the conversion reads it (until 2026-11 only the transfer was judged, and a polarity only on a CMYK path); an `icc_size` with no `icc_bytes`, or bytes with no size; a white or black luminance that is negative, or a stated black luminance that is not below a stated white; profile bytes that are not an ICC profile (libs/color's `GCOL_ERR_FORMAT`, which was `GIMG_ERR_UNSUPPORTED` until 2026-11); a damaged profile, one whose size or a tag does not fit (libs/color's `GCOL_ERR_CORRUPT`, which was `GIMG_ERR_CORRUPT` until 2026-11: the bytes are the caller's argument, and a damaged profile in a file is left out at load, so it never reaches a transform); and a matrix/TRC profile whose white point, colorants or curves are any of these. A profile libs/color parses but does not implement, or that is past its limits, stays `GIMG_ERR_UNSUPPORTED` or `GIMG_ERR_LIMIT`. The two other operations that read a raster's description judge it by the same rule, as defence (above): `gimg_ops_resize` under `GIMG_RESAMPLE_SPACE_LINEAR` (an unusable transfer was `GIMG_ERR_UNSUPPORTED` until 2026-11, then `GIMG_ERR_INVALID` until 2026-11-30) and `gimg_ops_convert_pixel_format` from CMYK (a polarity past its enum read as unstated, `GIMG_ERR_UNSUPPORTED`, until 2026-11, then `GIMG_ERR_INVALID`).

**The decoders never hand over a description no transform could use.** What a file states about its color that cannot be one - a white point or primary whose y is not above zero, three primaries on one line, a white on the line through two of them, profile bytes that are not an ICC profile or are damaged, a matrix/TRC profile whose white, colorants or curves are any of these - is left out of the raster's color info when the file is read, with a recovery (a `GIMG_DIAG_WARNING` naming the chunk or tag), which a strict load or decode refuses with `GIMG_ERR_CORRUPT`. What is left out, per format: a TIFF WhitePoint (318) or PrimaryChromaticities (319) that is not usable, and the primaries when the two together have no inverse (a Lab page's WhitePoint, the reference white of its conversion, is refused at load when its y is zero, as before; a LogLuv page attaches neither); a PNG cHRM, as a whole, whose white and primaries are not usable (a gAMA beside it still speaks), and an iCCP whose profile is not usable (the sRGB, cHRM and gAMA below it in priority then speak, as for a malformed iCCP or one that does not inflate, and below a cICP that is not understood); a PNG gAMA outside 0.01 to 100 (the cHRM beside it is kept); a BMP's bV4Endpoints (the gamma beside them is kept), a BMP's bV4Gamma outside 0.01 to 100 (the endpoints beside it are kept), and a BMP's embedded profile or the bytes an `icc_resolver` returned for a linked one; a JPEG's APP2 profile; a WebP's ICCP profile; and a TIFF ICC profile (34675). The TIFF, BMP, JPEG and WebP checks are made at load and the PNG ones at decode, where PNG reads its color chunks. A JPEG's APP2 segments and a WebP's ICCP chunk stay in the document's raw blocks as the file holds them, and a PNG's iCCP, cHRM and gAMA in its chunk list, so a save into the same format still writes them back as they were; every other save, and a TIFF or BMP save of a TIFF or BMP (those codecs keep no raw copy of a color tag or profile), reads the profile from the raster, and so no longer writes one that is not usable. A raw block is the file's segment or chunk under its own tag, kept as the file holds it, and says nothing about whether its bytes are a profile: only the raster's color info reports a profile, and it never reports bytes that are not one. Until 2026-11 every decoder kept what it read, so a file with a zero y decoded to a raster whose transform answered `GIMG_ERR_INVALID` - the caller's argument - to a caller who had only loaded a file, and a "profile" of junk bytes answered `GIMG_ERR_UNSUPPORTED`. So a transform's `GIMG_ERR_INVALID` is always about something the caller stated, its destination; a description the caller tries to set on a raster is refused by the setter itself.

| Field | Description |
|-------|-------------|
| `gamut` | **GCOL_Gamut** — the white point and three primaries as CIE 1931 *x,y*, exactly as the file stated them. |
| `primaries_stated` / `white_stated` | Which halves of `gamut` the file actually stated. Independent in both directions: a BMP V4 header carries three endpoints and nowhere to put a white point, and a TIFF may carry WhitePoint (318) without PrimaryChromaticities (319). **`primaries_stated` is the flag meaning "there is a gamut here"** — three primaries are what make one, and a writer needing a gamut tests that one. Read these rather than comparing coordinates against zero. |
| `transfer` | **GCOL_Transfer** — linear, sRGB, gamma, a parametric curve, BT.1886, PQ, HLG, a table, a curve for each channel, or unknown. |
| `transfer_samples` / `transfer_sample_count` | The table when `transfer` is **GCOL_TRANSFER_SAMPLED**. A raster holds its own copy. |
| `channel_curves` | The red, green and blue curves when `transfer` is **GCOL_TRANSFER_PER_CHANNEL**. A raster holds its own copy of their tables. |
| `transfer_params` | The seven ICC `parametricCurveType` terms `{g, a, b, c, d, e, f}` when `transfer` is **GCOL_TRANSFER_PARAMETRIC**. |
| `gamma_value` | Used when `transfer` is **GCOL_TRANSFER_GAMMA**. |
| `reference` | **GCOL_Reference** — whether the sample describes light a display emits or light as it was in the scene. |
| `sample_scale` | **GCOL_Sample_Scale** — whether the sample is a fraction of an unstated white or an absolute measurement. Independent of `reference`: PQ is display-referred *and* absolute, HLG is scene-referred and relative. |
| `white_luminance` | cd/m² of a full-scale sample, or 0 when unstated. Meaningful when `sample_scale` is absolute. |
| `intent` | **GCOL_Rendering_Intent** — written into an ICC profile's header and into a BMP V5 header. A value outside the four ICC names is written as perceptual. |
| `icc_bytes` / `icc_size` | Optional ICC profile; library does not take ownership on the struct. Codecs copy it onto the raster. Carriage leaves it opaque; `gimg_ops_transform_color` parses it when converting samples. |
| `cmyk_polarity` | **GCOL_CMYK_Polarity** — interpretation of CMYK channel values. Relevant when the raster format is a CMYK one (**GIMG_PIXEL_CMYK8**, **CMYK12**, **CMYK16**). A TIFF separated page whose inks are not CMYK (InkSet 2) decodes to a `GIMG_CHANNEL_UNKNOWN` raster of one channel per ink and states `GCOL_CMYK_POLARITY_REFLECTION` there too: every channel is an ink's coverage, 0 for none. A TIFF's DotRange is already applied to such samples, as WhiteIsZero is complemented, so the polarity holds whatever range the file used; see [TIFF](formats/tiff.md). |

### Naming a gamut

The struct stores coordinates and never a name, so a name and coordinates
cannot disagree. Ask for the name instead:

| Function | Answers |
|----------|---------|
| `gcol_gamut_identify(&info->gamut, GCOL_GAMUT_TOLERANCE_DEFAULT)` | Which named space these coordinates are, or **GCOL_PRIMARIES_UNKNOWN** |
| `gcol_gamut_named(named, &gamut)` | The coordinates of a named space |
| `gcol_color_info_set_gamut(&info, named)` | Stores a named space's coordinates |

`gcol_transfer_conventions()` answers the other half: the reference, scale and
peak luminance a named transfer implies. PQ is defined against an absolute
10000 cd/m² and HLG against scene light, so for those the curve settles all
three. **LINEAR, GAMMA and PARAMETRIC settle none of it** — a linear raster
can be scene- or display-referred and the curve does not say which — so the
function returns false and a codec that knows must fill the fields itself.

**GCOL_PRIMARIES_UNKNOWN from `gcol_gamut_identify()` does not mean the colour
was lost.** It means this library has no name for it; every coordinate the
file stated is still in `gamut`, and a writer that can express it writes it
out unchanged. The named spaces are sRGB, Adobe RGB, Display P3, BT.2020 and
ProPhoto.

### Where the model goes on save

`gamut` and `transfer` reach each format differently, because each format
offers something different to say them with.

| Format | With an ICC profile on the raster | With only `gamut` and `transfer` |
|--------|-----------------------------------|--------------------------------------|
| BMP | `BITMAPV5HEADER` with `PROFILE_EMBEDDED` | `LCS_sRGB` only for the whole of sRGB; else a V4 calibrated header (endpoints, which carry no white, and a power-curve gamma) when that states it all; else a synthesized profile, embedded; else what the calibrated fields can say, and a warning |
| PNG | `iCCP` | `sRGB` only for the whole of sRGB (its primaries, white and curve), followed by the `gAMA` 45455 and the `cHRM` 11.3.2.5 recommends beside it, with exactly Table 17's values (so a reader that does not use `sRGB` reads sRGB's gamma and primaries, and one that applies them over it finds them agreeing); else `cHRM` for a gamut (sRGB's primaries included, as PNG 12.2 encourages of an encoder that knows them) and `gAMA` for a power curve when those state it all; else `cICP` for a gamut and curve H.273 names (Display P3 or BT.2020 with the sRGB curve, PQ, HLG), with `cHRM` and, for the sRGB curve, `gAMA` 45455 beside it; else a synthesized `iCCP`, RGB or gray as the image is; else what `cHRM` and `gAMA` can say, and a warning. Coordinates are written as stored, so a space this library cannot name round-trips too |
| JPEG | APP2 `ICC_PROFILE`, split across segments when needed | APP2 carrying an ICC profile **synthesized** to say it |
| WebP | `ICCP` | `ICCP` carrying a synthesized profile, as JPEG's APP2 does; a warning when none can be built |
| ICO | a PNG entry's `iCCP` (`GIMG_ICO_PAYLOAD_AUTO` writes an entry stating colour as PNG) | the PNG entry's chunks, as PNG; a DIB entry has no colour fields and is reported |
| GIF | an ICCRGBG1 Application Extension (ICC.1:2010 Annex B.5) | the same extension carrying a synthesized profile; a warning when none can be built |
| TIFF | ICCProfile (34675) | a synthesized profile on an RGB page, or on a gray one that states no primaries a table could keep; else WhitePoint, PrimaryChromaticities and a TransferFunction table (either of the first two only beside a table, whose default is gamma 2.2), or what of those applies; and a warning for the rest |

**A description changed after a load reaches the file.** A PNG's color chunks,
a JPEG's APP2 profile and a WebP's `ICCP` are written back as the file had them
only while the raster still states what they mean; once its description has
been changed they are left out and the table above applies to the raster's.
The BMP, GIF, ICO and TIFF writers write from the raster in every case.
Editing pixels does not change a description. Until 2026-12-01 those three
writers kept the file's, and the change was lost without a word.

A writer manufactures a profile rather than repeating one only where its
format has nowhere else to say what the raster states: JPEG, WebP and GIF always
(APP2, `ICCP` and the ICCRGBG1 extension are the only places those formats can name a colour space —
there is no `gAMA` or `cHRM` equivalent), and PNG, BMP and TIFF when none of
their own fields states it all (Adobe RGB with the sRGB curve, say). All of
them use one builder, with the rules below. A profile the raster already carries is always written unchanged
in preference to a built one; a model missing either half is written as
nothing; an RGB frame gets an RGB profile and a gray one a gray profile (which
holds a white point and a curve, so a gray raster needs no primaries for one and
those it states are reported), and a CMYK frame gets none. A built profile is read
back before it is written and is used only when it states the raster's model:
libs/color writes the sRGB tone curve for BT.709's camera curve, BT.1886, PQ
and HLG, and until 2026-11-30 such a raster's JPEG said it was sRGB-encoded.
A model that is stated but gets no profile - any of those, or a gamut
libs/color builds none for - is reported in the save report ([What a save could not carry](#api_options_save_loss)), under the ICC profile
row; a raster that states no model has nothing to lose and gets no warning. See
[JPEG](formats/jpeg.md)'s *Color on save*.

**GCOL_CMYK_Polarity** (see `ghoti.io/image/color.h`):

| Value | Meaning |
|-------|---------|
| **GCOL_CMYK_POLARITY_UNKNOWN** | Polarity not specified (default for newly created color info). |
| **GCOL_CMYK_POLARITY_INK** | 0 = full ink, 255 = no ink (Adobe / JPEG file convention). Set by the JPEG decoder for CMYK output. |
| **GCOL_CMYK_POLARITY_REFLECTION** | 0 = no ink, 255 = full ink (reflection; e.g. many design-tool APIs). |

Raster pixels are stored as raw values; `cmyk_polarity` tells consumers (e.g. display or CMYK→RGB conversion) whether to treat 0 as “no ink” or “full ink” when interpreting the channels. The JPEG decoder states it on every four-component frame, whatever the coding process, and the TIFF decoder on every separated page. The writers read it too: each writes its own format's convention (JPEG `INK`, TIFF `REFLECTION`) and complements a raster that states the other, so a stated polarity survives a save in either format as the same picture.

**A raster that states no polarity means one thing to every writer**: 0 is no ink, as `REFLECTION` says, unless `GIMG_Save_Options.cmyk_unstated` is `GIMG_CMYK_UNSTATED_FULL_INK`, which reads it as `INK`. The default is the one the specifications and the outside readers support for samples that do not say: TIFF 6.0 section 16 makes a separated page's 0 no ink (DotRange's default), and Pillow 11.1 and ImageMagick 7.1.1 hold every CMYK image as 0 for no ink, reading an Adobe JPEG's stored samples as their complement (`tests/data/jpeg/cmyk_ljt_sub.jpg`: libjpeg's stored first pixel 0, 7, 12, 0 is 255, 248, 243, 255 to both). So the JPEG writer complements an unstated raster and the TIFF writer writes it as it stands, and Pillow and ImageMagick read both files as the raster's own samples (`TiffInkSave.PillowAndImageMagickReadOneUnstatedRasterAsOnePicture`). Until 2026-11-30 each writer took an unstated raster to be its own file's convention, so one raster was a picture and its negative as JPEG and as TIFF. The conversions (`gimg_ops_convert_pixel_format`, `gimg_ops_transform_color`) still refuse an unstated CMYK raster rather than assume either reading.

`gimg_ops_convert_pixel_format` reads it to convert a CMYK raster to RGBA, which is the only *naive* route from a four-component JPEG into a PNG or a BMP — neither has CMYK. That conversion is each ink as an independent multiplicative filter over white and is **not colorimetric**; it stays so that it agrees with Pillow exactly on every pixel of every CMYK and YCCK fixture in `tests/data/jpeg`. A colorimetric conversion is `gimg_ops_transform_color` toward a destination (commonly sRGB via `gimg_color_transform_options_srgb`). A polarity of **GCOL_CMYK_POLARITY_UNKNOWN** is refused rather than guessed — the two readings are negatives of each other, and the wrong one gives a plausible but inverted picture. No writer performs either conversion on your behalf.

## `jpeg_arithmetic` (save)

Write the frame with the arithmetic entropy coder of ITU-T T.81 Annex D rather
than the Huffman coder of Annex F.  Both are normative parts of the standard and
both produce valid JPEG; the frame header says which (SOF9 rather than SOF0 or
SOF1), and the table specifications are DAC rather than DHT.

Arithmetic coding typically produces a smaller file for the same coefficients -
often noticeably so against the fixed tables of Annex K, which is what this
encoder uses for Huffman - at the cost of being understood by far fewer
decoders.  It is off by default for that reason.

Progressive and arithmetic are independent choices - T.81 Table B.1 has a
marker for each of the four combinations - and both work here, at 8- or 12-bit
precision, with or without restart intervals.

## `jpeg_lossless_predictor` (save)

Write a lossless frame (ITU-T T.81 Annex H, SOF3) rather than a DCT-based one.
0 (the default) writes a DCT frame; 1 to 7 select a predictor from Table H.1 —
1 is the sample to the left, 2 the one above, 3 the one above-left, and 4 to 7
combine them.  Which one compresses best depends on the image; 1 and 4 are the
usual choices.

The reconstruction is exact, so `jpeg_quality` and `jpeg_chroma_subsampling` have no
meaning here and are ignored, and color is stored as RGB rather than YCbCr
because that conversion is not reversible.

Precision follows the raster: 8-bit rasters give P=8, 12-bit P=12 and 16-bit
P=16, all of which Table B.2 permits in a lossless frame.  This is the only way
a 16-bit raster survives a JPEG round trip unchanged — the DCT-based writers
narrow one to 12 bits, because a 16-bit DCT frame does not exist.

`jpeg_restart_interval` is honored but rounded down to a whole number of image
rows.  T.81 does not require a lossless restart interval to begin at the start
of a row, but an interval resets the prediction, and what "the first row of the
interval" means for an interval starting mid-row is not defined anywhere;
implementations resolve that by requiring alignment, and libjpeg refuses to
decode an unaligned one.

Setting this together with `jpeg_progressive` or `jpeg_arithmetic` returns
`GIMG_ERR_UNSUPPORTED`: progression belongs to the DCT-based processes, and
arithmetic lossless is SOF11, which is not implemented.


<a id="api_options_item_meta"></a>
### Per-item metadata

**A document's metadata is its first item's.** `gimg_doc_meta_common()` and
`gimg_doc_meta_raw()` are what a caller showing one picture sees, and what a
writer of one picture writes. Every later item either **shares** it - the
default, and the only thing an item could do before 2026-11-29 - or has
metadata **of its own**, which replaces the document's for that item, common
fields and raw blocks together. Own metadata is the whole statement for the
item: an own raw container without an XMP block says the item has no XMP,
whatever the document has.

| Call | What it does |
|---|---|
| `gimg_item_meta_common(item)`, `gimg_item_meta_raw(item)` | The metadata that describes the item: its own, or else the document's (for the first item always the document's). NULL when there is none. |
| `gimg_item_has_own_meta(item)` | 1 when the item has its own; always 0 for the first item. |
| `gimg_item_ensure_own_meta(item, &raw, &common)` | Gives an item that shares a **copy** of the document's metadata, so that nothing it carries changes until the caller changes it; an item that has its own keeps it. For the first item it is the document's (`gimg_doc_ensure_meta_*`), so a change there reaches every item that shares it. `GIMG_ERR_OOM` leaves the item as it was. |
| `gimg_item_share_doc_meta(item)` | Drops the item's own metadata; it shares the document's again. |
| `gimg_meta_raw_remove(raw, id, tag)` | Removes every block of that id. `gimg_meta_raw_attach()` attaches a second block of an id beside the first, and `gimg_meta_raw_get()` returns the first, so a block is replaced by removing it and attaching the new one. |
| `gimg_meta_raw_count(raw, id, tag)`, `gimg_meta_raw_get_at(raw, id, tag, index, data, &size)` | How many blocks of that id there are, and the one at `index` in the order attached (a loaded file's order); index 0 is what `gimg_meta_raw_get()` returns. A file can hold several segments of one kind - a JPEG's JFXX segments, each with a thumbnail, or a damaged one's second JFIF APP0 or Exif APP1 - and until 2026-11-30 only the first was reachable. `gimg_meta_raw_get_at()` answers `GIMG_ERR_UNSUPPORTED` past the last. |

**Who sets it.** A multi-page TIFF is the one format here whose items each
carry metadata: every page has its own directory of tags. A later page or
level whose kept tags are exactly the first page's shares the document's, and
one that keeps anything else is given metadata of its own ([TIFF](formats/tiff.md) says which tags are kept). No other reader makes any: a GIF's comments,
an APNG's text chunks and a WebP's EXIF and XMP chunks belong to the file, not
to a frame, and an Exif thumbnail's IFD1 is not kept.

**Who writes it.** The TIFF writer writes each page's. Every other writer
writes the document's metadata only, so an item's own metadata is reported as
dropped in the save report ([What a save could not carry](#api_options_save_loss), the *Item metadata*
row) unless the policy removes it. What a TIFF page cannot carry - another
format's Exif, InkNames beside a page that is not of inks - is reported under
its own kind, as for the document's.

**What follows the item.** `gimg_item_decode()` turns a decoded item by the
orientation that describes it, its own when it has some. `gimg_doc_copy()`
copies each item's own metadata, and an item that shares the source's shares
the copy's. `gimg_item_copy()` gives the destination a copy of the source's
own metadata, or leaves it sharing its own document's when the source shares;
a first item as the destination keeps its document's metadata, since an item
copy does not replace a document's. `gimg_doc_set_item_count()` frees the own
metadata of the items it drops, and new items share.

**The pixel aspect ratio is per item too**, by the same model:
`gimg_item_pixel_aspect_ratio()` answers an item's own when it states one (a
ratio, or none: `gimg_item_set_pixel_aspect_ratio()`,
`gimg_item_clear_pixel_aspect_ratio()`), and otherwise the document's, which
is its first item's; `gimg_item_share_doc_pixel_aspect_ratio()` goes back to
sharing. A TIFF page whose ratio is not the first page's is loaded with its
own, and the TIFF writer states each page's. GIF, PNG and JPEG state one ratio
for the file, the document's, and a save through one of them reports an
item's own that differs from it as a dropped pixel aspect ratio (square and
none being one statement). Copies follow the metadata's rule: `gimg_doc_copy()`
copies each item's own, and `gimg_item_copy()` copies the source's own or
leaves the destination sharing, and never replaces a first item's, which is
its document's. Until 2026-11-30 the ratio was the document's alone, and a
TIFF page with another was read with a warning and refused by a strict load.

**What is not per item.** The background color and the loop count are the
document's. An ICC profile is on each raster, so it was per item already.

## What an item is: `GIMG_Item_Role`

`gimg_doc_item(doc, 1)` does not mean the same thing in every format, and
until this enum existed nothing said which it meant. A caller separating a
thumbnail from an animation frame had to know which format it had loaded,
which is the thing a format-independent document model exists to avoid.

| Role | What it is | Set by |
|---|---|---|
| `GIMG_ITEM_IMAGE` | A picture in its own right: a lone image, or one page of several. The default. | JPEG item 0, BMP item 0, and any single-item document - a still PNG, a one-image GIF, or an APNG whose acTL declares one frame |
| `GIMG_ITEM_FRAME` | A moment in an animation; the delay, dispose and blend fields describe how it is played. | GIF, APNG and WebP, when the document has more than one item |
| `GIMG_ITEM_THUMBNAIL` | A small preview of another item. | A JPEG's items after the first: Exif's IFD1 thumbnail, then JFIF's, then each JFXX one |
| `GIMG_ITEM_LEVEL` | A reduced-resolution version of another item — a pyramid level. | TIFF: a reduced-resolution subfile in the main chain, and each SubIFD of a page |
| `GIMG_ITEM_STATIC_IMAGE` | An animation's static image that is not one of its frames: what a viewer that does not play it shows. | An APNG whose IDAT no fcTL precedes: the item after the last frame, its subject the first frame |
| `GIMG_ITEM_ALTERNATE` | Another rendering of the same picture, for the caller to choose between. | BMP `BA` array entries after the first; ICO/CUR directory entries after the first |

`gimg_item_role_subject()` names the item a thumbnail, level or alternate is
*of*, and the first frame of the animation a static image stands for. For `GIMG_ITEM_IMAGE` and `GIMG_ITEM_FRAME` it is the item's own index,
so it can be read without testing the role first. `gimg_item_set_role()`
refuses, with `GIMG_ERR_INVALID`, a role past the enum and a thumbnail, level
or alternate whose subject is the item itself or past the document's last
item (a static image's likewise). A subject always names another item of the document: shrinking the
document past an item's subject (`gimg_doc_set_item_count()`), or copying an
item to where its subject names nothing (`gimg_item_copy()` into a document
too short for it, or onto the subject itself), makes that item a
`GIMG_ITEM_IMAGE` whose subject is its own index. A subject that names another
item is kept as the index it is, in whichever document the item is now in.

Zero is `GIMG_ITEM_IMAGE`, so a document built with `gimg_doc_create()` or
`gimg_doc_from_raster()` already says the true thing without the caller
setting anything.

**One item is one picture, whatever container it arrived in.** A still GIF and
a still PNG both report a single `GIMG_ITEM_IMAGE`, so counting that role to
find the pictures in a document gives the same answer for both. GIF cannot
declare "this is an animation" - every file is nominally one - so the item
count is the only thing that can settle it, and APNG follows the same rule
rather than keeping a second one: an `acTL` declaring a single frame still
sets the document's loop count, so nothing about the animation is lost.
(An APNG whose one frame is not its IDAT image is two items, the frame and the
static image.)

A PNG save writes the static image item as IDAT and the others as frames (the
first of several; the rest are reported), wherever it stands in the document. A
TIFF writes it as a page and reports the role. An icon takes only image and
alternate items. The GIF, WebP, JPEG and BMP writers leave it out - writing it
as a frame would add it to the animation, and a JPEG would take it for its
thumbnail - and say so in the save report. An icon's PNG payload, and a BMP's
`BI_PNG`, that is an APNG decodes to its static image.

## Threads

Calls on separate objects - their own streams, documents and rasters - may run
on any number of threads at once; nothing is shared between them but the codec
registry, which is filled before `main()` runs and only read afterwards. The
one exception is `gimg_codec_register()`, which is not synchronised: register a
codec of your own at start-up, before another thread uses the library.

One document, raster or stream is not safe to modify from two threads, and a
stream is not safe to read from two. The memory cap and the limits of a load or
decode are held per thread for the length of the call (see Limits), so
concurrent calls do not share a budget.

A loaded document may be shared by threads that only read it. Any number of
threads may call `gimg_item_decode()` on its items, in any order and on the
same item, and `gimg_doc_save()` on the document, at the same time: the
animation canvases a GIF, APNG or WebP document keeps (to make a forward walk
linear, and to bound every other order) are guarded by a lock of their own,
and a decode returns a raster that belongs to the caller. What is not a read
is what changes the document:
`gimg_item_ensure_decoded()` attaches a raster to the item, and the `set`
functions, `gimg_doc_set_item_count()` and destroying the document all need
the document to themselves.

## Streams of your own

The library never opens a file or a socket; it reads from and writes to a
`GIMG_Stream`. `gimg_stream_create_memory()` and its relatives wrap a buffer.
`gimg_stream_create_callbacks()` wraps anything else: make a
`GIMG_Stream_Callbacks` with `GIMG_STREAM_CALLBACKS_INIT` or
`gimg_stream_callbacks_default()` (a struct made any other way is refused with
`GIMG_ERR_INVALID`, see [Initialising options and limits](#api_options_struct_header)), then fill in a `read`
(or a `write`) and, if the source can do them, `seek`, `size` and `close`.

A source with no `seek` is read forward only, like a pipe: formats that find
their data by offset (BMP, TIFF) are refused on it with `GIMG_ERR_UNSUPPORTED`,
and a stream with a `size` lets a decoder refuse a header that names more than
the source holds before it allocates. `gimg_stream_peek()` works on any of them,
up to `GIMG_STREAM_PEEK_MAX` bytes, by reading ahead into the stream's own
buffer. A callback that reports more bytes than it was given room for makes the
stream fail with `GIMG_ERR_IO`.

### Size, position and gaps

Every stream follows a file's rules, and `ghoti.io/image/stream.h` states them
on `GIMG_Stream`:

| Stream | `gimg_stream_size()` | A seek past the end | A write past the end |
| --- | --- | --- | --- |
| Input memory (`gimg_stream_create_memory*`) | the length it was given; `GIMG_STREAM_SIZE_UNKNOWN` for the non-seekable ones | `GIMG_ERR_IO`: the bytes are not there | not a write stream (`GIMG_ERR_INVALID`) |
| Memory output (`gimg_stream_create_memory_output*`) | the high-water mark of the writes: the end of the furthest one, never the buffer's capacity | allowed; the size does not change | the gap from the old end is zero-filled, and the size becomes the write's end |
| Callbacks (`gimg_stream_create_callbacks*`) | what the `size` callback answers, or `GIMG_STREAM_SIZE_UNKNOWN` without one | whatever the `seek` callback answers | whatever the sink does; a POSIX file zero-fills, so a sink over one agrees with the memory output stream |

`gimg_stream_tell()` is where the next read or write happens. Seeking a memory
output stream back to rewrite earlier bytes leaves its size where it was, and
`gimg_stream_output_buffer()` hands back exactly `gimg_stream_size()` bytes,
each written or zero-filled. Until 2026-11 a memory output stream answered its
capacity as its size, accepted a seek past its end only up to that capacity,
left a gap holding whatever its buffer held, and reported its write position as
the output's length, so a seek back cut the file there.
