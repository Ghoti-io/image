@page format_bmp BMP
<a id="md_documentation_2formats_2bmp"></a>
<a id="md_libs_2image_2documentation_2formats_2bmp"></a>

# BMP

What this codec implements of the Windows and OS/2 device-independent bitmap,
where it deliberately differs from other decoders, and how each claim was
checked. The library's format index is the
[format and specification references](formats.md).

BMP has no ISO or W3C standard. What exists is Microsoft's documentation of
the GDI structures a `.bmp` file is a serialization of, plus the OS/2
Presentation Manager bitmaps that the 12- and 64-byte headers come from. Where
the documentation is silent - and it is silent about the two questions a
decoder most needs answered, the meaning of 16-bit `BI_RGB` and of the fourth
byte of a 32-bit `BI_RGB` pixel - this page says what this codec does and why.

## Normative references

- **File and header structures:** `BITMAPFILEHEADER`, `BITMAPCOREHEADER`,
  `BITMAPINFOHEADER`, `BITMAPV4HEADER`, `BITMAPV5HEADER` -
  <https://learn.microsoft.com/windows/win32/gdi/bitmap-storage> and
  <https://learn.microsoft.com/windows/win32/gdi/bitmap-header-types>
- **Header fields:**
  <https://learn.microsoft.com/windows/win32/api/wingdi/ns-wingdi-bitmapinfoheader>
- **Run-length encoding (BI_RLE8, BI_RLE4):**
  <https://learn.microsoft.com/windows/win32/gdi/bitmap-compression>
- **Color management fields (V4, V5):** `LOGCOLORSPACE`, `CIEXYZTRIPLE`,
  `bV5Intent`, `bV5ProfileData` -
  <https://learn.microsoft.com/windows/win32/api/wingdi/ns-wingdi-bitmapv5header>
- **OS/2 1.x bitmap:** the 12-byte `BITMAPCOREHEADER`, with 16-bit dimensions
  and 3-byte palette entries.
- **OS/2 2.x bitmap:** `BITMAPCOREHEADER2`, 16 to 64 bytes in steps of 4, and
  the `RLE24` and Huffman 1D compressions only it names.

The BMP codec uses the document/codec allocator for every codec-owned
allocation: the palette, the stored pixel bytes, an embedded ICC profile, the
document state, and the encoder's row and encoding buffers.

## Parts implemented

- **File header (14 bytes):** the `BM` signature is both the probe magic and
  the first thing load checks. `bfOffBits` is honored - pixel data is read
  from wherever it points, not from immediately after the palette, because the
  gap between the two is legal and common. `bfSize` and the two reserved words
  are read past and not trusted for anything.
- **DIB headers:** recognized by the size field - 12 (`BITMAPCOREHEADER`), 40
  (`BITMAPINFOHEADER`), 52 (`BITMAPV2INFOHEADER`), 56 (`BITMAPV3INFOHEADER`),
  108 (`BITMAPV4HEADER`), 124 (`BITMAPV5HEADER`), and every multiple of 4 from
  16 to 64 for OS/2 2.x's `BITMAPCOREHEADER2`. All are normalized into one
  internal header, so nothing downstream knows which version it came from.
- **OS/2 2.x, and the three sizes two vocabularies share:** a
  `BITMAPCOREHEADER2` may stop at any multiple of 4 from 16 to 64, with every
  field it stops short of reading as zero, and its first 40 bytes are byte for
  byte a `BITMAPINFOHEADER`. Sizes 40, 52 and 56 are also Windows headers, and
  nothing in a file says which was meant; they are read as Windows, because
  that is what wrote them - bmpsuite's `q/rgb32h52.bmp` and `q/rgba32h56.bmp`
  both carry RGB masks in the bytes where OS/2 would put `usRecording`, and
  the masks are what makes them decode. The rest of the range is unambiguous.
- **Dimensions:** 16-bit unsigned in the core header, 32-bit signed
  everywhere else. A negative height means the rows are stored top to bottom;
  decode honors the sign rather than flipping the image.
- **Bit depths:** 1, 2, 4, 8, 16, 24 and 32. Depths of 8 and below index a
  palette; 16 and 32 extract their channels through masks; 24 is a fixed BGR
  triple.
- **Compression:** `BI_RGB` (0), `BI_RLE8` (1), `BI_RLE4` (2), `BI_BITFIELDS`
  (3), `BI_JPEG` (4), `BI_PNG` (5) and `BI_ALPHABITFIELDS` (6) under a Windows
  header; `RGB`, `RLE8`, `RLE4`, Huffman 1D (3) and `RLE24` (4) under an OS/2
  one. The two vocabularies disagree about 3 and 4, so the header reader
  resolves the number once against the vocabulary that carried it and
  everything downstream reads the resolved value - comparing the raw number
  against the wrong vocabulary is a mistake waiting to be made. Each is
  checked against the bit depth it requires, because a file that disagrees
  with itself cannot be decoded by guessing which half to believe.
- **Channel masks:** `BI_BITFIELDS` supplies red, green and blue masks and
  `BI_ALPHABITFIELDS` adds a fourth. A V2 or later header carries them inside
  itself; a plain 40-byte `BITMAPINFOHEADER` stores them in the three (or
  four) 32-bit words that follow the header, which is where the palette would
  otherwise begin. Both placements are read. A mask must be a single
  contiguous run of set bits: anything else has no unambiguous shift.
- **Implied masks for BI_RGB:** 16-bit is **5-5-5** with the top bit unused,
  24-bit is BGR, and 32-bit is 8-8-8 with the fourth byte undefined (see
  below). A writer that wants 5-6-5 must declare `BI_BITFIELDS`, which is what
  the format requires of it; treating every 16-bit file as 5-6-5 shifts green
  and red and is the single most common BMP decoding defect.
- **Palette:** entries are 4 bytes (blue, green, red, unused) after a
  `BITMAPINFOHEADER` or later, and 3 bytes (blue, green, red) after a
  `BITMAPCOREHEADER`, which has no `biClrUsed` field at all. `biClrUsed` of
  zero means the full 2^bpp; a count larger than the indices can address is
  clamped rather than rejected, since such files are common and the extra
  entries are simply unreachable, and the load reports it as a warning. Every index is checked against the entries
  the file actually carried, on the RLE paths as well.
- **Row stride:** `(width x bpp + 31) / 32 x 4`, computed in `size_t` with
  checked multiplication, so a wide image cannot wrap the arithmetic into a
  small buffer.
