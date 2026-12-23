@page format_ico ICO and CUR
<a id="md_documentation_2formats_2ico"></a>
<a id="md_libs_2image_2documentation_2formats_2ico"></a>

# ICO and CUR

One codec named `"ico"` reads and writes both Windows Icon (`type = 1`) and
Cursor (`type = 2`) files. The claims below are checked; see
[Format and specification references](formats.md).

## Normative references

- **Specification:** there is no ISO standard. The layout is the Microsoft
  Windows Icon and Cursor resource format: a six-byte `ICONDIR`, sixteen-byte
  `ICONDIRENTRY` records, and per-entry payloads that are either a headerless
  DIB (starting at `BITMAPINFOHEADER`) or a complete PNG file. CUR reuses the
  same bytes; the two fields ICO uses for colour planes and bit depth hold the
  hotspot instead.
- **Entry cap:** `#define GIMG_ICO_MAX_ENTRIES 64u`. These are alternates of one
  picture, not animation frames, so `max_frame_count` does not apply.

Codec-owned allocations use the codec's allocator (the library default when
none was set).

## Parts implemented

- `ICONDIR` / `ICONDIRENTRY` for both ICO and CUR.
- DIB payloads at 1, 4, 8, 16, 24 and 32 bpp, `BI_RGB` and `BI_BITFIELDS`, via
  `gimg_bmp_load_dib` with a height override so only the XOR bitmap is read.
  The BMP reader's wider set is also accepted, because nothing here narrows
  it: 2 bpp, 64 bpp `BI_RGB`, V4 and V5 headers, and the OS/2 2.x header sizes
  (44, 48, 60, 64) with compression 0. Writers do not produce those for icons;
  they are tolerated, not part of the format.
- The colour table. It is as long as `biClrUsed` says (2^bpp when that is 0 at
  8 bpp or below) and the pixels follow it. Above 8 bpp the table is optional
  but is skipped when stated, and entries beyond 2^bpp at 8 bpp or below are
  unreachable but also skipped, so the pixels are found where the writer put
  them. A table longer than the entry is `GIMG_ERR_CORRUPT`.
- Height. `biHeight` is twice the image height (XOR plus AND), and is halved.
  When the directory names a width and height equal to `biWidth` and
  `biHeight` themselves, the writer
  stored the real height; the bitmap is then the whole image (a mask that
  follows is still read). Otherwise an even `biHeight` is halved whatever the
  directory says, as Windows does, and a disagreement is a warning.
- The 1-bit AND mask, applied as alpha. For 32-bpp XOR bitmaps whose alpha
  channel is identically zero, the AND mask is used instead (§5.3 of the
  implementation plan). Exact zero only — no threshold.
- Row order. A negative `biHeight` (top-down DIB) is honoured for the XOR
  bitmap, its alpha bytes and the AND mask alike: the mask is stored in the
  same row order as the XOR bitmap it follows.
- Which XOR bitmaps have an alpha channel. A 32-bpp `BI_RGB` entry carries
  alpha in the fourth byte of each pixel. A 32-bpp `BI_BITFIELDS` or V4/V5
  entry carries it where its alpha mask says, and has none if the mask is
  empty; such an entry is then treated like a 1-24 bpp one, and the AND mask
  is its transparency.
- Absent or short masks. An entry with no alpha channel and no AND mask at all
  is opaque; one whose mask is present but shorter than the image needs is
  `GIMG_ERR_CORRUPT`. An entry with an alpha channel never needs the mask
  unless the channel is identically zero, so a short or absent mask is not an
  error there: with real alpha it is ignored, and with all-zero alpha it
  leaves the image opaque (the writer set neither, so nothing says otherwise).
  The two cases that make an entry opaque for want of a mask are recoveries:
  see "Recoveries" below.
- PNG payloads, loaded through the nested PNG codec (by name, not by probe).
- Directory dimensions and bpp are advisory: the payload is trusted, and a
  `GIMG_DIAG_WARNING` is recorded at load when they disagree, naming the
  entry in `item_index` and the payload's offset (`GIMG_Load_Options.strict`
  refuses the load instead).

### Recoveries

Where an entry is damaged in a way the decoder goes round, the decode
succeeds, appends one `GIMG_DIAG_WARNING` to `GIMG_Decode_Options.diagnostics`
when it is set, and refuses with `GIMG_ERR_CORRUPT` and no raster under
`GIMG_Decode_Options.strict` (the warning is then a `GIMG_DIAG_ERROR`); each
is damage. Each
names codec `ico`, the entry as `item_index`, no part, and the offset in the
file where the AND mask is, or would be:

