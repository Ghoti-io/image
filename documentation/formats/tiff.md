@page format_tiff TIFF
<a id="md_documentation_2formats_2tiff"></a>
<a id="md_libs_2image_2documentation_2formats_2tiff"></a>

# TIFF

The TIFF codec reads a baseline subset of TIFF 6.0 and writes grayscale, RGB,
RGBA and CMYK.
This page says which parts, how each claim was checked, and - at greater
length than the other format pages, because the absences outnumber the
presences today - what is deliberately not here. Back to
[Format and specification references](formats.md).

## Normative references

- **Specification:** [TIFF Revision 6.0, final, 3 June 1992](https://web.archive.org/web/20210108172930/https://www.adobe.io/content/dam/udp/en/open/standards/tiff/TIFF6.pdf),
  Adobe Systems. Sections referenced below by their numbers in that document.
- **BigTIFF** (version 43) is read. A save writes it when an offset does not
  fit in 32 bits, or when the caller asks; the save section says which.

Codec-owned allocations use the codec allocator, as the development conventions
require; the document and its rasters
use the document allocator.

## Parts implemented

**Structure (sections 2 and 3).** Both byte orders. The header, the IFD chain,
and directory entries of every type the specification defines, with a value
read from the entry itself when it fits in four bytes and from the offset
those bytes hold when it does not. Every IFD becomes one document item.

**BigTIFF.** Version 43 is the same directory with wider fields. The header
is 16 bytes: the byte order, version 43, an offset-size field of 8, a zero
word, then an 8-byte offset to the first IFD. Each IFD has an 8-byte count,
20-byte entries and an 8-byte next pointer, and a value is read from the
entry when it fits in eight bytes. LONG8 (16), SLONG8 (17) and IFD8 (18) are
the 64-bit types. Strip, tile, SubIFD and JPEG-table offsets use them when
the file is BigTIFF. An offset-size field other than 8 is
`GIMG_ERR_UNSUPPORTED` and the diagnostic names that field. A reserved word
other than zero is `GIMG_ERR_CORRUPT`. The whole file is still held in
memory, and `max_decoded_pixels` still applies.

**Counts, offsets and sizes past 32 bits.** An entry's count is read as the
64 bits BigTIFF gives it, and every count, offset and byte size the loader
derives from one is taken at 64 bits and compared with the file before it is
narrowed to a `size_t`. A value larger than the file cannot lie inside it and
is skipped as outside the file (refused, for a tag that decides how the
samples are read); it is never cut down to a count that fits. A value inside
the file goes through the same limits as any other: metadata past the
four-mebibyte guard is dropped with a warning and past `max_metadata_size`
refuses the load, and a block table, colour map or blob the directories may
not keep (256 MiB across the document) refuses the load with
`GIMG_ERR_LIMIT` before the copy is allocated. A BigTIFF directory may hold
65,536 entries, one per tag number; one that claims more must repeat a tag
and is refused as damaged (`GIMG_ERR_CORRUPT`, so a later page that does it
is dropped and the pages before it kept). On a host whose `size_t` is 32
bits a stream, and so a file, cannot pass 4 GiB, so every value or offset past
that is outside the file; a block whose rows (its row bytes times its rows
inside the picture) do not fit in a `size_t` is refused at load with
`GIMG_ERR_LIMIT`, "a strip or tile is larger than this host can address", and
a diagnostic that would carry an offset past `SIZE_MAX` (a directory a file
names past its own end) carries `SIZE_MAX` instead. Nothing a file can say
reaches that refusal on a 64-bit host. The number of strips or tiles the
geometry implies is counted at 64 bits as well, so a page as large as the
fields allow names the same number of blocks on every host. Before this, a row of 2^32 bits or more
wrapped on such a host, and the row converter read a whole row's samples out
of the few bytes the wrapped size had asked the strip for.

**Pyramids.** A reduced-resolution copy is a `GIMG_ITEM_LEVEL` of the page it
belongs to rather than a second picture, in both of the format's spellings:
`NewSubfileType` bit 0 on a directory in the main chain, and a `SubIFDs` entry
(330) hanging off the full-size page (Technical Note 1). A caller counting the
pictures in a document must not count a smaller copy of one of them, and the
role is how the model says so.

**A directory that cannot be read.** The first directory must read: without it
there is no picture, and the load fails as before. A later directory in the
chain that cannot (an offset past the end of the file, a truncated or corrupt
entry table, a chain that points at a directory already read, or a compression
this codec does not undo) ends the chain there. The pages before it
are kept, the load succeeds, and the load diagnostics carry a warning at the
offset of the one dropped; the reasons it gave are reported as warnings too.
Every one of those diagnostics has `item_index` set to the page the dropped
directory would have been (for a dropped level, the page it belongs to). A
refusal of a directory names it the same way: `item_index` is its page and
`offset` is the directory's byte offset.
A next-directory offset may be smaller than the directory it is read from:
a writer is free to lay its directories out in any order, so the chain is
followed to any offset inside the file that names a directory not yet read,
and every page loads. Only naming a directory a second time ends the chain.
A `SubIFDs` entry that cannot be read, including one naming a directory already
read, drops only that level. Limits (`max_frame_count`, the directory and
retained-metadata caps) and allocation failures still refuse the whole file.

**What a load goes on without.** Each of these (and each damaged directory
above) is refused under `GIMG_Load_Options.strict`, which fails the load at
the first damage, or at the first of them when there is none, with the result
its `cause` names (see [API options, "What a decode or a load recovers from"](../api-options.md)): damage is
`GIMG_ERR_CORRUPT`; a pixel aspect ratio whose terms pass 32 bits, and a
directory in a form this codec does not read, are a valid file the model
cannot hold, `GIMG_ERR_UNSUPPORTED`; metadata past the built-in size guard
is left out for the default of `max_metadata_size`, `GIMG_ERR_LIMIT`. It
otherwise appends a `GIMG_DIAG_WARNING`
to the load's diagnostics, with `item_index` the page, `offset` the
directory entry's and `chunk_or_tag_id` the tag, and the load carries on: an
entry of a type this codec cannot size or whose values lie outside the file
(when the tag does not decide how the samples are read - one that does is
refused; a Predictor's is judged below), an entry with no values, a tag repeated in one directory (the first
is used), metadata larger than any real one (ImageDescription, the ASCII
information tags, ICCProfile, JPEGTables, XMP; dropped), a RATIONAL with a
pixel aspect ratio under ResolutionUnit 1 whose lowest terms pass 32 bits
(ignored), an XResolution or YResolution of zero, a ResolutionUnit TIFF 6.0 does not define (past 3), or one of XResolution and YResolution without the other (no resolution or ratio is taken from the directory; each was dropped without a word, or became a resolution with that axis at 0, until 2026-11-29), a RATIONAL with a
zero denominator or a value of the wrong type or count where a resolution,
StoNits, WhitePoint, PrimaryChromaticities or YCbCrSubSampling is read
(ignored), a WhitePoint or PrimaryChromaticities no colour transform could
use - a y of zero, three primaries on one line, or the two together with no
inverse, where the primaries go - and an ICCProfile that is not a profile, is
damaged, or describes nothing usable (left out; see
[API options, "Color info"](../api-options.md); a Lab page's WhitePoint and a LogLuv page's
tags are not judged, as neither is attached), YCbCrCoefficients or ReferenceBlackWhite out of range (their
defaults used), a YCbCr page whose ImageWidth or ImageLength, or TileWidth
or TileLength, is not a multiple of the subsampling, which section 21 does
not allow (read padded: see "YCbCr" below; named by tag 530, at the
directory), a YCbCr page whose YCbCrSubsampleVert is greater than its
YCbCrSubsampleHoriz, which section 21 does not allow either (read as stored:
see "YCbCr" below; tag 530, at the directory), a YCbCr page with a
subsampling of 3, which section 21 does not define (read with the section's
data units: see "YCbCr" below; tag 530, at the directory), a tiled page whose TileWidth
or TileLength is not a multiple of 16, which section 15 requires (read as
stored: see "Storage layout" below; tag 322 when TileWidth is one at fault,
323 otherwise, at the directory), JPEG table tags listing more tables than a frame has
components, and a value too large for the field it sets in a tag that does not
decide how the samples are read (ResolutionUnit, ExtraSamples, Orientation,
NewSubfileType, JPEGProc, JPEGRestartInterval, InkSet, NumberOfInks;
skipped). On a separated page, so are the contradictions the next section
lists: an InkSet the specification does not define, CMYK on a page without
four inks, a NumberOfInks or an InkNames that disagrees with the samples, and
a malformed DotRange. A Predictor (317) under a compression that applies
none - anything but LZW (5) and Deflate (8, 32946) - has no effect there:
it is ignored, the samples read as stored (see the table of differences from
libtiff), and at a value a specification defines (2, and Technical Note 3's
3) nothing is reported, since the file is valid and nothing was left out
(until 2026-11-30 it was reported, and a strict load refused it). Any other
value there, one no specification defines, is reported, with its entry's
offset; and so is a Predictor entry that cannot be read at all (a type
this codec cannot size, values outside the file, or a value too large for
its field) under such a compression, since its value would be ignored
whatever it was, with a warning of its own at the entry. Under LZW and
Deflate, and under a compression this codec does not read, such an entry
refuses the directory, as any damaged tag that decides how the samples are
read does. A value too large
for its field in a tag that does decide (ImageWidth, ImageLength,
BitsPerSample, Compression, Photometric, SamplesPerPixel, RowsPerStrip,
TileWidth, TileLength, PlanarConfiguration, Predictor where one applies,
FillOrder, SampleFormat, T4Options, T6Options, YCbCrSubSampling) refuses the
directory: it used to be cut down to fit, so a LONG Compression of 65537 read
as 1.

**Tags read (sections 8 and 15).** ImageWidth, ImageLength, BitsPerSample,
Compression, PhotometricInterpretation, StripOffsets, SamplesPerPixel,
RowsPerStrip, StripByteCounts, XResolution, YResolution, PlanarConfiguration,
ResolutionUnit, ColorMap, TileWidth, TileLength, TileOffsets, TileByteCounts,
ExtraSamples, SampleFormat, and section 16's InkSet, InkNames, NumberOfInks
and DotRange on a separated page. Every default the specification states is
applied, so a tag's absence means what section 8 says it means rather than
zero.

**Storage layout.** Strips and tiles, both assembled into one raster. A tile's
stored data is the full tile size even where the tile overhangs the right or
bottom edge; the padding is read and dropped. Section 15 requires TileWidth
and TileLength to be multiples of 16; a tile of any other size is read as it
is stored, with a load warning, and a strict load refuses the file. libtiff
reads such tiles too ("Nonstandard tile width ..., convert file" is its
warning), and measured against 4.7.0 on 2026-11-30 (8-bit gray, 20x20, tiles
of 1x1 to 24x24) it reads every one as this codec does, as does image-rs's
tiff crate.

**Metadata.** The ICC profile (34675) reaches the raster's colour info and is
written back unchanged - a TIFF is what professional colour work is stored in,
and a profile dropped in passing makes a file's colours mean something else.
A tag whose bytes are not a usable profile is left out at load with a warning
and, since the codec keeps no raw copy of the tag, is not written back by a
TIFF save either: bytes that are not a profile are never reported or written
as one.
WhitePoint (318) and PrimaryChromaticities (319) reach the same place as the
raster's gamut: TIFF states both as RATIONALs, so what arrives is exact and
`gcol_gamut_identify()` names it if it has a name. The two tags are separate
in the format, so a file may carry either alone, and `primaries_stated` and
`white_stated` say which arrived. Three primaries are what make a gamut, so a
white point by itself is carried without claiming to be one - which is what
stops a save as PNG writing a `cHRM` whose primaries are all `(0, 0)`.
A Lab page is the exception, and the section below says why: there tag 318
is the reference white of the conversion, and neither it nor the file's
primaries is attached as an RGB gamut.
**TransferFunction (301) is carried as the table it is**: 2^BitsPerSample
sixteen-bit entries (one table, or three, red, green and blue; on an RGB,
Palette, YCbCr, WhiteIsZero or BlackIsZero page of integer samples). A table
every entry of which is within one of linear's, sRGB's, PQ's, HLG's or a power
curve's own table - the curve evaluated at i / (2^BitsPerSample - 1) and
rounded, the exponent of a power found from the middle entry - is that curve
(`GCOL_Color_Info.transfer` names it). Any other is a sampled curve
(`GCOL_TRANSFER_SAMPLED`), and three that differ are one curve per channel
(`GCOL_TRANSFER_PER_CHANNEL`), each named or sampled; a gray page has one
channel, whose table is the first. A table for samples of more than 16 bits or
of floating point is reported as a valid file the codec does not read as a
curve (`GIMG_DIAG_CAUSE_UNREPRESENTABLE`); one of a type other than SHORT or a
count other than one or three times 2^BitsPerSample as damage
(`GIMG_DIAG_CAUSE_DAMAGE`, `GIMG_ERR_CORRUPT` under strict). The page then
states no curve, not the default below.
On a page the function is not used with (section 20: CMYK, Lab and the rest)
the tag is passed over in silence. A
WhiteIsZero table runs from white and is read reversed. **A page with
WhitePoint, PrimaryChromaticities or both and no TransferFunction reads as a
gamma of 2.2**, section 20's default ("a single table corresponding to the
NTSC standard gamma value of 2.2"), on the pages the function applies to
(RGB, Palette, YCbCr, WhiteIsZero, BlackIsZero) at any depth; a WhiteIsZero
page's curve is its light's, as after the decode inverts the samples. It is
not applied where a TransferFunction is present but not read (its curve is
then the file's, unknown here), where an ICC profile states the curve, on a
Lab, LogLuv or separated page, or to a page with neither tag (section 20 leaves
that to the application). Until 2026-11-30 the default was not applied, and
such a page stated a gamut and no curve. ImageMagick 7.1.1-43 reports a gamma
of 0.454545 for every page, with the tags or without them and whatever a
TransferFunction says, ExifTool lists the tags a file carries and supplies no
default, and Pillow reads none of them as color: no reader at hand reads the
default otherwise, so it is not an option.
ImageDescription (270) becomes the description. DocumentName (269), Make
(271), Model (272), PageName (285), Software (305), DateTime (306), Artist
(315), HostComputer (316) and Copyright (33432) are kept as raw metadata and
written back, the same way XMP (700) is; so is InkNames (333), below.
**Every directory's are kept, as its own** ([API options, "Per-item metadata"](../api-options.md)): the
first directory's description, resolution, XMP, informational strings and ink
names are the document's metadata, a later page or level that keeps exactly
those shares them, and one that keeps anything else - another description, no
XMP, names of its own - is given metadata of its own, which is the whole
statement for that item. A save writes each page's metadata, the item's own or
the document's, so a multi-page TIFF comes back with every page's tags where
they were. (Until 2026-11-29 a later page's tags were read and dropped, and a
save wrote the first page's onto every page.) Copyright may be
two notices separated by a NUL, and both are kept. DateTime is not checked
against the `YYYY:MM:DD HH:MM:SS` pattern: a file that wrote something else
still round-trips. A save follows `metadata_policy`: `GIMG_META_DROP_ALL`
writes none of these, `GIMG_META_KEEP_COMMON_ONLY` the description alone,
`GIMG_META_KEEP_RAW_ONLY` the raw tags and XMP without the description, and
`GIMG_META_STRIP_GPS` everything but the XMP packet, which can carry a
location and is not parsed. A page whose metadata holds no XMP tag 700 gets
the packet `gimg_meta_raw_xmp()` gives - a JPEG's main and extended XMP
joined into one, or a PNG's or a WebP's packet - as its tag 700, so XMP that
arrived in another format is carried, whole. The ICC profile and the resolution follow the
rule the BMP and PNG writers apply to them: `GIMG_META_DROP_ALL` and
`GIMG_META_KEEP_RAW_ONLY` leave both out, and the other four policies write
them.

**Colour on save.** A page whose raster carries a profile writes it (34675).
A raster that states a colour model without one used to have it dropped in
silence; now, under the same four policies, the page states what is true of it
and reports the rest, the first that applies:

| Raster's `GCOL_Color_Info` | Written |
|---|---|
| An RGB page, or a gray page that states no primaries beside a curve a table can state, whose model libs/color builds a profile for (`gimg_color_icc_synthesize()`: read back and used only when it states the raster's model) | ICCProfile (34675) holding that profile; a gray profile's missing primaries are reported |
| A gamut (primaries and a white, or primaries that name their space) and a curve a table states, on a gray or RGB page | WhitePoint (318), PrimaryChromaticities (319), each coordinate over 1,000,000, and TransferFunction (301) |
| A curve whose light stays within 0 to 1, on a gray or RGB page | TransferFunction: 2^BitsPerSample entries (256 at 8 bits, 65,536 at 16), entry i the curve's linear light at i / (2^BitsPerSample - 1) as 0 to 65535, rounded; a sampled curve of that length is copied, and an RGB page whose channels differ gets three tables |
| Primaries with no white point, and such a curve | PrimaryChromaticities and TransferFunction |
| A white point the above did not write, and such a curve | WhitePoint and TransferFunction |

PrimaryChromaticities and WhitePoint, together or either alone, are written
only beside a TransferFunction: a page with either and no table has section
20's default curve, a gamma of 2.2, which this library's reader applies and a
raster with another curve, or none, did not state. Until 2026-11-30 primaries
with no white, or a white alone, were written without a table, on the
reasoning that only both make a page colorimetric. A
Display P3 raster with the sRGB curve whose page takes no profile is the three
tags; ExifTool, ImageMagick and Pillow read the P3 coordinates, and Pillow's
table is within one of IEC 61966-2-1's formula evaluated independently (PQ's
within one of SMPTE ST 2084's). Whatever none of these
states - a curve that leaves 0 to 1, an absolute scale the table's reader would
not restore, a gamut or a white with no curve
beside it (none of the three tags is written), anything on a separated page, where section 20
uses no TransferFunction - is reported once under the ICC profile row of the
save report ([API options, "What a save could not carry"](../api-options.md)): *"Color description dropped: a TIFF
page states color as an ICC profile ..."*.
The writer reads raw metadata under the format id `"tiff"` only, so Exif, further
comments and other formats' blocks are not carried (there is no Exif directory
to write), and a save with `GIMG_Save_Report.diagnostics` set names each kind
dropped, along with a loop count or frame delays, a cursor hotspot, and a
thumbnail or alternate item whose role the page does not keep (only the level
role is) - see [API options, "What a save could not carry"](../api-options.md).
Orientation (274) is applied
rather than carried. The Exif sub-IFD (34665) is not read: it is an offset
to another directory, and preserving one by copying bytes would preserve
offsets that no longer point anywhere.

**YCbCr (section 21).** Any subsampling up to 4x4, converted to RGB on the
way out. Section 21 constrains ImageWidth and ImageLength, and TileWidth and
TileLength, to multiples of the subsampling; a page that is not is read as
it is stored, the last data unit of a row or column of units holding
samples for pixels past the edge, which are dropped, with a load warning,
and a strict load refuses it. That padded reading is libtiff's too: measured
against 4.7.0 on 2026-11-30 over 376 pictures (2x1, 2x2, 4x1, 4x2 and 4x4,
widths and heights of whole units and one and several samples short of them,
one strip and a strip per unit row, distinct samples so that each pixel names
the sample it came from), every partial unit was read the same way, so there
is no second reading to offer. Section 21 also says "YCbCrSubsampleVert
shall always be less than or equal to YCbCrSubsampleHoriz"; a page whose is
greater (1x2, 1x4, 2x4) is read as stored, with a load warning, and a strict
load refuses it. Its data units are laid out as at any other subsampling (h*v
luma samples in rows of h, then Cb and Cr, a unit row spanning v image rows),
so it has a defined reading; libtiff 4.7.0 reads 1x2 exactly so (measured
2026-11-30, every luma sample and every unit's chroma distinct) and refuses
1x4 and 2x4 outright, which is no other reading. Under JPEG compression the
subsampling read is the JPEG's own, but the field is still one the section
does not allow. A subsampling of 3 in either field is not one of the values
section 21 gives (1, 2 and 4), so it is damage: the page is read with the
section's data units, which are as well defined at 3x1, 3x3 or 4x3 as at
2x2, with a load warning (tag 530), and a strict load refuses it (until
2026-11-30 it was read without a word). libtiff 4.7.0, measured as a black
box on 2026-11-30 at 3x1, 3x2, 3x3, 4x3, 1x3, 2x3, 5x1, 5x5, 8x1, 8x8, 0x1
and 1x0, refuses every subsampling but 1, 2 and 4 when it opens the file
("Invalid YCbCr subsampling"), which is no other reading, so there is no
option. Zero, which has no data unit, and a value past 4 are refused,
`GIMG_ERR_CORRUPT`, by either load. The multipliers are computed from the file's own `YCbCrCoefficients`
rather than borrowed from JPEG's rounded constants, and the arithmetic is the
scaled-integer form every implementation uses - which is what makes it agree
with libtiff sample for sample rather than by one on the green channel. See
the deviations table. ReferenceBlackWhite (section 20) is applied first:
each code is expanded to (code - ReferenceBlack) * CodingRange /
(ReferenceWhite - ReferenceBlack), CodingRange 255 for Y and 127 for Cb and
Cr, and the expanded values enter the products at sixteen fractional bits
rather than rounded to whole codes, which with the full-range default is the
same arithmetic as above. Reference levels or coefficients that would take
that arithmetic past 64 bits (a range about one code wide or narrower, a
LumaGreen of almost nothing) are evaluated in double precision instead.

**Colour.** Grayscale (photometric 0 and 1) comes back as GRAY8 or GRAY16.
WhiteIsZero is complemented on the way out. RGB and a palette come back as
RGBA8 or RGBA16, which is what the BMP and GIF decoders also hand back at
eight bits. A ColorMap is narrowed to eight bits by its high byte, as libtiff
narrows it, and not with the rounding PNG 13.12 states that this library uses
for every other depth conversion: measured over libtiff's
`depth/flower-palette-08.tif`, the high byte agrees with libtiff on all 3,139
pixels and the rounded rescale on 2,709. A map whose every entry is under 256
is read as eight-bit values (the deviations table). A separated image
is described in its own paragraph below. YCbCr and Lab are ways of storing
colour rather than rasters this library carries; both are described below and
both come back as RGBA8.

**Separated images (section 16).** PhotometricInterpretation 5, at 8 or 16
bits, one sample per ink.

- **Which raster.** InkSet (332) 1 says the inks are cyan, magenta, yellow and
  black, in that order, and is what an absent InkSet means: such a page of
  four inks comes back as CMYK8 or CMYK16. InkSet 2 says the inks are
  something else, which nothing but InkNames describes, so the page comes back
  as a `GIMG_CHANNEL_UNKNOWN` raster - the model for channels whose meaning
  the raster does not carry - of one channel per ink, in the file's sample
  order, at the file's depth, built by `gimg_pixel_format_multichannel()`: 1
  to 255 inks (four inks with InkSet 2 are an UNKNOWN raster too, whatever
  they are called). A CMYK raster would tell every conversion that the inks
  are CMYK, which is the one thing InkSet 2 says they are not.
- **What a sample means.** Both rasters say `GCOL_CMYK_POLARITY_REFLECTION`:
  every channel is the ink's coverage, 0 for none and full scale for a solid
  - the reverse of a JPEG's Adobe samples, which say `GCOL_CMYK_POLARITY_INK`.
  On an UNKNOWN raster that field is how this codec says the channels are ink
  amounts at all. A conversion to RGB and a colour transform read the
  polarity, and refuse a CMYK raster that does not state one; they do not
  convert an UNKNOWN raster.
- **What the inks are.** InkNames (333), NUL-terminated names in sample
  order, reaches the page's raw metadata as format `"tiff"`, tag 333, as the
  file stored it (a missing last terminator added), when the page is
  separated and the list names every ink: the document's for the first page,
  and the item's own for a later page whose names (or other kept tags) are
  not the first page's. InkSet 1 needs no names and section 16 says a file
  should not carry them; one that does is not wrong and its names are kept.
  The TIFF writer writes them back on each page of InkSet 2 whose inks they
  name (see Save); every other save - another format, a CMYK page, names that
  do not name each ink - reports them, when `GIMG_Save_Report.diagnostics` is
  set, among the format-specific metadata it did not carry.
- **How many inks.** SamplesPerPixel, which the samples are read by.
  NumberOfInks (334) only describes it.
- **DotRange (336)** says which sample value is the 0% dot and which the 100%
  dot, as one pair for every ink or one pair per ink, by default 0 and
  2^BitsPerSample - 1. It is read, and every ink is mapped through it, so the
  raster's polarity holds whatever the file said: the coverage of a sample is
  the straight line through its pair's two ends, rounded to nearest, at the
  raster's full scale. That is exact for the default and for its reverse
  (2^BitsPerSample - 1, 0: more ink at smaller values, which section 16
  discourages and allows), which come back as v and full scale - v. A
  narrower range loses nothing the file distinguishes: it holds no more codes
  than the raster has, so no two samples inside it become one. A sample
  outside it - the headroom and footroom some prepress systems keep, which
  section 16 says it leaves to the application - comes back as no ink past
  the 0% end and as a solid past the 100% end, the only coverage a raster
  from none to solid has for it. That clamp is the one thing a non-default
  range does that a reader cannot undo, and it is why the map, rather than a
  refusal, is the reading: the values it merges have no coverage in the
  format, and a refusal would make every file that keeps that headroom
  unreadable for the sake of codes the specification does not define. It is
  not silent: a page with any sample past either end is a decode recovery,
  reported once for the page and refused under strict (below). A sample on
  an end is mapped, not clamped, and is not reported.
- **Recovered from**, each with a load warning naming the tag at its entry's
  offset (or at the directory's, for a tag the file omitted), and refused by a
  strict load: an InkSet other than 1 or 2 (the inks are read as not CMYK),
  InkSet 1 - said or implied - on a page without four inks (the same), a
  NumberOfInks that is not SamplesPerPixel (ignored), an InkNames that does
  not name every ink (dropped), and a DotRange whose count is not 2 or 2 x
  SamplesPerPixel, a value past the bit depth, a pair with one value for both
  dots, or a type other than an integer one (ignored; the default range).
- **Refused, by name:** ExtraSamples beside the inks (no raster here carries
  inks and an alpha together; the page used to be read as CMYK with the alpha
  as black ink), more than 255 inks, a depth other than 8 or 16, and a
  JPEG-compressed page of other than four inks.

The tags mean nothing on a page that is not separated and are ignored there.
The writer writes both rasters back as separated pages; see Save.

**Alpha.** ExtraSamples 1 (associated) is divided back out, because this
library's RGBA8 is unassociated; ExtraSamples 2 (unassociated) passes through.
The same two rules apply after a Lab page has been converted to RGB. A decoded
raster is therefore always straight (`GIMG_ALPHA_STRAIGHT`), whichever the
file said, and the division rounds to nearest, so colour at an alpha below
full can differ by a level from what a premultiplying writer started with.
A colour brighter than its own alpha allows saturates, and at alpha zero the
stored colour is kept.

**A page that fails at decode.** Loading checks the directory, not the
strips' contents, so a page whose compressed strips are corrupt loads and
fails later, on its own: `gimg_item_decode` for that item returns
`GIMG_ERR_CORRUPT` (a strip that yields no bytes at all) and every other
item decodes as before, in any order and after the failure.

**A decompressor that runs out of memory fails the page with
`GIMG_ERR_OOM`.** The LZW, Deflate and PackBits decoders (Ghoti.io Compress)
take their working memory from the document's allocator and count against
the decode's `max_memory`, as the strip's own buffer does; so do the stream,
the tables and the nested load of a JPEG strip. A refusal anywhere in a
block is `GIMG_ERR_OOM` (`GIMG_ERR_LIMIT` when the cap refused it), however
much of the block was written first: it says nothing about the file. Until
2026-11-29 the decompressors used the compress library's default allocator,
and a refusal there came out as `GIMG_ERR_CORRUPT` when nothing had been
written and, after a partial write, as a short block - zero rows and the
warning below - with `GIMG_OK`.

**What a page decode recovers from, and how it says so.** A strip that
yields some bytes and then stops is not a failure: the rows that arrived are
kept and the rest are zero. A CCITT or ThunderScan block expands to its full
size before it is converted, so its missing rows are zero samples (white on a
WhiteIsZero page); any other block's missing rows stay as the raster was
created (0 for gray whatever PhotometricInterpretation says, opaque black for
RGB and YCbCr, transparent for a palette). Each such recovery appends one
`GIMG_DIAG_WARNING` to `GIMG_Decode_Options.diagnostics`, with codec `tiff`,
`item_index` the page, `part_index` the strip or tile (numbered as
StripOffsets or TileOffsets lists them), `offset` where that block starts in
the file and `chunk_or_tag_id` 273 (StripOffsets) or 324 (TileOffsets); under
`GIMG_Decode_Options.strict` it is instead a `GIMG_DIAG_ERROR` and the page
is refused with `GIMG_ERR_CORRUPT`, each being damage, but for a separated
sample past its DotRange, which section 16 leaves "application-dependent" in
a valid file and is refused with `GIMG_ERR_UNSUPPORTED`
(`GIMG_DIAG_CAUSE_UNREPRESENTABLE`; see [API options, "What a decode or a load recovers from"](../api-options.md)).
The recoveries are:

- a stored, LZW, Deflate or PackBits block, a CCITT block, a ThunderScan block
  or an SGILog block that holds fewer rows than its geometry gives it;
- a YCbCr block that holds fewer unit rows;
- a block with no stored bytes (offset 0, count 0: the GIS "sparse"
  convention, which is not in TIFF 6.0), decoded as zero;
- a JPEG strip or tile whose frame is smaller than its block;
- a compression-6 page whose JPEGInterchangeFormat (513) does not name a
  datastream inside the file, so the strips are read instead (one warning for
  the page, `part_index` GIMG_DIAG_NO_INDEX, at that tag's offset);
- a separated page with a sample outside its ink's DotRange (336), read as no
  ink past the 0% dot and as full ink past the 100% dot (one warning for the
  page, `part_index` GIMG_DIAG_NO_INDEX, at the DotRange entry's offset, tag
  336). The check reads the finished raster, so the zero samples of a short
  block's missing rows count when zero is outside the range.

A method that complains only after writing every byte the block needs (an LZW
strip with no EOI code, bytes after the last row) has lost nothing the
picture uses and is not reported. The JPEG inside a compression 6 or 7 strip
is decoded with the caller's strict setting, diagnostics, chroma upsampling and
`jpeg_zero_fill_truncated_scans`, and what that JPEG's load and decode
recover from is reported as theirs (codec `jpeg`, the JPEG's own
`part_index`) but about this page, with the offset restated in the TIFF: the
strip's offset plus the offset inside it, or, for a compression-6 strip whose
datastream is assembled from tags, the strip's offset alone. What
compression 6 always needs - an EOI appended, a scan header's 0/0 spectral
selection read as 0/63, a short table array repeating its last table - is how
that compression is read, not damage, and is not reported.

**CIE L\*a\*b\*.** PhotometricInterpretation 8 (TIFF 6.0 section 23) and 9
(ICCLab, from Adobe's TIFF technical note) both come back as RGBA8.
Photometric 8 stores a\* and b\* signed; photometric 9 stores them with 128
added at eight bits and 32768 added at sixteen, and its sixteen-bit L\*
reaches 100 at 65280. The conversion is the one libtiff's RGBA reader
performs, including its reference white: tag 318 when the file states one,
otherwise CIE D50. That white is the reference of the conversion. It is not
attached to the raster as an RGB gamut, and neither are the file's primaries.
An ICC profile the file carries is still copied. JPEG-compressed Lab,
photometric 10, a depth other than 8 or 16, and a sample count other than 3
or 4 (the fourth being alpha) are refused by name.

**SGI LogLuv.** PhotometricInterpretation 32844 (LogL) and 32845 (LogLuv),
in compression 34676 (SGILog) and, for LogLuv only, 34677 (SGILog24) - Greg
Larson's encodings of absolute luminance. They come back as **float**:
LogL as `GIMG_PIXEL_GRAYF32` holding Y, LogLuv as `GIMG_PIXEL_RGBAF32`
holding CIE XYZ taken to linear RGB in sRGB's primaries (an exact change of
coordinates; out-of-gamut colours stay negative), alpha 1. Nothing is clamped
or tone mapped: LogLuv32 spans 38 decades, a fifth of libtiffpic's
`off_luv32.tif` is brighter than Y = 1, and an integer raster would make the
exposure a decoder's decision. The colour info says linear, scene-referred,
absolute, with `white_luminance` set from StoNits (37439) - cd/m^2 for a
sample of 1 - when the file states it and 0 when it does not. An ICC profile
the file carries is not attached, because the samples are XYZ and need none.

Storage is in this codec (`tiff_logluv.c`); what a code means is in
libs/color (`gcol_logl16_to_y`, `gcol_logluv32_to_xyz`,
`gcol_logluv24_to_xyz`), where it is held to libtiff. SGILog codes each row
byte plane by byte plane, most significant first, each plane a run-length
stream; SGILog24 packs three bytes a pixel, most significant first. Neither
follows the file's byte order. BitsPerSample and SampleFormat are not read
on these pages, because they describe the buffer the writing program gave
libtiff (32-bit float, 16-bit signed) and not what is stored. Refused by
name: SGILog on any other photometric, LogL or LogLuv outside SGILog, LogL in
SGILog24, the wrong sample count, PlanarConfiguration 2. A Predictor on
these pages is ignored with a load warning, as under every compression but
LZW and Deflate.

Every float raster operation and encoder rule applies: the raster moves
through flips, rotations and crops untouched, and every encoder refuses it
(see `api-options.md`, "Raster formats (float)").

**Resolution.** XResolution and YResolution reach `GIMG_Meta_Common` as DPI,
rounded to the nearest whole dot, when ResolutionUnit is 2 (inches) or 3
(centimetres, at 2.54 to the inch). Centimetres used to be dropped and inches
truncated. A page's resolution is its own: a later page that states another
has it in its own metadata.

**Pixel aspect ratio.** With ResolutionUnit 1, "no absolute unit" (section 8),
the two are pixels per some unit across (the ImageWidth direction) and down,
so a pixel is 1/XResolution wide and 1/YResolution tall and its width over
its height is YResolution / XResolution. That reaches
`gimg_item_pixel_aspect_ratio()` in lowest terms: XResolution 1 and YResolution
2 is 2/1, a pixel twice as wide as it is tall. Equal resolutions (the 1/1 the
writer uses for "nothing to say") are square and are not reported; a ratio
whose lowest terms do not fit 32 bits is ignored with a warning. **The ratio
is each page's**, as section 8 puts it in each directory: the first page's is
the document's (`gimg_doc_pixel_aspect_ratio()`), a later page whose ratio is
the same shares it, and a page whose ratio is another - square beside a first
page that is not, and a page whose resolution is in inches or centimetres,
which states none, included - is given a ratio of its own
(`gimg_item_has_own_pixel_aspect_ratio()`). Until 2026-11-30 the document
kept one ratio, and such a page was read with a warning and refused by a
strict load.

## Save

**Every item is written.** TIFF is the only format this library writes
that holds several pictures as pictures rather than as frames of an animation
or as a thumbnail, so a document of several items goes out whole - none of
the "item 0 and a documented silence" that BMP and JPEG need.

**A level stays a level, as a SubIFD of its page.** An item whose role is
`GIMG_ITEM_LEVEL` (other than the first item) is written as a directory named
by its page's `SubIFDs` entry (330, Technical Note 1), with `NewSubfileType`
bit 0 set, and is left out of the main chain; every other item is a page in
the chain. The page is the level's subject when that is a page, the page a
subject level belongs to when the subject is itself a level, and otherwise the
nearest page before the level. A page's `SubIFDs` lists its levels in item
order, as type IFD (13) in classic TIFF and IFD8 (18) in BigTIFF, and each
level's own next-directory offset is zero. A reload gives every page followed
by its levels, each a level of that page: page count, level count, level order
and pixels survive in either container, byte order and compression. A
document whose levels did not already follow their pages comes back in that
order instead, because that is the order the reader produces.

The writer used to put levels in the main chain, the older of the two
spellings the reader accepts. It no longer writes that form for any document:
a reader that knows nothing of pyramids counts every directory in the chain
as a page, so a pyramid written that way looked like a document of more pages
than it had, while a SubIFD is invisible to such a reader and the page count
is right. The reader still accepts both.

Written: grayscale at 8 and 16 bits, RGB and RGBA at 8 and 16, and CMYK at 8
and 16, always interleaved (PlanarConfiguration 1) and always in strips of
about eight kilobytes.

**CMYK is written in TIFF's polarity, whatever the raster's.** A separated
page's samples are coverage, 0 for no ink and full scale for a solid, which is
DotRange's default (section 16); the writer writes no DotRange, so that is what
every page it writes means. A raster that states `GCOL_CMYK_POLARITY_INK` - 0
is full ink, the Adobe convention every JPEG CMYK load states - is
complemented on the way out, so a JPEG's CMYK saved as a TIFF and read back is
the same picture (the reload states `GCOL_CMYK_POLARITY_REFLECTION` over the
complemented samples). It used to be written as it stood, which every TIFF
reader, this one included, read as a photographic negative. A raster that
states `GCOL_CMYK_POLARITY_REFLECTION` is written as it stands. A raster that
states **no** polarity means what it means to every writer: 0 is no ink by
default (TIFF's own convention, and how Pillow and ImageMagick hold CMYK), so
it is written as it stands, and the JPEG writer complements it into Adobe's;
`GIMG_Save_Options.cmyk_unstated` = `GIMG_CMYK_UNSTATED_FULL_INK` reads it as
0 for full ink, and this writer then complements it. Either way one raster is
one picture as TIFF and as JPEG (see [API options, "Color info"](../api-options.md)). Until
2026-11-30 each writer took an unstated raster to be its own file's
convention, and the JPEG writer wrote the negative of this one's picture.
Refusing it would make every CMYK raster built without colour info
unwritable, while gaining nothing for a raster that came from a file: both
readers here state the polarity on every CMYK raster they produce.

**A page of inks that are not CMYK is written as one.** A
`GIMG_CHANNEL_UNKNOWN` raster whose colour info states a `cmyk_polarity` -
what the reader decodes an InkSet 2 page to - is written as a separated page
of one sample per channel, 1 to 255 of them at 8 or 16 bits, with InkSet 2 and
NumberOfInks, and with InkNames when the page's raw metadata (`"tiff"`, 333:
its item's own, or the document's when it shares it) holds names that name
each of its inks; names that do not, or names beside a CMYK page (InkSet 1
names its own inks and section 16 says InkNames should not be given for it)
or a page that is not separated, are left out and reported as format-specific
metadata the save did not carry. The polarity is
handled as for CMYK: an `INK` raster is complemented. A CMYK page is written
with neither InkSet nor NumberOfInks, whose defaults (1, and SamplesPerPixel)
are what it is. Reloading an InkSet 2 page gives the same UNKNOWN raster,
samples, polarity and names.

**DotRange is never written.** The raster holds coverage on the default
range, 0 to 2^BitsPerSample - 1, whatever range its page was read from: the
reader maps DotRange into the samples, and the writer complements a raster
stated the other way round. So the default is what every written page means,
and absent is how section 16 states it. A page read with a narrower range
comes back with the same coverage and the default range; the samples its
range clamped (headroom past either end) were clamped, and reported, when
the page was decoded, not here.
Writing a reversed range in place of complemented samples was considered and
not done: it says the same thing to a reader that honours DotRange, and a
negative to one that does not, libtiff's RGBA interface among them.

**A raster of channels with no stated meaning is refused**:
`GIMG_ERR_UNSUPPORTED`, nothing written, and one error in
`GIMG_Save_Report.diagnostics` saying why. That is a `GIMG_CHANNEL_UNKNOWN`
raster with no `cmyk_polarity`, such as a JPEG frame of two or of five
components decodes to: a separated page would claim inks for channels that
claim nothing, and TIFF has no other photometric interpretation for them.
Stating the polarity is how a caller says the channels are inks. The CMYK
rule is different because a CMYK raster already says its channels are inks;
only the direction is unstated there. Planar, signed and floating-point
rasters are refused as well, since the strips are packed from interleaved
unsigned rows (a signed raster of 8 or 16 bits used to be written as though
it were unsigned). `ExtraSamples` says *unassociated* for an RGBA raster,
because that is what this library's RGBA means and because libtiff's guess
for a fourth sample it was not told about is "unspecified" rather than alpha.
A premultiplied raster never reaches the writer as one: `gimg_doc_save`
writes a document through straight copies of any premultiplied raster (the
caller's document is not touched), so the colour is divided out before it is
stored and the tag matches the samples. Reloading gives that straight colour,
within a level of the original at alpha below full; nothing here stores
associated alpha.
XResolution, YResolution and ResolutionUnit are on every page, because
baseline TIFF requires all three. A page with a resolution to state (the
document carries DPI and the policy keeps it) says that DPI with
ResolutionUnit 2, inches. A page without one whose item's pixel aspect ratio
(its own, or else the document's) is other than square, under a policy that keeps everything
(`GIMG_META_PRESERVE_ALL`, `GIMG_META_STRIP_GPS`, `GIMG_META_NORMALIZE_EXIF`),
states the ratio with ResolutionUnit 1, "no absolute unit": a pixel is
YResolution / XResolution as wide as it is tall, so a ratio of 2:1 is written
as 1 and 2. Any other page says 1/1 with ResolutionUnit 1, which states square
pixels and no size. A ratio beside a DPI on the same page is left out, because the two share
the fields, and a save with `GIMG_Save_Report.diagnostics` set reports it. The
reader turns neither form back into a resolution, and reads the ratio back
(see "Pixel aspect ratio" above).

Five options, all in [API options](../api-options.md): `tiff_compression`
(none, PackBits, LZW or Deflate), `tiff_predictor` (horizontal differencing),
`tiff_big_endian`, `tiff_rows_per_strip`, and `tiff_bigtiff`. The default is
an uncompressed little-endian classic TIFF, which is the format's own
default.

`tiff_bigtiff` chooses the container. Left at zero, a save writes version 43
only when an offset does not fit in 32 bits, and version 42 otherwise. That
is measured after the strips are, because a value of five to eight bytes is
inline in BigTIFF and out in the pool in classic TIFF, and the two layouts
do not share offsets. A small image saved this way comes back as version 42
with 12-byte entries. Forcing BigTIFF writes version 43 of that same
picture. Forcing classic when an offset does not fit returns
`GIMG_ERR_LIMIT` and writes nothing, with an error in the save report saying
so. So does every option value the writer refuses: a `tiff_compression`
above 3, a `tiff_predictor` above 2, Predictor 2 with none or PackBits, and a
`tiff_bigtiff` above 2 (see [API options, "Why a save was refused"](../api-options.md)).

The file is laid out in one pass over a plan rather than written and patched.
Everything in a TIFF is found by absolute offset, so a writer either computes
its offsets before it writes a byte or seeks back to fix them up - and seeking
back is not available, because an output stream here is append-only.

**A compressor's memory is the save's.** The PackBits, LZW and Deflate
encoders (Ghoti.io Compress) take their working memory - the encoder itself,
LZW's code table, Deflate's window, hash chains and symbol buffers, about 840
KiB - from the codec's allocator, and it counts against the save's
`max_memory`, as the strips' own buffers do. An encoder is made for each strip
and released before the next is compressed. A refusal there is
`GIMG_ERR_OOM` (`GIMG_ERR_LIMIT` when the cap refused it). The compress
library's encoders can settle for a weaker coding when a working buffer is
refused, and still succeed; the writer returns `GIMG_ERR_OOM` instead, so a
save that succeeds writes the bytes it writes when nothing fails. Until
2026-11-29 the encoders used the compress library's default allocator: their
memory was counted nowhere, and a refusal while the LZW options were set was
`GIMG_ERR_INTERNAL`.

## Compliance checklist

| Area | Supported | Rejected / limitation |
|---|---|---|
| Byte order | "II" and "MM" | - |
| Version | 42, and 43 (BigTIFF) when the header's offset size is 8 | An offset size other than 8 &rarr; `GIMG_ERR_UNSUPPORTED`, named |
| IFD chain | Any number up to 4096, in any file order | A chain that names a directory already read ends there (see above); `max_frame_count` caps it lower, as `GIMG_ERR_LIMIT` |
| Compression (read) | 1 (none), 2 (CCITT modified Huffman), 3 (Group 3, one- and two-dimensional), 4 (Group 4), 5 (LZW, including the pre-1993 bit-reversed spelling), 6 (old-style JPEG, both shapes), 7 (JPEG), 8 and 32946 (Deflate), 32773 (PackBits), 32809 (ThunderScan), 34676 (SGILog) and 34677 (SGILog24) on LogLuv pages | Anything else &rarr; `GIMG_ERR_UNSUPPORTED`, named; SGILog on any photometric but LogL or LogLuv &rarr; `GIMG_ERR_CORRUPT` |
| JPEG-in-TIFF | Compression 7 with JPEGTables (347), decoded by this library's own JPEG codec through T.81 B.4's abbreviated format - which is what the tag pair *is*. Compression 6 too: the 1992 tags, whose tables are bare arrays at file offsets and whose strips hold entropy data with no frame header, so the frame is assembled from the TIFF tags | 8-bit only, PlanarConfiguration 1 only, JPEGProc other than baseline, and a Lab photometric &rarr; `GIMG_ERR_UNSUPPORTED`, named. The Lab refusal is because the JPEG decoder has already converted the strip |
| ThunderScan | Compression 32809, four-bit greyscale | Any other depth or sample count &rarr; `GIMG_ERR_CORRUPT`, named |
| FillOrder | 1 and 2, read by the CCITT decoder | Ignored for every other compression, which is defined on whole bytes; libtiff does the same |
| T4Options / T6Options | Two-dimensional coding, end-of-line codes present or absent, fill bits | Uncompressed mode (bit 1 of either) &rarr; `GIMG_ERR_UNSUPPORTED`, named |
| Compression (write) | none, PackBits, LZW, Deflate; Predictor 2 with LZW and Deflate | Predictor 2 with none or PackBits &rarr; `GIMG_ERR_UNSUPPORTED`, with an error in the save report: readers undo it under LZW and Deflate only (see the table of differences from libtiff). A `tiff_compression` above 3 or a `tiff_predictor` above 2 &rarr; `GIMG_ERR_INVALID` for every format, with its own error (see [API options, "Every option value is one its field defines"](../api-options.md)) |
| Predictor | Under LZW (5) and Deflate (8, 32946): 1, and 2 (horizontal differencing) at every depth the decoder reads: section 14 defines it for any depth, its worked case being four-bit samples, and the sum wraps at the sample width; under YCbCr at 1x1, where a data unit is one pixel. Under every other compression any value is ignored and the samples are read as stored, as libtiff reads them: 2 and 3 with nothing reported, any value no specification defines with a load warning (tag 317, at its entry); so is an entry that cannot be read (an unknown type, values outside the file, a value past 16 bits), with a warning that says so | Under LZW and Deflate: 3 (Technical Note 3's floating-point predictor) on floating-point samples &rarr; `GIMG_ERR_UNSUPPORTED`, a valid file this codec does not undo; 3 on any other samples, which contradicts the SampleFormat, and any value no specification defines (0, 4 and above) &rarr; `GIMG_ERR_CORRUPT`, damage, named (both were `GIMG_ERR_UNSUPPORTED` until 2026-11-30; libtiff 4.7.0 refuses all of them, measured as a black box); 2 under subsampled YCbCr &rarr; `GIMG_ERR_UNSUPPORTED`, named, because section 14 differences rows of pixels and section 21's data units are not that (see the table of differences from libtiff). Under LZW and Deflate, an entry that cannot be read &rarr; `GIMG_ERR_CORRUPT`, as for any damaged tag that decides how the samples are read. It is judged after the whole directory has been read, since the Compression may come after it, so a refusal the directory makes on its own - another damaged tag that decides how the samples are read, a value past a limit - is the one reported, wherever its entry is, and the warnings of the entries read on the way come first. Under any other compression, a strict load refuses a Predictor no specification defines (not 1, 2 or 3), and one that cannot be read |
| Photometric | 0, 1, 2, 3, 5 (separated: CMYK8/16 for InkSet 1, a `GIMG_CHANNEL_UNKNOWN` raster of one channel per ink for InkSet 2), 6 (YCbCr, any subsampling up to 4x4; one taller than wide, or with a 3, which section 21 does not allow, with a load warning and refused by a strict load; a 0 or a value past 4 &rarr; `GIMG_ERR_CORRUPT`), 8 (CIELab) and 9 (ICCLab), both as RGBA8; 32844 (LogL) as GRAYF32 and 32845 (LogLuv) as RGBAF32 | 4 (mask), 10 (ITU Lab) and the rest &rarr; `GIMG_ERR_UNSUPPORTED`, named |
| BitsPerSample | Any depth from 1 to 32. A depth that divides eight exactly - 1, 2, 4, 8 - comes back in an 8-bit raster, where the full-range map is exact; every other depth comes back in a 16-bit one, for the same reason. Lab is the exception: both 8- and 16-bit Lab come back as RGBA8 | Above 32 &rarr; `GIMG_ERR_UNSUPPORTED`; samples that differ from each other are refused as that, separately; a palette above 16 bits, a separated image at a depth other than 8 or 16, and Lab at a depth other than 8 or 16, are each refused by name |
| SamplesPerPixel | 1 for grayscale and palette, 3 or 4 for RGB and for Lab, 1 to 255 for separated (four for CMYK) | Anything else &rarr; `GIMG_ERR_UNSUPPORTED`; ExtraSamples beside a separated page's inks &rarr; `GIMG_ERR_UNSUPPORTED`, named |
| Separated (section 16) | InkSet 1 and 2, InkNames into each page's raw metadata (tag 333), NumberOfInks, DotRange (one pair or one per ink, either order) mapped into the raster's 0-is-no-ink coverage | An undefined InkSet, CMYK without four inks, a disagreeing NumberOfInks or InkNames, a malformed DotRange: recovered with a warning, refused under strict |
| Separated (write) | CMYK (InkSet 1 by default) and pages of 1 to 255 other inks (InkSet 2, NumberOfInks, InkNames from each page's raw metadata), 8 and 16 bits, in TIFF's polarity whatever the raster states; no DotRange (the default range is what the samples mean) | A `GIMG_CHANNEL_UNKNOWN` raster stating no `cmyk_polarity` &rarr; `GIMG_ERR_UNSUPPORTED`, with an error in the save report |
| Counts and offsets | 64-bit BigTIFF counts and offsets, compared with the file at 64 bits before narrowing; up to 65,536 entries in a BigTIFF directory | More entries than tag numbers &rarr; `GIMG_ERR_CORRUPT`; a block a 32-bit host cannot address &rarr; `GIMG_ERR_LIMIT`, named |
| PlanarConfiguration | 1 and 2 | Any other value &rarr; `GIMG_ERR_CORRUPT`; the writer always writes 1 |
| SampleFormat | 1 (unsigned integer), and 4 ("undefined"), which section 19 says a reader would typically treat as unsigned; not read on a LogLuv page | 2 (signed), 3 (float) &rarr; `GIMG_ERR_UNSUPPORTED` |
| Color tags | ICCProfile (34675) carried unchanged, unless it is not a usable profile (left out at load with a warning); WhitePoint (318) and PrimaryChromaticities (319) read into the raster's gamut when usable, except on a Lab page, where tag 318 is the reference white of the conversion and neither tag is attached as an RGB gamut; TransferFunction (301) read as linear, sRGB, PQ, HLG or a power curve when every entry is within one of that curve's table. Written from a description with no profile: a built profile on an RGB page, or 318, 319 and 301 (see *Color on save*) | Any other TransferFunction table is a sampled LUT with no home in `GCOL_Transfer` and is not read, with a load warning (since 2026-11-30); a page with WhitePoint or PrimaryChromaticities and no TransferFunction reads as section 20's default, a gamma of 2.2 (since 2026-11-30); a RATIONAL with a zero denominator is treated as unstated; a Lab WhitePoint whose y is zero &rarr; `GIMG_ERR_CORRUPT` |
| Geometry | Strips and tiles, tiles of any size (one that is not a multiple of 16, which section 15 requires, with a load warning) | A block list whose length disagrees with the geometry &rarr; `GIMG_ERR_CORRUPT`; a block outside the file &rarr; `GIMG_ERR_CORRUPT`; under a strict load, a tile size that is not a multiple of 16 &rarr; `GIMG_ERR_CORRUPT` |
| Source | A stream that knows its length | A non-seekable stream &rarr; `GIMG_ERR_UNSUPPORTED`, named |
| Limits | `max_decoded_pixels`, `max_frame_count` | `max_chunk_size` has no analogue; a TIFF has no chunk structure |

## Where this codec differs from libtiff

Measured against libtiff 4.7.0 in the pinned oracle image on 2026-09-26.
**Twelve of the fifteen fixtures are read by both, and on all twelve every
sample agrees.** The three differences below are the whole of the rest.

| Case | This codec | libtiff | Settled how |
|---|---|---|---|
| A ColorMap storing 8-bit values in a 16-bit field | Read as 8-bit when *every* entry is under 256 | The same guess | **Changed to match.** This page previously said the opposite, and said so as a warning rather than a measurement. Measured: given a map of 0..255 libtiff answers 255 where this codec answered 1 - not subtly wrong but nearly black. The guess is safe in the one direction that matters: a map that is genuinely 16-bit *and* has every entry under 256 describes an image whose brightest colour is 0.39% of full scale, so misreading it costs a picture that was already black |
| Alpha in the decoded raster | Unassociated, following PNG | **Associated.** Its own header names the table that does it: `UaToAa`, "Unassociated alpha to associated alpha conversion LUT" | Neither is wrong; they are different units. The comparison puts ours into libtiff's space by premultiplying, which is applied to every pixel of every file and is a change of units rather than a tolerance |
| The Orientation tag (274) | Applied at decode, as `gimg_item_decode` applies a JPEG's or a PNG's Exif orientation for every codec here. The written file therefore declares none: the pixels *are* the display image, and re-declaring it would have the next reader rotate them twice | Its RGBA reader **flips rather than transposes** for orientations 5 to 8. Measured on `tiff_4x4_metadata.tif`, whose first pixel comes back as the source's top-right where a 90° rotation puts its bottom-left | The comparison sweep counts such files instead of comparing them: two transforms, one of them wrong, is not two decoders. The orientation is checked against the specification in `test_tiff_decode.cpp` |
| YCbCr's green channel | The multipliers are computed from the file's `YCbCrCoefficients` at 16 fractional bits, which is what section 21's formula reduces to | The same | Agrees exactly. Worth recording because the first attempt did not: evaluating the formula in double precision and rounding at the end disagreed by one on 2 samples of 1,228,800 in `dscf0013.tif` and 94 of 325,000 in `ycbcr-cat.tif`, **every one of them green**, because green is the only channel whose multipliers are not exact in five decimal places. This library has met the same difference from the other side - its JPEG decoder uses libjpeg's five-place constants, and `tools/oracle/containers/IMAGES` records IJG v10 disagreeing with libjpeg-turbo for exactly that reason |
| A CCITT block whose bits decode to nothing | Refused, `GIMG_ERR_CORRUPT` | Read; it reports the error and hands back the rows it managed, which for a block that failed on its first row is a blank page | Deliberately not matched. A fax that produced no rows at all has not been decoded, and a blank page is the one wrong answer a caller cannot tell from a right one. A block that fails *part way* is treated as libtiff treats it: the rows that arrived are kept |
| Old-style JPEG in YCbCr | The JPEG's own colour conversion, as JFIF defines it, because the payload is a JPEG datastream written by a JPEG encoder | **Section 21's conversion, with ReferenceBlackWhite** - but only for compression 6. Measured with a minimal pair: rewriting that tag from the full-range default to CCIR 601's studio range changes libtiff's answer for a compression-6 file and does not change it at all for a compression-7 one | Deliberately not matched, and the asymmetry is libtiff's: it routes old-style JPEG through its generic YCbCr path and new-style through libjpeg. This codec agrees with libtiff exactly on every compression-7 file, YCbCr included. What stands in place of a comparison for the two old-style YCbCr files is three grayscale fixtures - the same JPEG cut three ways - where there is no colour model to disagree about and libtiff agrees with all three |
| A block that ends before its geometry does | The rows that arrived are kept and the rest stay as the raster was created | **The previous strip's rows.** libtiff decodes into a reused buffer and leaves what a short strip did not reach. Measured on `text.tif`, whose last strip declares 39 rows and encodes 36: libtiff's rows 357 and 358 come back byte-identical to its own rows 293 and 294 | Deliberately not matched. The sweep states the condition rather than the file name - every differing row is, on libtiff's side, an exact copy of an earlier row of its own output - so it stops applying if libtiff stops doing it |
| A sample to sixteen bits | `v * 65535 / max`, **rounded**, below sixteen bits and above: the code nearest the fraction v / max the sample states. Above sixteen bits `GIMG_Load_Options.tiff_narrowing` = `GIMG_TIFF_NARROW_TRUNCATE` takes the code at or below it instead | Rounded below sixteen bits and **truncated** above, and this is ImageMagick rather than libtiff - libtiff's RGBA reader refuses those depths. Measured over all 3,139 samples of one picture at each depth: rounding agrees on 3,139 at 10, 12 and 14 bits where truncating agrees on 1,587; truncating agrees on 3,139 at 24 and 32 where rounding agrees on 535 | **Both, by an option.** The default is the specification's fraction to the nearest code; `GIMG_TIFF_NARROW_TRUNCATE` is ImageMagick's reading, and agrees with it on every sample. Until 2026-11-30 truncation was the only reading |
| YCbCr with a ReferenceBlackWhite other than full range | Section 20's expansion in real numbers, carried into section 21's formula: within one of the formula evaluated in double precision, on at most 1% of samples (`test_tiff_photometric_spec.cpp`; 5 of 36,864) | **Off by up to three**, and by one on 7% to 39% of samples by set, over the same test's 24 files (CCIR 601.1's levels: 29%; fractional levels, a wide and a narrow range). With the full-range default it agrees exactly on that test's 48 files but those at 4x4 with an odd number of data units across (see the next row) | **Not matched.** Section 20 states the expansion, and libtiff's answer is further from it than the 16-bit multipliers allow |
| YCbCr at 4x4 with an odd number of data units across | Every stored data unit read | **The last data unit of each strip is lost** and comes back black (all three channels 0): measured against 4.7.0 on 2026-11-30 at 1, 3, 5 and 7 units across, at sizes section 21 allows and at sizes it does not, one strip and a strip per unit row, and only at 4x4 (2x1, 2x2, 4x1 and 4x2 at 1, 3, 5 and 7 units across all agree, and 4x4 at 2, 4 and 6). Until 2026-11-30 this table put it down to sizes section 21 does not allow, from the two such sizes in the fixture that showed it | **Not matched.** It discards stored samples of a file the section allows, so it is not a reading of the file; a size outside section 21 is read as libtiff reads it everywhere else (see "YCbCr" above) |
| A YCbCr subsampling of 3 (3x1, 3x2, 3x3, 4x3, 1x3, 2x3), which section 21 does not define | Read with section 21's data units (h*v luma samples in rows of h, then Cb and Cr), with a load warning at tag 530, as damage; a strict load refuses it | **Refused** when the file is opened ("Invalid YCbCr subsampling"), as is every value but 1, 2 and 4 (measured against 4.7.0 on 2026-11-30, 3x1 to 8x8, luma and chroma pictures) | **Not matched**, and no option: a refusal is no other reading of the file, and the data units section 21 lays out are what such a file's writer stored |
| Horizontal differencing (Predictor 2) on subsampled YCbCr | Refused, `GIMG_ERR_UNSUPPORTED`, named. Section 14 differences each sample against the one SamplesPerPixel before it in a row of pixels; subsampled YCbCr is stored as section 21's data units (h*v luma samples, then one Cb and one Cr, a unit row spanning v image rows), which are not pixels, and neither section says what a sample in a unit is differenced against. At 1x1 a unit is one pixel and the predictor is undone as section 14 states | Measured against 4.7.0 on 2026-11-29, by which differencing its RGBA reader decodes back to the Predictor 1 picture, over Compression 8 at every subsampling, 16x8 and 12x8, one strip and one unit row per strip: it differences runs of (unit row / v) bytes at a stride of three, ignoring where data units begin and end (at 2x2 a unit row's two halves are differenced apart, each cutting through units), and where that run is not a multiple of three bytes (2x1 and 4x2 at 16x8, 4x4 at 12x8) it undoes no predictor at all. At 1x1 every reading agrees and so does libtiff | **Not matched.** libtiff's reading follows from its scanline arithmetic rather than from either section, and it changes with the image width; matching it would be matching an accident, so the file is refused rather than given a picture nothing defines |
| A Predictor under a compression other than LZW and Deflate | Ignored: the samples are read as stored. At 2 and 3 nothing is reported and a strict load reads the file, since the field has no effect there and the file is valid (until 2026-11-30 a load warning named tag 317 and a strict load refused it); at a value no specification defines a load warning names tag 317 at its entry, and a strict load refuses the file. The writer writes Predictor 2 with LZW and Deflate only | Ignored, at Predictor 2 and 3 alike. Measured against 4.7.0 on 2026-11-29 by giving files of every compression this codec reads a Predictor of 2 and of 3 and comparing its RGBA with the same file's at 1: identical under none, CCITT modified Huffman, Group 3, Group 4, old-style JPEG, JPEG, PackBits, ThunderScan, SGILog and SGILog24; changed under LZW and Deflate, where it refuses Predictor 3 on integer samples. A gray strip differenced and tagged 2 reads back as its differences under none and PackBits, and as the picture under Deflate | **Matched**. TIFF 6.0 section 14 says "Currently this field is used only with LZW" and names no other compression, so libtiff's set is the one files are written for. Before 2026-11-29 this codec undid it under PackBits, CCITT and ThunderScan too, and ignored it silently under none and JPEG, and its writer wrote Predictor 2 with PackBits - files libtiff read as their differences |
| A Predictor entry that cannot be read (a type no TIFF version defines, values outside the file, a LONG past 16 bits) | Under a compression other than LZW and Deflate, ignored with a load warning of its own at the entry, as any Predictor there is, and refused by a strict load. Under LZW and Deflate, and under a compression this codec does not read, the directory is refused, `GIMG_ERR_CORRUPT`, as for any damaged tag that decides how the samples are read | Ignored under every compression. Measured against 4.7.0 on 2026-11-29 with the entry damaged each of those three ways over differenced gray strips under none, PackBits and Deflate and the LZW predictor fixture: every copy reads, and its RGBA is the same file's at Predictor 1 - under Deflate and LZW the differences, not the picture | **Matched** where no Predictor applies. **Not matched** under LZW and Deflate: there the value decides how the samples are read, and libtiff's answer is the strips read as their differences, a picture the file's writer may never have meant; a damaged Compression or BitsPerSample is refused for the same reason |
| Twenty-four-bit samples | Three bytes in the file's byte order: least significant first in an "II" file | The same, and ImageMagick reads them so: the depth series' 24-bit files are "II", written by GraphicsMagick, and agree on every sample read this way. TIFF 6.0's Compression field says otherwise - SHORTs at 16 bits, LONGs at 32, BYTEs "otherwise", which would put a 24-bit sample's most significant byte first in either kind of file | **Practice, not the text.** The two readings agree in an "MM" file; in an "II" file every writer and reader measured stores the bytes the other way from the text, and following the text would misread all of them |
| A file with no PhotometricInterpretation | Refused, `GIMG_ERR_CORRUPT`, named | Read; it supplies a default | Deliberately not matched. Section 8 gives that field no default, so a file without one has not said what its samples mean, and guessing is a worse answer than saying so |
| CIE L\*a\*b\* | Photometric 8, interleaved, at 8 and 16 bits and in both byte orders, with tag 318 omitted or set, agrees sample for sample. Photometric 9, planar Lab, and Lab with an alpha sample decode to that same raster | libtiff's RGBA reader opens photometric 8 only, three samples, contiguous, at 8 or 16 bits. Measured against 4.7.0 on 2026-10-04: the four files it opens agree, and it does not open the other six | Agreed where it reads the file. The six are not a tolerance. `LabEncodingsOfOnePictureMatch` requires them to equal the photometric-8 twin |

The only other asymmetry is the obvious one: libtiff reads a few files this
codec does not, which is the to-do list rather than a divergence. The sweep
prints that list every run, and it shortens as the codec grows - CCITT came
off it, and what is left is in **Not implemented** below.

## Tested scope

- **libtiff 4.7.0**, pinned in `tools/oracle/containers/IMAGES` and reached
  through the container image, comparing every fixture sample for sample:
  `tests/codec/tiff/test_tiff_oracle.cpp`. It carries the sentinel the rest of
  this library's oracles carry, so a machine that cannot reach the reference
  fails rather than printing SKIPPED and exiting 0.

- **Fixtures** in `tests/data/tiff/`, generated by
  `tests/data/tiff/generate.py` rather than vendored, so the properties
  asserted about them are pinned to something other than this library.
- **CIE L\*a\*b\***, in `tests/codec/tiff/test_tiff_decode.cpp`. One picture stored as photometric
  8 and 9, at 8 and 16 bits, in both byte orders, chunky and planar, with both
  kinds of alpha and with a stated white point. The interleaved photometric-8
  files are in the libtiff sweep and agree. The layouts that reader refuses
  are required to match the file it does read.
- **Three properties that need no reference decoder**, in
  `tests/codec/tiff/test_tiff_decode.cpp`:
  the same picture written in both byte orders decodes identically; the same
  picture cut into tiles and into strips decodes identically, with the tiles
  deliberately not fitting a whole number of times across; and both are
  checked against a gradient recomputed in the test from the formula the
  generator used, so a transposed or mirrored decode fails rather than merely
  agreeing with its sibling.
- **Separated pages**, in `tests/codec/test_tiff_inks.cpp`, on files built
  byte by byte: InkSet absent, 1 and 2, one to 255 inks at both depths,
  chunky and planar, InkNames kept, dropped and given its missing
  terminator, every DotRange shape (one pair, one per ink, BYTE and SHORT,
  reversed, narrow, the default stated) against coverage worked by hand,
  each contradiction warned about at its entry and refused under strict, a
  sample past either end of a range (8 and 16 bits, either order, one ink of
  four, inks not CMYK) reported once and refused by a strict decode while the
  ends themselves and the default range report nothing, the refusals by name,
  and a save reporting the InkNames it drops.
- **Photometric interpretations no second reader decodes**, in
  `tests/codec/test_tiff_photometric_spec.cpp`, on files built byte by byte
  from samples the test chooses, the expected pixels worked out from TIFF 6.0:
  grayscale at every depth from 1 to 16, BlackIsZero and WhiteIsZero; RGB at
  every depth from 1 to 16, chunky and planar, and with an unassociated alpha
  in planes; grayscale and RGB from 17 to 32 bits in both byte orders, chunky
  and planar, BlackIsZero and WhiteIsZero, with and without an unassociated
  alpha, under both narrowings: by default each sample the code nearest the
  fraction the file states, within half a code of it, and with
  `GIMG_TIFF_NARROW_TRUNCATE` the code at or below it, within one; the two
  are seen to part above sixteen bits and to agree at every depth below;
  horizontal differencing at every depth from 1 to 32, gray and RGB, chunky
  and planar, in both byte orders, and under YCbCr at 1x1, with every
  subsampled YCbCr refused by name under LZW and Deflate (both codes) and
  its tag ignored, with a warning, under none and PackBits;
  SampleFormat 4 read as unsigned;
  each photometric interpretation refused above 16 bits (palette, YCbCr,
  separated, both Labs), and depths past 32 and SampleFormats 2 and 3,
  refused by name; a palette at 1, 2, 4 and 8 bits, with ColorMap entries that are
  multiples of 257 so that no choice of narrowing changes the answer; a
  separated page in four planes at 8 and 16 bits; and YCbCr at every
  subsampling section 21 allows, at sizes that are and are not whole units,
  with the default coefficients and with BT.709's, against section 21's
  formula in double precision (one sample may be one away, where the 16-bit
  multipliers' error meets a half, and no more than 1% may: 3 of 27,000 are),
  and with ReferenceBlackWhite at CCIR 601.1's levels and three other sets
  (5 of 36,864 one away), the formula's transcription first checked against
  JFIF's and BT.601's published multipliers. Sizes that are not a multiple of
  the subsampling, which section 21 does not allow, are read with the last
  unit padded and the load's warning, and refused by a strict load, which
  reads the same subsampling at a size the section allows, strips and tiles
  both. Subsamplings taller than wide (1x2, 1x4, 2x4) are read as section
  21's data units lay them out, checked sample by sample, with the load's
  warning and a strict refusal; the subsamplings the section allows are the
  controls.
  Each was seen to fail on a planted decoder defect.
- **Each page's metadata**, in `tests/codec/test_tiff_page_metadata.cpp`, on a
  six-page file built byte by byte whose pages keep different descriptions,
  resolutions (inches and centimetres), XMP, informational strings and ink
  names, one keeping the first page's exactly, one differing in its raw tags
  alone, and one stating a pixel aspect
  ratio of its own: each page's metadata and ratio on load, which pages
  share the document's, a strict load of the same, pages whose ratios are
  another, square, absent or displaced by a resolution beside a first page of
  2:1, a round
  trip read back by the library and by an independent walk of the written
  directories, every allocation of the load failed in turn, the policies page
  by page, what a page cannot carry reported, and libtiff's TIFFGetField
  reading of every page of the source and of the written file (classic and
  big-endian BigTIFF) agreeing with what the library says describes each item,
  the last page's own ratio included.
- **Counts and sizes past 32 bits**, in `tests/codec/test_tiff_wide_counts.cpp`:
  a BigTIFF directory of all 65,536 tag numbers, directories claiming 65,537,
  2^32 + 1 and 2^64 - 1 entries, a value count of 2^32 + 4 whose low 32 bits
  would fit in the entry, a DOUBLE count whose byte size passes 2^64, an XMP of 2^32 + 16
  bytes inside a 4 GiB file read through a stream that holds none of it
  (dropped as implausible, and refused under `max_metadata_size`), a block
  table the retained budget refuses before it is allocated, a row of more
  than 2^32 bits, a block a 32-bit host cannot address, and the strip and
  tile counts of the largest dimensions the fields hold. The ones that
  need a stream past 4 GiB skip where a `size_t` is 32 bits; the cases run in
  its place there are named in the skip.
- **BigTIFF**, in the same file and in `test_tiff_encode.cpp`. The gray ramp
  written as version 43 in both byte orders matches the classic file. A small
  save at the default is version 42; forcing BigTIFF reloads to the same
  pixels. A page whose second strip starts past 4 GiB is written as version
  43, and a sparse file with a strip at that offset decodes the pixels that
  were written there. An offset size other than 8 is refused by name.
- **The cross-codec sweeps** cover TIFF with no per-format code, because they
  take their population from the codec registry: truncation at every cut point
  of every fixture, the refusal-reason sweep, the conversion matrix, and the
  item-role sweep.
- **Three JPEG-in-TIFF fixtures cut from one grayscale JPEG**: the modern
  spelling with JPEGTables, the 1992 spelling with its tables as bare arrays,
  and the 1992 spelling carrying a whole datastream with the meaningless scan
  header a 1992 encoder wrote. Grayscale on purpose - it is the one shape
  where libtiff and this codec cannot disagree about a colour model, so the
  sweep can demand an exact match, and it gets one on all three.

- **ImageMagick 7.1.1**, pinned in the same image, over the sample set's
  depth series - the same picture at 2, 4, 6, 8, 10, 12, 14, 16, 24 and 32
  bits, contiguous and planar, 28 files. It is here because libtiff's RGBA
  reader refuses six of those depths outright, so the sweep that corroborates
  this codec everywhere else is blind to exactly the depths where a sample
  straddles byte boundaries. ImageMagick reads them through libtiff's
  *scanline* API and is asked for 16-bit RGBA, so one comparison serves every
  depth. Each file is read twice: with `GIMG_TIFF_NARROW_TRUNCATE` all 28
  agree on every sample; with the default, the files of sixteen bits and
  fewer agree on every sample, and the deeper ones differ only by one code
  where the default takes the code nearest the fraction and ImageMagick the
  one below it, and must differ somewhere among them, so the two readings
  are told apart (the three 24-bit files, measured, read the same both
  ways; the 32-bit ones part).

  It settled three things that would otherwise have been asserted: which way
  each widening rounds, that a depth not dividing eight belongs in a 16-bit
  raster, and - by disagreeing on 3,071 samples of 3,139 - that six bits in
  an eight-bit raster was wrong.

- **Two ThunderScan fixtures**, the same picture compressed and stored, for
  the same reason: the sample set's only ThunderScan file is truncated, so it
  cannot be the whole evidence for that compression.

- **Fourteen CCITT files written by libtiff**, swept the same way, in the
  same test file. The sample set's only two fax files are both Group 3, both
  one-dimensional and both FillOrder 2, so Group 4, two-dimensional coding,
  byte-aligned rows, the other fill order and a strip boundary mid-page are
  *absent* from it - and a corpus that cannot vary an axis says nothing about
  that axis however green it is. `make oracle-tools` writes the fourteen with
  the pinned libtiff, against a raster chosen for the coding rather than for
  the picture: runs past 2560 that need two makeup codes, single-pixel
  alternation, edges that move one, two and three pixels a row, and blocks
  that end above where the row below ends. They also all have to decode to
  what the uncompressed copy of the same raster decodes to, which is the half
  of the question a comparison against libtiff cannot answer.

  This found the defect it was built to find: the two-dimensional vertical
  modes were off by one, `00001x` having been read as V(3) rather than V(2).
  Both sample-set files agreed before and after, because neither contains a
  single two-dimensional row.

- **Round trip**, every fixture written back out under every pair of
  compression and predictor the writer accepts (stored, PackBits, LZW and
  Deflate with `tiff_predictor` 0 and 1, LZW and Deflate with 2), big-endian,
  big-endian LZW with the predictor, and BigTIFF - read back by this library
  and by libtiff, and compared sample for sample against the raster that went
  in; the two pairs it refuses (Predictor 2 under none and PackBits) asked for
  as well and required to be refused with one error. The writer offers no
  CCITT, so that compression is checked in one direction only.
- **The Predictor under every compression**, in
  `tests/codec/tiff/test_tiff_predictor.cpp` without a reference - files
  under none, PackBits, the three CCITT codings, both JPEGs, ThunderScan,
  SGILog and SGILog24 read the same with Predictor 2, 3, 0 and 7 as with 1,
  2 and 3 with nothing reported and a strict load that reads them, 0 and 7
  (no specification defines them) with one warning at the entry and a strict
  refusal, and the same with
  the entry damaged three ways (an unknown type, values outside the file, a
  LONG of 65538), each with its own warning; differenced
  strips there read as their differences; the damaged entries refusing the
  page under LZW, Deflate and a compression this codec does not read; Predictor 2 undone under LZW and
  Deflate, and other values refused there: 0, 4, 7 and 65535 and 3 on
  integer samples as damage (`GIMG_ERR_CORRUPT`, named, by either load), 3
  on floating-point samples as `GIMG_ERR_UNSUPPORTED`; and every pair of compression and
  predictor written or refused as the writer's rule says - and in
  `test_tiff_oracle.cpp` against libtiff, which is given a Predictor of 2
  and 3 on a file of each compression and must ignore, undo or refuse it
  exactly where this codec does.
- **A YCbCr subsampling of 3**, in `test_tiff_photometric_spec.cpp` -
  3x1, 3x3, 3x2, 4x3, 1x3 and 2x3, every luma sample distinct, read with
  section 21's data units, one warning (two at 1x3 and 2x3, which are also
  taller than wide) and a strict refusal; 2x2, 4x4 and 4x1 read in silence
  and strict; 0x2, 5x1 and 8x8 refused by both loads - and in
  `test_tiff_oracle.cpp`, where libtiff must refuse 3x1, 3x3, 3x2 and 4x3,
  luma and chroma pictures, as it was measured to.

## Not implemented

Listed so the absences are visible rather than discovered:

- **CCITT uncompressed mode**, the escape inside a Group 3 or Group 4 stream
  that switches to literal bits. It is refused where a file declares it in
  T4Options or T6Options rather than discovered mid-row: nothing is known to
  write it, and a decoder that mistook the escape for a mode code would
  produce plausible rubbish instead of stopping.
- **Writing CCITT.** The decoder reads all three compressions and the writer
  offers none of them. The reason is upstream of TIFF: the writer takes an
  eight- or sixteen-bit raster, nothing in this library produces a one-bit
  one, and CCITT codes nothing else. Writing it would mean thresholding a
  grey page on the caller's behalf, which is a lossy choice the caller should
  be making. A bilevel page written by this library is PackBits or Deflate,
  both of which compress a thresholded page perfectly well.
- **Transparency masks** (PhotometricInterpretation 4).
- **Region decode.** A TIFF too large to hold is refused through
  `max_decoded_pixels` rather than decoded in pieces. Decoding in pieces
  needs a lazy load contract, which
  is a document-model change for every codec rather than a TIFF feature.
- **Exif.** Tag 34665 is an offset to another directory. Copying those bytes
  would keep offsets that no longer point anywhere, which is why it is not
  read. XMP (700) is read; the metadata section says how.