- **Uncompressed pixel data:** exactly `stride x height` bytes are read from
  `bfOffBits`, and a file that does not carry them is an error. `biSizeImage`
  is ignored for these: it is attacker-controlled, and it is zero in a large
  share of real files.
- **RLE8, RLE4 and RLE24:** encoded runs, absolute runs padded to a 16-bit
  boundary, end-of-line, end-of-bitmap, and the two-byte delta. All three
  share one escape structure and differ only in what a pixel costs in the
  stream, so they share one loop: RLE8 and RLE4 name palette entries, and
  RLE24 carries a BGR triple per pixel and uses no palette at all. An RLE4
  encoded run alternates the two nibbles of its value byte, so `0x12` is
  1, 2, 1, 2 and not four copies of one index. A run that overhangs its row is
  clipped rather than treated as corruption, and is not reported: encoders
  emit them (an RLE4 run counts pixels in pairs, so an odd-width row's last
  run carries one more); the
  decoder refuses to advance past the last row, so no hostile stream can write
  outside the raster. Pixels a delta skipped are never written and keep the
  raster's zeroed value, which is transparent rather than opaque black. A
  stream that runs out before an end-of-bitmap (or an end-of-line or delta
  that leaves the last row) leaves the pixels it did not reach the same way,
  and that is reported as a recovery too.
- **`BI_JPEG` and `BI_PNG`:** the pixel data of such a file is a whole JPEG or
  PNG stream. It is handed to that format's codec and the decode delegated to
  the resulting document. The payload goes to the codec `biCompression` named
  and never to the prober: probing would let a `BI_PNG` wrapper hold a BMP,
  which could hold another, with no bound on the nesting this side of the
  stack. The caller's `GIMG_Load_Options` travel down unchanged, so a
  `GIMG_Limits` cap applies to what is inside a wrapper exactly as it would to
  a file that arrived on its own. `biSizeImage` states the payload's length
  and is the only field that does, so it is used - but it may only shorten
  what is taken from `bfOffBits`, never extend it past the end of the file.
- **Color (V4 and V5):** `LCS_sRGB` and `LCS_WINDOWS_COLOR_SPACE` name sRGB.
  `LCS_CALIBRATED_RGB` describes the space instead: its endpoints are declared
  `CIEXYZ` and written by every writer in reach as xyY chromaticities
  normalized to sum to one, and are read into `GCOL_Color_Info.gamut`
  exactly. A V4 header carries three endpoints and nowhere to state a white
  point, so `white_stated` stays false rather than D65 being filled in, and
  `gcol_gamut_identify()` names such a gamut from its primaries alone. Three
  per-channel gammas that agree
  become one transfer function; three that disagree describe a space this
  model cannot hold and leave the transfer unsaid rather than averaged.
  `bV5Intent` maps onto the four rendering intents. `PROFILE_EMBEDDED` reads
  the ICC profile out of the file at the offset the header gives, bounds
  checked against the file's length and against `max_memory`. Anything else -
  a gamut that matches neither, a color space type not listed - is left
  unknown rather than approximated, which is the rule the PNG codec applies to
  `cICP` for the same reason: saying nothing beats saying the wrong thing.
- **Resolution:** `biXPelsPerMeter` and `biYPelsPerMeter` are read into the
  document's common metadata as dots per inch, and written back from it. A BMP
  states its resolution in the header rather than in an optional chunk, so the
  common metadata is the only place it can go - which is where the PNG and
  JPEG codecs already put theirs, so a resolution survives a conversion in
  either direction. An inch is exactly 0.0254 m, so the conversion is integer
  arithmetic and every resolution from 1 to 1200 dpi round-trips exactly. A
  negative value is read as "not stated" rather than as an enormous density,
  and both axes must be stated; a negative field, or one axis without the
  other, gives no resolution and a load warning (a strict load refuses it).
  Zero on both is how a BMP says it has no resolution, and is not one. Each
  used to be dropped without a word.
- **No background colour, and no pixel aspect ratio:** a BMP header states a
  physical resolution and nothing else about the screen around the image.
  `biXPelsPerMeter`/`biYPelsPerMeter` are a density, which is a size and not a
  shape, so they go to the common metadata above and never to
  `gimg_doc_pixel_aspect_ratio()`; and no version of the header - not
  `BITMAPV4HEADER`, not `BITMAPV5HEADER` - has a field for the colour behind
  the image. So `gimg_doc_background_color()` reports nothing for a BMP, and a
  background carried in from a PNG's `bKGD` or a GIF's Background Color Index
  is dropped on save rather than written somewhere it does not belong. A save
  with `GIMG_Save_Report.diagnostics` set names both when it drops them, and
  a frame's dispose and blend operations too.
- **Row order:** rows are written into the raster top-down whichever way the
  file stored them, by choosing the destination row rather than reversing the
  buffer afterwards. The ICO and CUR reader decodes its XOR bitmap through
  this path, so a top-down icon DIB is honoured there too, together with its
  AND mask and any alpha bytes the BMP decoder does not read.
- **Output:** always `GIMG_PIXEL_RGBA8`, one item per document. A sample
  narrower than 8 bits is expanded by `round(value x 255 / max)` rather than
  by truncation, so the maximum input maps to 255 and the midpoint does not
  drift downward - see "Where this codec differs" for what the alternatives
  cost.
- **Limits and diagnostics:** `max_decoded_pixels` is checked at load, before
  any large allocation, and again at decode; `max_memory` caps the pixel
  buffer and an embedded ICC profile. A rejected file appends a diagnostic
  tagged `bmp` with the stream offset and what was wrong.

### Recoveries