| What | What the decoder does |
|---|---|
| A DIB with no alpha channel and no AND mask at all | The entry is opaque |
| A 32-bpp DIB whose alpha is all zero and whose mask is missing or short | The entry is made opaque |

A payload is read by the PNG or BMP codec, and what that codec's load or
decode recovers from is part of the icon's decode: it is reported under that
codec's name, restated at its place in the icon (the payload's offset is
added) and as of the entry's item, and strict refuses it like any other,
with the result its own `cause` names.

- CUR hotspots on the item (`gimg_item_hotspot` / `gimg_item_set_hotspot`).
- Items: entry 0 is `GIMG_ITEM_IMAGE`; the rest are `GIMG_ITEM_ALTERNATE` of
  subject 0.

## Save

`GIMG_Save_Options.ico_payload`:

| Value | Behaviour |
|-------|-----------|
| `GIMG_ICO_PAYLOAD_AUTO` (0, default) | PNG when either dimension is greater than 128, when the source has non-trivial alpha, or when its raster states its colour (a profile or a colour model) under a policy that keeps colour; otherwise DIB. A 12- or 16-bit unsigned gray, RGB or RGBA raster is narrowed to 8 bits first, so the alpha test and the DIB see what is written; no other conversion is made |
| `GIMG_ICO_PAYLOAD_DIB` | every entry as a 32-bpp DIB with AND mask; a raster that is not 8-bit interleaved gray, RGB or RGBA (planar, float, CMYK) is `GIMG_ERR_UNSUPPORTED`; a raster's colour is reported dropped, since the DIB's `BITMAPINFOHEADER` has no colour fields |
| `GIMG_ICO_PAYLOAD_PNG` | every entry as a PNG |

**A PNG entry's eXIf orientation** is not applied unless
`GIMG_Load_Options.ico_png_orientation` is `GIMG_ICO_PNG_ORIENTATION_APPLY`.
Measured as black boxes on a 16 x 8 entry: Pillow 11.1.0 and Chrome 156 show
the stored samples; ImageMagick 7.1.1 reads the orientation and
`-auto-orient` turns the picture; Firefox 158 turns it by a half turn and
fails to decode the icon whose quarter turn no longer fits its directory. The
same PNG as a file of its own is turned by every one of them but Pillow's
plain load, and by this library.

**The load options reach the payloads.** An entry is loaded, when it is
decoded, with the options the icon was loaded with (`png_duplicate_chunk`,
`png_misplaced_chunk`, `png_apng_errors`, `png_bad_data` and the rest) under the
decode's limits and decode options. `GIMG_Load_Options.strict` also holds the
payloads: a strict load of an icon loads each PNG and DIB payload and refuses
what their loads recover from, naming the entry; a payload that does not load
at all is, as without strict, the decode's to refuse. An `icc_resolver` is
asked at the icon's load for a DIB entry that names a profile, and its answer
is what every decode of that entry attaches: the resolver and its pointer are
not kept past the load. Until 2026-12-01 every payload was loaded with the
default options.

**Colour.** An icon's colour is its payload's: a DIB entry is a
`BITMAPINFOHEADER`, which says nothing of colour, and a PNG entry states it as
[PNG](png.md)'s *Color on save* does (`sRGB`, `cHRM` and `gAMA`,
`cICP`, `iCCP`), reporting what it cannot. So under `GIMG_ICO_PAYLOAD_AUTO` a
raster that states its colour is written as a PNG entry, where it is carried;
until 2026-11-30 a small opaque one was a DIB entry, its profile reported
dropped and a colour model left out in silence. A PNG entry is saved under the
icon's `metadata_policy` (it used to be saved under `GIMG_META_PRESERVE_ALL`
whatever the icon's, so a `GIMG_META_DROP_ALL` icon carried its profile
anyway). ImageMagick reads a Display P3 entry's chromaticities through the icon,
and icoutils its directory.

A single `GIMG_ITEM_IMAGE` becomes a one-entry icon. `IMAGE` plus
`ALTERNATE`s (or all `ALTERNATE`s) become one entry each. Any
`GIMG_ITEM_FRAME` returns `GIMG_ERR_UNSUPPORTED`. A non-zero hotspot on any
item writes `type = 2` (CUR), and so does a document loaded from a CUR file
whose hotspots are all (0, 0).

An icon holds pictures and nothing else: the metadata kinds, the loop count and
the frame delays have no place, an item whose role is a thumbnail or a level is
skipped, and a save with `GIMG_Save_Report.diagnostics` set names each one
([API options, "What a save could not carry"](../api-options.md)). The hotspot is written, which is what makes the
file a cursor.

## Compliance checklist

| Area | Supported | Rejected / limitation |
|------|-----------|------------------------|
| ICO and CUR directory | yes | count outside `1..GIMG_ICO_MAX_ENTRIES`, or an entry past EOF → `GIMG_ERR_CORRUPT` |
| DIB payloads | 1–32 bpp `BI_RGB` / `BI_BITFIELDS` (2 and 64 bpp, V4/V5 and OS/2 2.x header sizes are also read, see above) | `BI_RLE4` / `BI_RLE8`, OS/2 Huffman 1D / RLE24, and embedded `BI_JPEG` / `BI_PNG` → `GIMG_ERR_UNSUPPORTED` |
| PNG payloads | via nested PNG codec | whatever PNG refuses; nested load and DIB load honour the caller's `max_decoded_pixels` |
| AND mask / alpha | yes, with zero-alpha fallback; top-down DIBs | a short mask on an entry that needs it → `GIMG_ERR_CORRUPT` |
| Hotspot | per-item API | — |
| Animation as icon | — | `GIMG_ITEM_FRAME` on save → `GIMG_ERR_UNSUPPORTED` |

## Where this codec differs from reference readers

- **32-bpp alpha fallback.** If every alpha byte of a 32-bpp XOR bitmap is
  zero, the AND mask supplies transparency. Pillow and modern writers usually
  leave AND empty and put real alpha in the XOR; older writers do the opposite.
  Fixtures: `ico_zero_alpha_and.ico` and ordinary 32-bpp DIBs.
- **Directory vs payload.** Dimensions in the directory can disagree with the
  DIB or PNG. This codec trusts the payload and warns. Fixture:
  `ico_dir_mismatch.ico`.
- **Which entry is "the" icon.** Outside readers disagree. Comparisons are
  always per entry, never against a single chosen size.

## Tested scope

- Fixtures from `tests/data/ico/generate.py` (Pillow and ImageMagick inside the
  pinned oracle image, plus hand-assembled DIBs and corrupt cases).
- Outside-written fixtures fetched by `tools/oracle/fetch.sh ico-refs` into
  `third_party/ico-refs/` at the commits `tools/oracle/VERSIONS` names: Pillow's
  `pillow.ico` (MIT-CMU; mixed PNG + 32-bpp DIB) and Wine's
  `dlls/shell32/resources/blank.ico` as `wine_blank.ico` (LGPL-2.1+; mixed PNG
  + 1-bpp DIBs). Neither is committed. `pillow.ico` is skipped for the
  `icotool -l` structure gate: icotool rejects Pillow's oversized
  `dwBytesInRes` on the 48×48 DIB and then lists only the PNG entry; the pixel
  gate still covers all five entries.
- Structure vs `icotool -l` when icoutils is available in the oracle image.
- Per-entry pixels vs Pillow, ImageMagick and GdkPixbuf
  (`verify_ico_pixels.py`). GdkPixbuf refuses PNG-compressed icons and
  mis-reads mixed DIB+PNG files; those entries are checked by the other two.
  `ico_zero_alpha_and.ico` is the intentional §5.3 deviation (outside readers
  leave XOR alpha at zero; this codec restores the AND mask) and is not
  compared. Pillow's ICO path also disagrees with this library and ImageMagick
  on `wine_blank.ico` entry 0 (1-bit greyscale PNG with tRNS); that entry is
  checked by ImageMagick only.
- Encoder output vs the same three readers (`verify_ico_output.py`), with
  files published by the encode tests into `tests/out/ico/`.
- Round-trip save/load of DIB payloads in `test_ico.cpp`.
- Colour tables above 8 bpp, an undoubled `biHeight`, and the writer's refusal of
  rasters a DIB cannot hold, from hand-built entries in
  `tests/codec/test_ico_shape_and_writer.cpp`.
- Fuzz: `fuzz_ico_load`, `fuzz_ico_encode` with seeds under
  `tests/fuzz/corpus/ico_{load,encode}/`.

## Not implemented

- Reading icons from PE resources (`.exe` / `.dll`).
- RLE, OS/2 Huffman 1D, OS/2 RLE24, or embedded JPEG/PNG DIB payloads
  inside icons. Compression 3 and 4 on a Windows header size remain
  `BI_BITFIELDS` / `BI_JPEG` as BMP reads them; on an OS/2 header size they
  are Huffman 1D / RLE24 and are refused before the nested BMP path expands
  them.