What the codec goes round rather than refuses is reported. At decode, each
recovery appends one `GIMG_DIAG_WARNING` to `GIMG_Decode_Options.diagnostics`
when it is set, and `GIMG_Decode_Options.strict` turns it into
`GIMG_ERR_CORRUPT` with no raster (and a `GIMG_DIAG_ERROR`); the pixels are
the same either way. At load, each is a `GIMG_DIAG_WARNING` in the
diagnostics passed to `gimg_doc_load()`, and `GIMG_Load_Options.strict`
refuses the load at the first damage, or the first recovery when there is
none, with the result its `cause` names (see
[API options, "What a decode or a load recovers from"](../api-options.md)): a V4 gamma outside 0.01 to 100 (16.16
fixed point allows it) and a profile whose curve exponent is outside that
range are `GIMG_ERR_UNSUPPORTED`; an embedded profile past the built-in size
guard, and a resolved one past the limits, are `GIMG_ERR_LIMIT`; the rest is
damage, `GIMG_ERR_CORRUPT`. All carry codec `bmp`, `item_index`
0 (the entry's index in a bitmap array) and no part.

| When | What | Offset | What the codec does |
|---|---|---|---|
| Decode | RLE data that ends without an end-of-bitmap, before the last row | End of the pixel data | The pixels not reached are transparent |
| Load | `biClrUsed` above 2^bpp | The DIB header | The surplus entries are ignored |
| Load | A Huffman 1D run past the end of its line | The pixel data, plus the byte the run ends in | Clipped |
| Load | An embedded profile outside the file, implausibly large or unreadable; a linked profile's path too long, outside the file, unreadable or empty | Where the header says it is | The image is untagged |
| Load | A profile from `icc_resolver` above the codec's ceiling or `max_metadata_size` | 0 | The image is untagged |
| Load | An embedded profile, or the bytes `icc_resolver` returned, that is not a profile, is damaged, or is a matrix/TRC profile whose white, colorants or curve are not usable (see [API options, "Color info"](../api-options.md)) | Where the header says it is; 0 for the resolver's | The image is untagged; a linked path stays reported. The codec keeps no raw copy of a profile, so a BMP save does not write the bytes back. Until 2026-11 these were attached |
| Load | bV4Endpoints with a y of zero, or three on one line | The endpoints, 60 bytes into the DIB header | The primaries are left out; the gamma is kept. Until 2026-11 they were kept |
| Load | A bV4Gamma outside 0.01 to 100, the exponents a transfer curve is applied with (see [API options, "Color info"](../api-options.md)) | The gamma, 96 bytes into the DIB header | The gamma is left out; the endpoints are kept. Until 2026-11 any gamma above zero was kept, up to the field's 65535 |

Short uncompressed pixel data is not a recovery: it is refused at load with
`GIMG_ERR_CORRUPT`. A `BI_JPEG` or `BI_PNG` payload's own load and decode
report under that codec's name, at the payload's place in the file; a bitmap
array entry's under the entry's item.

### The two ambiguities, and what this codec does

- **16-bit `BI_RGB` is 5-5-5.** The format defines no 5-6-5 without
  `BI_BITFIELDS`, and `bmp_4x4_16bit_555.bmp` and `bmp_4x4_16bit_565.bmp` hold
  the same picture each way so that a decoder which conflates them fails
  visibly rather than plausibly.
- **The fourth byte of a 32-bit `BI_RGB` pixel is ignored.** The format leaves
  it undefined, and writers split roughly evenly between storing alpha there
  and storing zero, with nothing in the file to tell the two apart. The
  default is therefore to decode such an image opaque, which is what the
  format says the byte means and what GDI, Pillow, GdkPixbuf and netpbm all
  do. `GIMG_Load_Options.bmp_rgb32_alpha` = `GIMG_BMP_RGB32_ALPHA_HEURISTIC`
  reads it as alpha when any pixel in the image sets it, for a caller whose
  writers are known to put it there. A file that *declares* its alpha -
  `BI_BITFIELDS`, `BI_ALPHABITFIELDS`, or a V3 or later header - is unaffected
  by either: its mask is honored as written.

  This codec used to apply the heuristic by default. The reasoning was sound
  for the case it was written for - a file whose spare bytes are all zero must
  not decode invisible - but it does not follow that a non-zero byte means
  transparency, and a file whose spare bits are merely dirty came out full of
  holes. bmpsuite's `q/rgb32fakealpha.bmp` is exactly that file.

## Save

The form follows the raster and the caller's options, in this order:

| Raster | Written as | DIB header |
|---|---|---|
| Any pixel not opaque | 32-bit `BI_BITFIELDS`, masks `00FF0000` / `0000FF00` / `000000FF` / `FF000000` | 56-byte `BITMAPV3INFOHEADER` |
| Opaque, at most 256 distinct colors, and indexed is smaller | 1-, 4- or 8-bit indexed, `BI_RGB` or `BI_RLE8` | 40-byte `BITMAPINFOHEADER` |
| Anything else | 24-bit `BI_RGB` | 40-byte `BITMAPINFOHEADER` |

- **Palette.** `GIMG_Save_Options.bmp_palette` defaults to
  `GIMG_BMP_PALETTE_AUTO`, which stores an image through a palette when it is
  opaque, has no more than 256 distinct colors, and the indexed form is the
  smaller file - at the smallest depth that holds the indices, 1, 4 or 8. Like
  the PNG writer's palette that is a lossless choice and not color
  quantization: with 256 colors or fewer there is exactly one palette that
  reproduces the image, so nothing is decided about the picture, only about
  how it is stored. Unlike PNG's, which form is smaller is arithmetic rather
  than a measurement - a BMP's size follows from its stride and height, where
  DEFLATE makes PNG's unpredictable - so both forms need not be written to
  find out. `GIMG_BMP_PALETTE_NEVER` turns it off. An image with more colors
  than that stays true color: reducing them would be an image-processing
  decision and not a codec's. It has an explicit route, the same shape as the
  CMYK one below: `gimg_ops_quantize()` reduces the colors on request
  ([Palettes and colour reduction](../modules/palette.md)) and the result takes
  the indexed path above with no option changed. Transparency rules the palette out whatever the
  color count, because a BMP palette has no alpha.
- **Compression.** `GIMG_Save_Options.bmp_rle` defaults to
  `GIMG_BMP_RLE_NEVER`. `GIMG_BMP_RLE_AUTO` writes `BI_RLE8` for an 8-bit
  indexed image when the encoded rows come out smaller. It is opt-in rather
  than automatic because an uncompressed BMP is the most widely readable image
  there is, which is most of why the format is still worth writing.
- **Row order.** Bottom-up with a positive height by default, which every
  reader handles. `GIMG_Save_Options.bmp_top_down` writes them the other way,
  and is refused together with `GIMG_BMP_RLE_AUTO`: the format does not allow
  compression and top-down rows together, and writing the pair would produce
  something this library will not read back.
- **Alpha.** Written with explicit masks rather than as 32-bit `BI_RGB`, for
  the reason above: the fourth byte of a `BI_RGB` pixel is undefined and
  readers disagree about it, and a mask removes the question.
- **Padding:** each row is zero-padded to a 4-byte boundary.
- **Input formats:** `GIMG_PIXEL_RGBA8` and `GIMG_PIXEL_GRAY8`, the two 8-bit
  formats the library decodes to. A **12- or 16-bit** raster of the same
  channels - `GRAY12`, `GRAY16`, `RGBA12`, `RGBA16` - is restated at 8 bits
  and then written: a BMP sample is a byte at most, so there is nothing deeper
  to write it as, and refusing meant a 16-bit PNG could not be saved as a BMP
  at all. The narrowing is `round(v x 255 / max)`, the same rule the decoder
  uses widening a sub-byte channel, and it carries the color info across with
  it. Anything else - CMYK above all, where the four channels are ink amounts -
  is reported as `GIMG_ERR_UNSUPPORTED` rather than reinterpreted. A CMYK
  raster has an explicit route: `gimg_ops_convert_pixel_format` will turn one
  into RGBA, and the result saves here like any other. The writer does not do
  it on your behalf, because it is a color conversion and this library does
  not change an image's color without being asked.
- **Source of the pixels:** the raster attached to item 0 if there is one,
  otherwise the item is decoded and the result owned for the duration of the
  save. `GIMG_Save_Report.bytes_written` is the file size, and the tests
  assert it against what the stream actually received.
- **Resolution:** written from the document's common metadata when it states
  one, and left at zero - "not stated", which is legal and what most writers
  emit - when it does not. `GIMG_META_DROP_ALL` and `GIMG_META_KEEP_RAW_ONLY`
  drop it as they drop the rest.

### Color on save

A BMP says what its samples mean only in the header, so stating a color space
means writing a longer one. Only what is true is stated, preferring what says
all of it, and what no header can say is reported. The first row that applies
is written:

| Raster's `GCOL_Color_Info` | Header | What it carries |
|---|---|---|
| An ICC profile is attached | `BITMAPV5HEADER` (124) | `bV5CSType` = `PROFILE_EMBEDDED`, the profile after the pixel data, `bV5ProfileData` and `bV5ProfileSize` locating it |
| The whole of sRGB: primaries and white that `gcol_gamut_identify()` names sRGB, and the sRGB transfer | `BITMAPV4HEADER` (108) | `bV4CSType` = `LCS_sRGB` |
| What the calibrated fields state whole: primaries with no white, or a gamut `gcol_gamut_identify()` names (whose white the reader takes back from the name); a power curve (gamma, or linear) or none | `BITMAPV4HEADER` (108) | `LCS_CALIBRATED_RGB`, the endpoints as xyY chromaticities, the gamma in 16.16 on all three channels |
| A model only a profile states, which `gimg_color_icc_synthesize()` builds (read back and used only when it states the raster's model): Adobe RGB with the sRGB curve, say | `BITMAPV5HEADER` (124) | `PROFILE_EMBEDDED`, holding the built profile |
| Anything else that states something | `BITMAPV4HEADER` (108) | `LCS_CALIBRATED_RGB` with what the fields can state, and one warning in the save report |
| Any of the above with an intent other than perceptual | `BITMAPV5HEADER` (124) | as above plus `bV5Intent`; that field exists only in a V5 header |
| Nothing stated | `BITMAPINFOHEADER` (40), or `BITMAPV3INFOHEADER` (56) when alpha needs masks | nothing about color |

Either half of a calibrated header may be left at zero. A triple of zeros does
not sum to one and so reads back as an unnamed gamut; a gamma of zero reads
back as no transfer stated. Saying only the half that is known beats inventing
the other.

`LCS_sRGB` asserts the whole of sRGB: its primaries, its white and its curve.
bmpsuite's `g/pal8v4.bmp` names sRGB's primaries with a gamma of 2.2 and is
not an sRGB image; neither is Display P3 or BT.2020 with the sRGB curve.
**Until 2026-11-30 the writer chose `LCS_sRGB` whenever the transfer was the
sRGB curve**, so a Display P3 raster - whose own transfer is that curve - was
saved as sRGB and read back as sRGB, by this library, ExifTool and
ImageMagick alike, without a word. It is now written as calibrated endpoints
naming the P3 primaries (ExifTool: "Calibrated RGB", red endpoint 0.68 0.32;
ImageMagick: red primary (0.68, 0.32)) when a power curve or none is all there
is to add, and as an embedded ICC profile when the header cannot say the
rest, as with the sRGB curve. The sRGB curve with no gamut is reported
dropped, since a profile needs both; it used to be written as `LCS_sRGB`,
stating primaries the raster never had.

**What cannot be stated is reported** under the ICC profile row of the save
report ([API options, "What a save could not carry"](../api-options.md)): *"Color description dropped: a BMP states
color as LCS_sRGB, as calibrated endpoints with no white point and a
power-curve gamma, or as an embedded ICC profile, and none of these could state
all the raster says"* - a white point the primaries do not name (the endpoints
carry none), a curve other than a power (the sRGB curve, BT.709's, BT.1886, PQ,
HLG) with no profile, a white point alone. The OS/2 header that
`bmp_allow_rle24` and `bmp_allow_huffman` write has no color fields at all, and
a save that takes one with a color planned now reports it (*"... the OS/2
header that RLE24 and Huffman 1D need ... has no color fields"*); it used to
drop the color header and any profile in silence. A `bmp_wrapper` payload is
saved by the JPEG or PNG writer from a copy of the raster, in a save of its
own: what that writer reports dropped of the color is reported by this save
too (it was lost with the nested save's report).

`bV4Gamma` is 16.16 fixed point and so states nothing above 65535. A gamma
outside 0.01 to 100 goes unsaid, as PNG's `gAMA` leaves one out: it is one the
reader leaves out of what it loads, and so one past what the field holds is
never converted (which would be undefined behaviour rather than a large
number). 0.01 is no 16.16 value, and is written as the nearest one inside the
range, 656/65536, so that it reads back.

An embedded profile is capped at **4 MiB** in both directions, which is what
the PNG and JPEG codecs allow and far above any real profile - a press profile
runs to a few hundred kilobytes. `bV5ProfileSize` is 32 bits, so without a
ceiling a file could name a profile of four gigabytes and the loader would try
to allocate it. A file naming one past the cap decodes untagged, and a raster
carrying one is written without it rather than into a file this codec could
not read whole; whatever else its color info states is still written.

The profile goes **after** the pixel data. Putting it before would make
`bfOffBits` depend on it, and every reader that ignores the profile still has
to find the pixels. `bV5ProfileData` is measured from the start of the DIB
header, which is where the reader here expects it.

`GIMG_META_DROP_ALL` and `GIMG_META_KEEP_RAW_ONLY` state no color space, as
they state no resolution.

Until this was written the writer emitted only a 40- or 56-byte header, so a
BMP loaded and saved as a BMP lost the color it arrived with - the one
conversion of the three that did not keep it. A profile also reaches a PNG
saved from the same document ([PNG](png.md)'s *Color on save*) and a
JPEG ([JPEG](jpeg.md)'s *Color on save*). A calibrated V4 header
states a gamut and a gamma while carrying no profile at all; that reaches a
PNG as `cHRM` and `gAMA`, and a JPEG as a profile synthesized to say it, since
APP2 is the only place a JPEG can. Pillow and GdkPixbuf both read the V4 and
V5 files this writes.

## Compliance checklist

Short reference for headers, depths, compression, and limitations. Update when
adding or restricting features.

| Area | Supported | Rejected / limitation |
|------|-----------|-----------------------|
| **File header** | `BM` magic, `bfOffBits` honored for the pixel data | Magic other than `BM` &rarr; `GIMG_ERR_FORMAT`. `bfOffBits` below 14 or past the end of a sized stream &rarr; `GIMG_ERR_CORRUPT`. `bfSize` and the reserved words are not trusted. A stream that cannot seek is refused (`GIMG_ERR_UNSUPPORTED`, with a diagnostic): the pixel data is found by `bfOffBits`, and a stream that cannot report its position cannot be read forward to it |
| **DIB header** | Sizes 12, 40, 52, 56, 108 and 124 as Windows headers; every multiple of 4 from 16 to 64 as an OS/2 `BITMAPCOREHEADER2`. All normalized into one internal header | Any other size &rarr; `GIMG_ERR_UNSUPPORTED`. Guessing at an unknown size shifts everything after the header, so it is refused rather than approximated. 40, 52 and 56 belong to both vocabularies and are read as Windows |
| **Dimensions** | 16-bit unsigned (core header), 32-bit signed elsewhere; a negative height means top-down rows | Zero width or height &rarr; `GIMG_ERR_CORRUPT`; a width above `INT32_MAX`, which is a negative `biWidth`, &rarr; `GIMG_ERR_CORRUPT` |
| **Bit depth** | 1, 2, 4, 8 (palette), 16, 24, 32, 64 | Any other value &rarr; `GIMG_ERR_UNSUPPORTED`, except under `BI_JPEG` and `BI_PNG`, where the embedded stream carries its own depth and `biBitCount` is not a constraint on it |
| **Compression** | Windows: `BI_RGB`, `BI_RLE8`, `BI_RLE4`, `BI_BITFIELDS`, `BI_JPEG`, `BI_PNG`, `BI_ALPHABITFIELDS`. OS/2 2.x: RGB, RLE8, RLE4, RLE24, Huffman 1D | Huffman 1D at other than 1 bit per pixel &rarr; `GIMG_ERR_CORRUPT`; a stream that ends early or holds bits no T.4 code matches &rarr; `GIMG_ERR_CORRUPT`. Unknown values &rarr; `GIMG_ERR_UNSUPPORTED`. `BI_RLE8` at other than 8 bpp, `BI_RLE4` at other than 4, RLE24 at other than 24, or bitfields at other than 16 or 32 &rarr; `GIMG_ERR_CORRUPT`. RLE with a negative height &rarr; `GIMG_ERR_CORRUPT`: an RLE stream's end-of-line walks one way only |
| **Channel masks** | Read from a V2+ header, or from the words following a 40-byte header; alpha from a V3+ header or from `BI_ALPHABITFIELDS` | A red, green or blue mask of zero &rarr; `GIMG_ERR_CORRUPT`; a mask whose set bits are not one contiguous run &rarr; `GIMG_ERR_CORRUPT`, because there is no unambiguous shift to read it by. An alpha mask of zero is legal and means no alpha |
| **Palette** | 4-byte entries after an info header, 3-byte after a core header; `biClrUsed` of 0 means 2^bpp | A `biClrUsed` above 2^bpp is clamped to 2^bpp, not rejected: the surplus entries are unreachable, not wrong. In a `BM` file `bfOffBits` steps over every entry the header states, at any depth (a table above 8 bpp is read as absent but skipped). A bare DIB, as an icon holds, has no `bfOffBits`, so the pixels start after `biClrUsed` entries instead: the surplus and any table above 8 bpp are skipped by length, and a table that runs past the data &rarr; `GIMG_ERR_CORRUPT` An index past the entries the file carried &rarr; `GIMG_ERR_CORRUPT` on decode, since reading it would be an out-of-bounds read |
| **Pixel data** | `stride x height` bytes read from `bfOffBits`; stride is `(width x bpp + 31) / 32 x 4` in checked `size_t` arithmetic | A file shorter than that &rarr; the stream's error. A stride or buffer size that overflows &rarr; `GIMG_ERR_LIMIT`. `biSizeImage` is ignored except as an upper bound on an embedded stream |
| **Huffman 1D** | CCITT Group 3 one-dimensional, ITU-T T.4 Tables 1 and 2 plus the shared extended makeup codes. Expanded at load into the packed 1-bit rows an uncompressed image would have held, so nothing downstream knows the file was compressed | T.4 names its runs "white" and "black" and no BMP document says which palette index each is. Settled by measurement: `q/pal1huffmsb.bmp` and `g/pal1.bmp` are one picture stored twice, and only black = index 1 decodes them alike. Runs overhanging a line are clipped, which T.4 has no reason to produce, so the load reports each |
| **RLE** | RLE8, RLE4 and RLE24: encoded runs, absolute runs padded to 16 bits, end-of-line, end-of-bitmap, delta. Overhanging runs are clipped | An absolute run or a delta that runs off the end of the data &rarr; `GIMG_ERR_CORRUPT`. RLE data needs a sized stream, since its length is not predictable from the header and it is taken from `bfOffBits` to the end of the file; an unsized stream &rarr; `GIMG_ERR_UNSUPPORTED` |
| **Embedded streams** | `BI_JPEG` and `BI_PNG` are loaded through that format's own codec and decoded by it, with the caller's load options unchanged | The payload goes to the codec the header named, never to the prober, so a wrapper cannot nest. A payload that is not of that format &rarr; that codec's error |
| **64 bits per pixel** | `BI_RGB` only, BGRA of s2.13 fixed point in linear light; each sample goes through the sRGB transfer function to reach the 8-bit raster | Microsoft publishes no specification for it; what is implemented is what bmplib and GIMP agree on, pinned by `q/rgba64.bmp` and `bmp_4x1_rgba64.bmp`. Any compression other than `BI_RGB` at 64bpp &rarr; `GIMG_ERR_CORRUPT`: no channel mask can describe a sample that is not an integer. Samples outside 0.0 to 1.0, which s2.13 can hold, clamp |
| **Color** | V4: `LCS_sRGB`, `LCS_WINDOWS_COLOR_SPACE`, `LCS_CALIBRATED_RGB` endpoints and gammas. V5: `bV5Intent`, `PROFILE_EMBEDDED`, and `PROFILE_LINKED` as a reported path | `PROFILE_LINKED` names a file, which is never opened here: the path is reported as `icc_linked_path` and a caller's `icc_resolver` may supply the bytes, which are then held to the same ceiling an embedded profile is. A path longer than 4096 bytes is not a path and is ignored. Endpoints are kept as the chromaticities they state, named or not; three gammas that disagree leave the transfer unknown rather than approximated. A profile running past the end of the file, or exceeding `max_memory`, yields no profile rather than no image |
| **Resolution** | `biXPelsPerMeter` / `biYPelsPerMeter` read into and written from the document's common metadata | Both axes must be stated: one alone describes a pixel's shape rather than its size. A negative value reads as "not stated". A negative field or one axis alone is a load warning, and refused under strict |
| **Metadata not carried** | Only the resolution (`biXPelsPerMeter`) and the colour space with an embedded profile (up to 4 MiB; a larger profile is left out and reported), under the policies that keep common metadata | Exif, XMP, comments, text, the description, a loop count, frame delays and every item after the first have no place, and a save with `GIMG_Save_Report.diagnostics` set names each kind dropped ([API options, "What a save could not carry"](../api-options.md)). A `BI_JPEG` or `BI_PNG` wrapper is saved from a bare raster, so it carries no resolution and that is reported too |
| **Document shape** | One item, decoded to `GIMG_PIXEL_RGBA8`; an OS/2 `BA` container is as many items as it holds entries | A plain BMP holds a single image, so an item index above 0 &rarr; `GIMG_ERR_UNSUPPORTED`. The `BA` exception is real: its entries are one picture rendered for different displays, and which to use is the caller's choice, not this codec's |
| **`BA` bitmap array** | The `'BA'` chain is walked and each entry loaded as the ordinary bitmap it is, through the same re-entry a `BI_JPEG` wrapper uses | An entry's `bfOffBits` counts from the start of the *container*, not the entry. The chain must advance: an `offNext` at or before the header holding it &rarr; `GIMG_ERR_CORRUPT`, which is also what makes a cycle impossible. At most 64 entries, and a container needs a sized stream since the chain is walked by absolute offset |
| **Limits** | `max_decoded_pixels` at load and at decode, `max_memory` on the pixel buffer and on an embedded ICC profile | Exceeded &rarr; `GIMG_ERR_LIMIT`, before the allocation rather than after |
| **Save** | 32-bit `BI_BITFIELDS` with a V3 header when alpha is present; 1-, 4- or 8-bit indexed (2-bit on request), optionally `BI_RLE8` or `BI_RLE4`; 24-bit `BI_RGB` otherwise. On request: OS/2 RLE24, OS/2 Huffman 1D, and `BI_JPEG` or `BI_PNG` wrappers. Bottom-up or top-down. A V4 or V5 header when the raster states a color space | A 12- or 16-bit GRAY or RGBA raster is narrowed to 8 bits first; any other raster &rarr; `GIMG_ERR_UNSUPPORTED`. A zero dimension &rarr; `GIMG_ERR_FORMAT`. A file larger than `UINT32_MAX` &rarr; `GIMG_ERR_LIMIT`, since `bfSize` cannot describe it. Top-down together with RLE &rarr; `GIMG_ERR_UNSUPPORTED`. 2-bit, RLE24, Huffman 1D and the wrappers are each written only when their own option says so: Pillow refuses a 2-bit file outright, nothing installed here reads RLE24 or Huffman 1D, and most readers refuse a wrapper, so none of them is something to produce by accident. A wrapper's payload is written by this library's own codec for that format, at that codec's defaults. A `BI_JPEG` wrapper of a raster with transparency stores no alpha, since its payload is a JPEG: the report says "Alpha dropped" when any pixel is not fully opaque, and the plain forms and the `BI_PNG` wrapper keep it. A `BI_JPEG` wrapper of a CMYK or `GIMG_CHANNEL_UNKNOWN` raster &rarr; `GIMG_ERR_UNSUPPORTED`, with the reason in the save report: `BI_JPEG` is a JPEG image as JFIF specifies it ([MS-WMF] 2.1.1.7), JFIF has one gray or three YCbCr components only, and the JPEG writer stores those rasters as components JFIF does not describe; GDI gives CMYK bitmaps compression values of their own (`BI_CMYK`, `BI_CMYKRLE8`, `BI_CMYKRLE4`), none of them JPEG. Until 2026-11 such a wrapper was written, and read back by this library as the same picture. Every RLE is measured against the plain rows and used only when it is smaller |

## Where this codec differs from other decoders

Each is a place the format is silent, or an installed decoder is wrong, and
each is pinned by a fixture and named at the test that asserts it.

| Case | This codec | Elsewhere |
|---|---|---|
| 16-bit `BI_RGB` | 5-5-5, the only layout defined without `BI_BITFIELDS` | Decoders that assume 5-6-5 read green and red from the wrong bit spans |
| Expanding a sub-byte channel to 8 bits | `round(v x 255 / max)`, the rule PNG 13.12 states and the correctly rounded value | Pillow and netpbm truncate; GdkPixbuf replicates bits. All four agree at 0 and at the maximum and differ by at most 1 between, so no single one of them is a byte-exact reference for a 16-bit file |
| 32-bit `BI_RGB` fourth byte | Ignored by default; alpha only when the caller asks for the heuristic | The same, in every decoder reachable from here. This codec was previously the odd one out |
| A declared alpha mask | Honored as written | Pillow opens `bmp_4x4_32bit_alpha.bmp` as RGB and discards the alpha, so it is not a reference for this case |
| RLE4 | Each encoded run alternates the two nibbles of its value byte | Pillow decodes RLE4 incorrectly: on bmpsuite's `g/pal4rle.bmp` it disagrees with GdkPixbuf, with netpbm, and with a decoder written from the specification, all three of which agree with this library |
| RLE delta | Encoding resumes at the offset position; skipped pixels keep the raster's zeroed value | Pillow stops emitting after the delta in `bmp_8x2_rle8_delta.bmp`, so it is not a reference for this case either |
| RLE with top-down rows | Refused: the format does not allow the pair | Pillow decodes bmpsuite's `b/rletopdown.bmp` anyway. GdkPixbuf and netpbm refuse it, as this codec now does |

A `biClrUsed` larger than the depth allows is clamped rather than refused, and
a non-contiguous channel mask is refused rather than guessed at. Both are
judgments about which malformations are recoverable: an unreachable palette
entry changes no pixel, while a mask with a hole in it has no shift that would
reconstruct one.

## Tested scope

- **Fixtures** live in `tests/data/bmp/` - 42 BMP files, and beside them the
  JPEG and PNG payloads the two wrapper fixtures carry, so that a test can
  decode a wrapper and its payload separately. All are generated by
  `tests/data/bmp/generate.py` rather than vendored. Pillow writes the four
  variants it can, and everything else is assembled byte by byte, because the
  interesting cases for a decoder are exactly the ones common writers never
  produce: 5-5-5 against 5-6-5, top-down rows, the core and OS/2 2.x headers,
  the three RLE encodings, the V4 and V5 color fields, and the deliberately
  malformed files.
- **The pattern the fixtures carry** is a 4x4 block in which every component
  differs across the image, so a channel swap, a row flip or a stride error
  shows up as a specific wrong pixel rather than as a plausible-looking image.
  The 1-bit fixture is a checkerboard for the same reason: a shift error in
  the bit unpacking inverts it instead of producing something that still looks
  like a checkerboard.
- **The conformance corpus is bmpsuite**, Jason Summers' published BMP test
  suite, used as a development oracle from a scratch directory and not
  vendored - the same treatment PngSuite gets for PNG. `make bmpsuite
  BMPSUITE=<dir>` runs all 91 files through the codec and reports what agreed
  with what; today, 8 are refused as intended, 37 are checked against a
  decoder written from the specification, 82 are corroborated by another
  decoder, and nothing disagrees. `tools/oracle/fetch.sh` provides the corpus,
  at the commit `tools/oracle/VERSIONS` pins.
- **No other decoder is treated as the answer.** Four may be present - Pillow,
  GdkPixbuf, netpbm's `bmptopnm`, and bmplib, which is built from source by
  `tools/oracle/fetch.sh` because no package here ships it - and no two of them
  agree: see the differences table above. What checks the codec is a set of decoders
  written from the format description inside `bmpsuite_sweep.py`, for RLE4,
  RLE8, RLE24 and the `BI_BITFIELDS` channel layouts, with the installed ones
  as corroboration and each one's reach declared per file. They earn their
  place: `q/rgb16-231.bmp` and `q/rgb16-3103.bmp` have channel layouts none of
  the three installed decoders reads correctly, and `q/rgb24rle24.bmp` is
  refused by all of them. bmplib earns its place differently: it is the only
  one that reads OS/2 Huffman 1D, the OS/2 `BA` container and 64-bit files, the
  three the "Not implemented" section below names. It is used as a separate
  process and never linked, because it is LGPL/GPL and this library is not.
- **A nested bitmap array is refused.** An OS/2 `BA` container whose entry is
  itself a `BA` recursed without bound, because the loader dispatches on the
  magic and an entry beginning `BA` comes straight back into the array reader.
  The 64-entry cap and the strictly-advancing `offNext` check both bound one
  level's breadth; neither bounds depth. Found by the GIF fuzz harness, which
  reaches this codec through the shared magic probe, as a stack overflow
  rather than as any `GIMG_Result`. The minimised input is pinned verbatim by
  `BmpDecode.ANestedBitmapArrayIsRefused`.

- **The OS/2 variants no second reader reads**, in
  `tests/codec/test_bmp_os2_spec.cpp`, on files built in the test from pixel
  values it chooses: the 1.x `BITMAPCOREHEADER` at 1, 4, 8 and 24 bits and
  every row padding from 1 to 33 pixels wide; the 2.x `BITMAPCOREHEADER2` at
  every size from 16 to 64 bytes, at every depth, and with a `cclrUsed` of 20;
  RLE24 (runs, absolute runs with their padding, from 1 to 300 pixels wide,
  under 20-, 44- and 64-byte headers); RLE8 and RLE4 under a 2.x header;
  Huffman 1D at widths across the T.4 code's boundaries (63, 64, 1728, 1792,
  2560, 2561, 2700, 5200: one makeup, the last of Table 2, the extended ones
  and more than one); and a `BA` array of three different bitmaps. Every pixel
  must be the one the test put there. The T.4 tables in the test are typed in
  and calibrated: they are prefix-free, both colors sum to the Kraft total
  1 - 15/4096, and they decode bmpsuite's `q/pal1huffmsb.bmp` (written by
  another encoder) into its uncompressed twin `g/pal1.bmp`, which this codec
  must read the same. An RLE24 reader written in the test from the syntax
  consumes bmpsuite's `q/rgb24rle24.bmp` exactly (one end-of-line a row but
  the last, one end-of-bitmap) and this codec must decode it to the same
  pixels. RLE24 is also checked against an uncompressed rendering: fourteen
  RLE24 files (1 to 300 pixels wide, runs and literals) and one whose stream
  leaves pixels undefined (a row ended early by an end-of-line, a delta along
  a row and one onto a later row, rows an end-of-bitmap never reaches) are
  each written beside the same picture as 24-bit `BI_RGB` under a 40-byte
  header, and the two must decode to the same pixels wherever the stream
  defines one, the rest transparent black. bmplib, the only reference here
  that reads RLE24, must read all 30 files as the picture the test chose, so
  the test's encoder is not only agreeing with this codec. Each fixture was
  seen to fail on a planted decoder defect in its path.
- **Properties that need no oracle at all.** `bmp_8x2_4bit.bmp` and
  `bmp_8x2_8bit.bmp` encode the same indices through the same palette, so
  their decoded output must be identical - which catches a defect in exactly
  one of the two unpacking paths, where comparing either against a reference
  separately would not. The same shape covers OS/2: one picture written under
  a 16-byte, a 40-byte and a 64-byte header must decode three times the same
  way. And a `BI_JPEG` or `BI_PNG` wrapper must decode to what its extracted
  payload decodes to on its own, which isolates the wrapper from the JPEG and
  PNG codecs whose own suites cover them. The sweep checks all three.
- **A file nothing can check is a failure** in the sweep, not a pass. An
  unverified pass is not a pass, and leaving those silent is how a sweep comes
  to mean less than it appears to.
- **Encoder output is read back by decoders that are not ours.** The encode
  tests leave each file they write in `tests/out/bmp/` with a sidecar holding
  the pixels it was meant to hold, and `verify_bmp_output.py` decodes them
  with Pillow, with GdkPixbuf and with bmplib; `make test` fails when they
  disagree. Our decoder agreeing with our encoder proves nothing about either
  - a channel swap, a row flip or a stride error that both halves share reads
  as success from the inside. Thirteen files cover the writer's forms: 1-, 2-,
  4- and 8-bit indexed, RLE4, RLE8, RLE8 with an absolute run, OS/2 RLE24,
  OS/2 Huffman 1D, top-down, 24-bit, 32-bit with alpha, and a V5 header
  carrying a profile. bmplib is what makes the list that long: it is the only
  one of the three that reads the 2-bit, RLE24 and Huffman outputs, so
  `tools/oracle/fetch.sh bmplib` has to have been run for `make test` to pass.
- **The two wrapper forms are the gap in that paragraph.** `BI_JPEG` and
  `BI_PNG` output is checked for a correct header and a real JPEG or PNG
  payload, and round-tripped, but only through this library's own decoders.
  No outside reader has confirmed either: Pillow, GdkPixbuf and bmplib all
  refuse a wrapped BMP, which is why those two files are not written to
  `tests/out/bmp/` at all rather than published and silently skipped.
- **Both mask placements are covered:** the three masks following a 40-byte
  `BITMAPINFOHEADER` (`bmp_4x4_16bit_565.bmp`) and the four inside a 56-byte
  `BITMAPV3INFOHEADER` (`bmp_4x4_32bit_alpha.bmp`).
- **Malformed input** has its own fixtures and its own expected result each:
  wrong magic, zero width, an unknown header size, a non-contiguous mask,
  truncated pixel data, an offset past the end of the file, a palette index
  with no entry behind it, a top-down RLE bitmap, and an ICC profile pointing
  past the end of the file. A rejected file is also asserted to have said why,
  through the diagnostics.
- **Limits** are asserted in both directions: a `max_decoded_pixels` of 15 and
  a `max_memory` of 8 each reject the 4x4 fixture, limits that fit let it
  through and still decode correctly, and a limit smaller than an embedded
  PNG's payload refuses the wrapper that carries it.
- **Fuzzing.** `fuzz_bmp_load` and `fuzz_bmp_encode` each have a seed corpus under
  `tests/fuzz/corpus/<name>/`, built with ASan and
  UBSan and `-fno-sanitize-recover=undefined`. Only `*.seed` files are tracked;
  campaign units are gitignored. BMP is the parser in this
  library that most directly indexes a buffer from sizes the header supplied -
  the stride from `biWidth` and `biBitCount`, a palette index against an entry
  count, an RLE run against a row - so it is the one that most needs them.
  Because `gimg_doc_load` dispatches on the bytes rather than on the harness's
  name, `fuzz_bmp_encode` also feeds the BMP writer rasters decoded from PNG
  and JPEG.
- **One invariant ties the writer's choices together:** every fixture that
  loads is saved back under all eight combinations of palette, RLE and row
  order, and each result must load and decode to the same picture. It walks
  the fixture directory rather than a list, so a fixture added for some other
  reason is covered the moment it lands. Run over bmpsuite as well while this
  was written - 666 round trips across its 91 files - it found nothing, which
  is the answer that was wanted from it.
- **Coverage is read for the branches nobody tested, not for the number.**
  Doing that turned up three: `BI_ALPHABITFIELDS`, whose four masks follow a
  40-byte header rather than living inside it; the clamping of a `biClrUsed`
  larger than the indices can address; and the whole absolute-run branch of
  the RLE8 *encoder*, which the run-heavy fixture never reached because every
  row of it was runs from end to end. All three have fixtures now. What
  remains uncovered is allocation failure, I/O failure, and internal-error
  guards - paths that need fault injection to reach, and that the fuzzers
  exercise structurally.
- **Counts:** 63 tests in `testBmp_decode` - 3 in `BmpCodec`, 39 in
  `BmpDecode`, 18 in `BmpLoad` and 3 in `BmpToPng`, which carries the
  conversions that start from a BMP - and 43 in `testBmp_encode`. Both
  binaries are built and run under ASan and UBSan by `make test-asan` as
  well.
- **Defects this found, all now fixed:** a top-down RLE bitmap was decoded
  bottom-up and came out silently upside down; the undefined fourth byte of a
  32-bit `BI_RGB` pixel was read as alpha, which put holes in any file whose
  spare bits were merely dirty; a resolution was lost in both directions and a
  fabricated 72 dpi written in its place; and every OS/2 2.x header, every
  `BI_JPEG` and `BI_PNG` wrapper, and every V4 or V5 color field was refused
  or skipped.

<a id="format_bmp_gaps"></a>

## Not implemented

- **Opening a linked color profile.** `PROFILE_LINKED` states a file path
  rather than carrying a profile, and this codec never opens it: following a
  path that arrived inside an image is acting on data, and is the shape of a
  directory traversal. The path is *reported* instead, as
  `GCOL_Color_Info.icc_linked_path`, and a caller who wants the profile
  supplies `GIMG_Load_Options.icc_resolver` and hands the bytes back. That
  keeps every path decision with the code that knows where the image came
  from - which directories are its own, and whether a Windows path out of a
  1990s BMP should be mapped onto a local profile at all. The one published
  example, bmpsuite's `q/rgb24lprof.bmp`, names `C:\temp\test?.icc`, so the
  question is rarely "may I open this" and usually "what would this even mean
  here".

Nothing the format defines is left unimplemented.

---

Back to [Format and specification references](formats.md).
