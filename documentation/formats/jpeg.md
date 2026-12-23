@page format_jpeg JPEG
<a id="md_documentation_2formats_2jpeg"></a>
<a id="md_libs_2image_2documentation_2formats_2jpeg"></a>

# JPEG

What this codec implements of ITU-T T.81, how each claim was checked, and what
is bounded rather than absent. The library's format index is
[Format and specification references](formats.md).

## Normative references

- **Specification:** ISO/IEC 10918-1 (ITU-T T.81) — Information technology – Digital compression and coding of continuous-tone still images: Requirements and guidelines.
- **XMP in JPEG:** Adobe XMP Specification Part 3, Storage in Files (January 2020), 1.1.3 "JPEG" (the APP1 main packet, Table 6), 1.1.3.1 "Extended XMP in JPEG" and 1.1.3.2 "Partitioning XMP"; see [Extended XMP](#jpeg_extended_xmp).

The JPEG codec uses the document/codec allocator for all codec-owned
allocations.

## Scope

All fourteen frame headers of T.81 Table B.1 are read: sequential (SOF0, SOF1), progressive (SOF2), lossless (SOF3), their differential counterparts for a hierarchical sequence (SOF5–SOF7), and the arithmetic-coded form of every one of those (SOF9–SOF11, SOF13–SOF15). Both entropy coders the standard defines — Huffman (Annex F, DHT) and adaptive binary arithmetic (Annex D, DAC). Both scan arrangements of Annex A — interleaved (A.2.2) and one scan per component (A.2.3) — read and written. Sample precision 8 and 12 for a DCT frame, 2 to 16 for a lossless one, which is what Table B.2 allows. DNL (B.2.5), including the Y = 0 case where it supplies the height. DRI/RST; COM and APP0–APP15 preservation; JFIF thumbnail; chroma subsampling; successive-approximation refinement scans (Ah>0).

## Coding processes

- **Arithmetic coding (T.81 Annex D):** symmetric, and not limited to sequential and progressive frames. Decode handles SOF9, SOF10, SOF11 (lossless) and SOF13–SOF15 (the differential frames of a hierarchical sequence) at both precisions. Encode writes the arithmetic counterpart of whatever process was asked for when `GIMG_Save_Options.jpeg_arithmetic` is set — SOF9 sequential, SOF10 progressive, SOF11 lossless, SOF9/SOF13 for a hierarchical pyramid — with a DAC segment in place of DHT, carrying the B.2.4.3 default conditioning written out explicitly rather than left implicit, as libjpeg does.
- **Hierarchical (Annex J):** read and written, all three processes. A
  hierarchical sequence is a DHP header followed by several frames, each
  coded against an upsampled reference built from the ones before it
  (J.1.1.2), so a decoder can stop early and still have a smaller complete
  picture. Decode handles a sequence whose frames are sequential, progressive
  or lossless, Huffman or arithmetic, with or without EXP, and frames coded
  as several non-interleaved scans. B.3.1 requires every frame of a
  sequence to use the same process, so
  `GIMG_Save_Options.jpeg_hierarchical_levels` builds a sequential DCT pyramid
  by default, a progressive one with `jpeg_progressive`, and a lossless one
  with `jpeg_lossless_predictor`; `jpeg_arithmetic` selects the arithmetic
  counterpart of whichever. A lossless pyramid keeps RGB and says so with an
  Adobe APP14 (the YCbCr conversion is not reversible), and its differential
  frames use prediction selection 0 - Table H.1's "no prediction", which
  J.1.3.2 requires there - so the whole sequence reconstructs the original bit
  for bit. A differential DCT frame codes its DC coefficient "directly -
  without prediction" (J.1.3.1); the progressive scan encoders did not, which
  made a progressive pyramid drift by a little more at each level while still
  decoding, and is the reason the tests assert that a progressive sequence
  decodes to exactly what the sequential one does.
- **Lossless (SOF3):** read and written. T.81 Annex H is a separate coding process — each sample is predicted from its neighbors and the difference entropy-coded, so the reconstruction is exact. All seven predictors (Table H.1), the point transform, restart intervals, grayscale and RGB, both entropy coders — SOF11 is the arithmetic form, and Thomas Richter's codec is the only other implementation of it available here, so it is the oracle. Non-interleaved scans too (A.2.3), each carrying its own predictor and point transform, which is a property of the scan and not of the frame. This is also the only place a JPEG may carry a precision other than 8 or 12: Table B.2 allows P from 2 to 16, so **a 16-bit raster survives a lossless JPEG round trip unchanged** — the DCT-based writers narrow one to 12 bits because a 16-bit DCT frame does not exist. Any component count from 1 to 255, read and written: Annex H has no color concept of its own and B.2.2 counts components the same way it does for a DCT frame, so a lossless CMYK file - an ordinary thing in prepress - is as legal as a lossless RGB one. B.2.3 still caps a scan at 4, so a frame wider than that is written as one scan per component, each with the Huffman table its own differences generated (B.2.4.2 lets a table at the same destination stand until redefined). Select it with `GIMG_Save_Options.jpeg_lossless_predictor`; the encoder generates a Huffman table from the actual difference statistics (Annex K.2), because the fixed tables of Annex K stop at category 11 and a lossless difference reaches 16.
- **A non-differential DCT frame is clamped before it is a reference; nothing else is.** Annex J decodes a non-differential frame by Annex F or G, and A.3.1 (and F.2.1.5) end that decoding by clamping to 0..2^P - 1, so a hierarchical base is a reference only after that clamp; the encoder of J.1.1 reconstructs "using matching decoder process", so this library's writer differences against the clamped base too. A differential frame's output is a difference, without the level shift (J.2.3.1), and is not clamped. The ISO reference codec, the only other implementation of Annex J at hand, keeps the base unclamped and differences its own frames against that: its `hier_gray_noexp.jpg` has a base that undershoots to -9 at a near-black sample and a lossless frame that adds the difference from -9, so that codec decodes the sample nine lower than T.81 does. `GIMG_Decode_Options.jpeg_hierarchical_unclamped` reads such files that codec's way; the default is T.81's. The two readings differ only where a non-differential DCT frame leaves the sample range.
- **The sum of the frames (J.2.1).** A differential frame is added to its (expanded) reference "modulo 2^16". At P = 16, which only a lossless sequence can have, each sum is reduced at once, as J.1.1 says the reconstructed components are, so a later EXP averages samples and not sums (it used to reduce once at the end; the mean of a wrapped sum and an unwrapped one came out 32768 away). Below 16 bits T.81 names no representative of the modulo, and a sum outside 0..2^P - 1 - a DCT frame's overshoot a later frame corrects - is kept signed, expanded with the mean truncated toward zero, and clamped to 0..2^P - 1 only when the sequence is complete. That is a reading where T.81 is silent; T.83's compliance tests, which might settle it, are not available here.
- **Component count:** T.81 B.2.2 gives Nf as 1 to 255, and every count is read and written. One, three and four have color conventions attached from outside the standard (JFIF, the Adobe APP14 marker, the component identifiers) and are decoded through them; every other count carries no meaning and its samples pass through unchanged, into a raster of model **GIMG_CHANNEL_UNKNOWN** (libjpeg calls the same thing JCS_UNKNOWN). B.2.3 Table B.3 caps one *scan* at 4 components whatever Nf is, and A.2.2 caps an interleaved MCU at ten data units, so a frame of five or more cannot be interleaved at all: it is written as one non-interleaved scan per component (A.2.3) whether or not `jpeg_non_interleaved` asked, and a progressive one splits its DC scan the same way. Both limits are checked at the scan header, where they belong; checking the MCU limit against the frame refused every wide frame outright. libjpeg cannot read a frame wider than four back — its decoder matches a scan's Cs against only the first MAX_COMPS_IN_SCAN components (`jdmarker.c` `get_sos`) — so the fixtures for those are assembled from files it did write; see `tests/data/jpeg/mk_wide.py`.
- **Abbreviated formats (B.4):** both, read and written. B.4 describes two
  streams that are not complete JPEGs and only mean anything as a pair: one of
  table-specification data with no frame - SOI, DQT, DHT, DAC and DRI, EOI -
  and one carrying a frame whose tables are absent. They exist so that a set of
  images can share one copy of its tables. Neither half can go through
  `gimg_doc_load` on its own, so they have a small API instead:
  `gimg_jpeg_tables_load()` reads a table stream into a `GIMG_JPEG_Tables`,
  `GIMG_Load_Options.jpeg_tables` installs it before a frame is read (the
  stream's own segments still override it, which is what B.2.4.1's "until
  redefined" means), and `GIMG_Save_Options.jpeg_abbreviated` writes either
  half. The tables are kept as the segments themselves rather than as parsed
  tables, so installing them is the same code that installs a table segment
  found in an ordinary file. Checked in both directions against libjpeg-turbo,
  which implements B.4 natively.

## Stream structure

- **Segment structure:** SOI (0xFF 0xD8), EOI (0xFF 0xD9); segments: 0xFF + marker + length (big-endian, length includes the 2 length bytes) + payload. **Fill bytes** (B.1.1.2 — any marker may be preceded by any number of 0xFF) are skipped wherever they appear, including between a scan's entropy data and the marker that ends it, where a 0xFF is otherwise always the 0x00 of byte stuffing. The markers that carry no length field at all (B.1.1.3 Table B.1) are SOI, EOI, RST0–RST7 and **TEM** (0xFF01). Parsing enforces max segment size (bomb protection) and overflow-safe pixel count; returns `GIMG_ERR_LIMIT` when exceeded.
- **Which table a scan uses:** table segments may stand ahead of a frame header and ahead of every scan header (B.2.1; a hierarchical frame has the same structure, B.3.1), and a definition serves the scans after it, in that frame and later ones (B.2.4). So each scan takes the Huffman tables, arithmetic conditioning and restart interval in force at its own SOS, and each component is dequantized with what its quantization destination holds at the component's own scans (B.2.2: installed by then, and not changed "until all scans containing Ci have been completed"). A destination may therefore be redefined between the scans of different components, between frames, behind a frame header, or after a component's last scan, and every such file reads one way. djpeg, Pillow, ImageMagick, libavcodec, stb_image, Go's image/jpeg and image-rs jpeg-decoder read the non-hierarchical cases the same way. Until 2026-12-01 a hierarchical frame took the quantization tables in force at its frame header: a DQT behind the header was ignored, and the frame decoded with the table before it without a word (or was refused where there was none). The three things a file can do against B.2.2 and B.2.4.1 are damage, listed under the recoveries below.
- **SOF types and precision:** Every frame header of T.81 Table B.1 is accepted: **SOF0** (0xC0, baseline DCT, 8-bit only), **SOF1** (0xC1, extended sequential), **SOF2** (0xC2, progressive), **SOF3** (0xC3, lossless), **SOF5**–**SOF7** (0xC5–0xC7, the differential forms used by a hierarchical sequence), and the arithmetic-coded counterpart of each — **SOF9**, **SOF10**, **SOF11** (0xC9–0xCB) and **SOF13**–**SOF15** (0xCD–0xCF). The three codes in that range which are not frame headers are **0xC4** (DHT), **0xC8** (reserved, JPEG extensions) and **0xCC** (DAC); the classification is derived from the marker code rather than listed case by case, because the pattern is regular and a list is a place to make a mistake. Invalid combinations (SOF0 with precision ≠ 8, a DCT frame at 16-bit) return `GIMG_ERR_FORMAT` or `GIMG_ERR_UNSUPPORTED`. DQT may use 16-bit table entries (Pq=1) at 12-bit (at 8-bit it is damage that is read as written); decode uses int32_t dequant/IDCT and outputs GRAY16 or RGBA16. 12-bit samples are stored left-justified in 16-bit (sample<<4).
- **Segment order (load and save):** SOI first; then in any order before the first frame header: APP0–APP15 (JFIF, EXIF, XMP, ICC, COM, IPTC/Adobe, unknown), DQT, DHT or DAC, DRI. A frame header follows — any of the fourteen — then SOS + entropy-coded scan data. A progressive frame has further SOS segments and their scan data; so does a sequential or lossless frame written as one scan per component (A.2.3). A hierarchical sequence (B.3.1) instead begins with **DHP**, and then carries several frames, each optionally preceded by **EXP** (B.3.3) and by its own tables, until EOI. DNL (Define Number of Lines, 0xFF 0xDC) may appear after the first scan; see below. RST0–RST7 (0xD0–0xD7) appear only within scan data, not as standalone segments. Unknown markers (e.g. other APPn or future extensions) are skipped and do not break parsing; their payload is discarded unless explicitly stored for round-trip (e.g. unknown APP segments are preserved in meta_raw). **A JFIF APP0 and an Exif APP1 together, in either order.** JFIF 1.02 puts its APP0 directly after SOI and Exif 2.3 (4.5.4) puts its APP1 directly after SOI, so a file holding both breaks one of the two placement rules whichever comes first: the specifications contradict each other there, and the other readers decide. libjpeg-turbo's djpeg, ExifTool (whose `-validate` finds nothing to say about either order), Pillow, ImageMagick, Go's image/jpeg and image-rs all read both orders alike - the same pixels, the JFIF and the Exif fields, no warning - so both orders are read, neither is damage, and a strict load takes either without a word: each such file fully satisfies the specification whose segment comes first. **Elsewhere, each is damage, and is said.** A JFIF APP0 or Exif APP1 behind a segment that is not an APP segment (a table, a frame header, a comment) breaks the specification that puts it directly after SOI; djpeg, ExifTool, Pillow and ImageMagick all still read it there before the first scan, and so does this, with a warning (strict refuses the file). After a scan the readers part - djpeg and ExifTool read a JFIF APP0 there, ExifTool and ImageMagick an Exif APP1, and Pillow neither - so `GIMG_Load_Options.jpeg_app_after_scan` chooses: `GIMG_JPEG_APP_AFTER_SCAN_READ` (the default) reads it, `GIMG_JPEG_APP_AFTER_SCAN_IGNORE` leaves it out as Pillow does; damage either way. A second JFIF APP0 or Exif APP1 is damage (each format has one). Both are kept as raw blocks, the document's first (`gimg_meta_raw_get()`) and the rest behind it in file order (`gimg_meta_raw_get_at()`). The first Exif APP1 is the document's - Pillow and ImageMagick read the first, and ExifTool lists both with a "Duplicate EXIF" warning. Of several JFIF APP0 segments no specification says which a reader takes, and djpeg, Pillow and ImageMagick all take the last (ExifTool lists every one, and its `-validate` says nothing), so the last is the document's; `jpeg_duplicate_jfif` = `GIMG_JPEG_DUPLICATE_JFIF_FIRST` takes the first instead. The document's gives the density and the JFIF thumbnail; another's thumbnail is not an item. JFIF 1.02 puts every JFXX APP0 directly behind the JFIF APP0 (or behind a JFXX that stands there), and only from version 1.02: a JFXX with no JFIF APP0 before it, behind any other segment, or behind an older JFIF is damage. djpeg traces it and ExifTool lists its thumbnail wherever it stands, without a word, and it is read here too (its thumbnail an item), with a warning. Until 2026-11-30 none of these was said: a later JFIF or Exif segment replaced the earlier, and a 1- or 3-byte JFXX thumbnail with no JFIF APP0 was dropped. The oracle readings are pinned in the tests' comments (`test_jpeg_jfif_exif.cpp`, `JpegSegmentPlacement`); the second references (Go's image/jpeg, image-rs) decode every one of these files to the same pixels as its conforming control.
- **DNL (Define Number of Lines, 0xFF 0xDC):** Optional. Segment length is 4 (2-byte length field + 2-byte payload). Payload is the number of lines (image height) as big-endian 16-bit. DNL may appear after the first scan (SOS + scan data), of the one frame or of any frame of a hierarchical sequence (B.3.1 gives its frames the ordinary structure; until 2026-12-01 every DNL in a sequence was refused). If SOF specified a non-zero height, DNL (when present) must match that height; otherwise the loader returns `GIMG_ERR_FORMAT`. If SOF specified height 0 (streaming case), the loader uses DNL to set the image height; if DNL is absent or height remains 0 after load, the loader returns `GIMG_ERR_FORMAT`. Save does not emit DNL; height is always written in SOF.
- **APP segments:** APP0 (JFIF), APP1 (EXIF, XMP), APP2 (ICC profile). EXIF is parsed via the shared Exif module; metadata common (orientation, DPI, etc.) is populated. Raw APP payloads are preserved for round-trip. Save policies (PRESERVE_ALL, DROP_ALL, STRIP_GPS, NORMALIZE_EXIF, KEEP_RAW_ONLY, KEEP_COMMON_ONLY) are honored. **Order on save:** SOI, the JFIF APP0, the Exif APP1, the other APP segments (XMP, ICC, IPTC, Adobe, the rest), then COM, then the tables and the frame: JFIF 1.02 and Exif 2.3 each put their segment directly after SOI, and one of the two first with the other behind it is what every reader takes (see "Segment order"). Until 2026-11-30 COM came first, so every file the writer gave a description broke both rules. **Save report:** every APP segment and COM is written from the document's raw metadata under the format id `"jpeg"`, and the XMP packet from another format's when the document has no JPEG one (`gimg_meta_raw_xmp()`, split into extended XMP when it is past one APP1); Exif, further comments and IPTC that arrived in another format are not carried, and a save with `GIMG_Save_Report.diagnostics` set names each kind dropped ([API options, "What a save could not carry"](../api-options.md)). The JFIF density and the ICC profile are written from the common metadata and the raster, whatever the source. `GIMG_META_KEEP_COMMON_ONLY` writes no COM, so the description is reported dropped under it. A frame written without a JFIF header (CMYK, YCCK, lossless RGB, a non-color hierarchical sequence) reports its density and aspect ratio dropped; a ratio beside a resolution, or with a term past 16 bits, is reported; a description longer than the 65,533 bytes of one COM segment is left out and reported (it used to fail the save at 65,534 and 65,535 bytes and vanish past that); a profile past 255 APP2 segments is reported; a damaged file's second JFIF APP0 or Exif APP1 (kept as a raw block behind the document's) is not written, and is reported, and so is a color model the raster states that gets no profile (see *Color on save*). **Alpha:** a JPEG has no alpha channel, so a raster with one is written as its color samples alone, a fully transparent pixel's included, and the report says "Alpha dropped" when any pixel of the picture written is not fully opaque (alpha 255, 4095 or 65535 at 8, 12 or 16 bits; a raster that is all opaque loses nothing and gets no warning; [API options, "What a save could not carry"](../api-options.md) has the exact rule). No metadata policy removes it; composite the picture over a background with `gimg_ops_composite()` first to choose what shows through. Until 2026-12-22 nothing said so. Thumbnails: see "Saving thumbnails" below.
- **JFIF density, both unit specifiers.** Units 1 makes the two density fields dots per inch, and they reach `gimg_meta_common_dpi()`. **Units 0 makes them a pixel aspect ratio and no size at all**, which is the same statement PNG makes with a `pHYs` of unit 0 and GIF with its Pixel Aspect Ratio byte, so all three reach `gimg_doc_pixel_aspect_ratio()`. Xdensity and Ydensity are pixels per unit across and down, so a pixel is 1/Xdensity wide and 1/Ydensity tall and its width over its height is Ydensity / Xdensity: a pixel twice as wide as it is tall is written Xdensity 1, Ydensity 2 (until 2026-11-28 this read and wrote Xdensity / Ydensity, the inverse of GIF and TIFF). Units 0 was previously ignored, so a JPEG declaring a non-square pixel declared nothing here. Equal densities under units 0 are **not** recorded: 1:1 is the boilerplate every encoder writes whether it knows anything or not, and treating it as a declaration would put a `pHYs` in every PNG converted from a JPEG. Units 2 (dots per centimetre) reaches `gimg_meta_common_dpi()` converted to dots per inch, rounded; it used to be ignored. A density of zero (JFIF 1.02: the fields "must not be zero") or units past 2 state nothing that can be used: the segment gives neither a resolution nor a ratio, with a load warning, and a strict load refuses it. Each used to be dropped without a word, or under units 1 and 2 to become a resolution with that axis at 0. The density fields are always written from the document, even into an APP0 preserved from the source: a resolution or ratio the caller sets or clears reaches the file (a preserved APP0 used to keep its own resolution over an edited one), and a segment that already states what the document does keeps its bytes, so an untouched round trip is exact. `GIMG_META_DROP_ALL` and `GIMG_META_KEEP_RAW_ONLY` remove the resolution and the ratio, as in the other writers, and `GIMG_META_KEEP_COMMON_ONLY` the ratio; with nothing to state, the fields say units 0 and 1:1, JFIF's "no information" (a JFIF header cannot leave them out). Under `GIMG_META_DROP_ALL` the document's resolution used to be written. A physical resolution wins over a ratio, the two sharing one pair of fields; a resolution with a term past 16 bits is not written and is reported (it used to be written cut to its low 16 bits). See [GIF](gif.md) for the model shared across the three formats and for what other decoders do with it.
- **XMP, and extended XMP.** The APP1 segment whose payload begins `http://ns.adobe.com/xap/1.0/` and a NUL is the main packet, kept under `GIMG_JPEG_RAW_APP1_XMP` as it came. A packet larger than one APP1 is stored as extended XMP: see [below](#jpeg_extended_xmp).
- **No background colour.** JPEG has nowhere to state one: JFIF's APP0 carries a density and a thumbnail, Adobe's APP14 a colour transform, and neither Exif nor the JPEG standard itself has a field for the colour behind the image. So `gimg_doc_background_color()` reports nothing for a JPEG, and a background carried in from a PNG's `bKGD` or a GIF's Background Color Index is dropped on save rather than written somewhere it does not belong. The format also has no alpha, so there is nothing for a background to show through.

<a id="jpeg_extended_xmp"></a>
## Extended XMP

One APP1 segment holds 65,533 bytes of payload, so a main XMP packet behind
the 29-byte namespace signature has room for 65,504; Part 3 (1.1.3.1 and
Table 6) allows it **at most 65,502**, counting the marker's two bytes in the
65,535 as well. Part 3 stores a larger one as two: a main packet
(StandardXMP), which names the rest through the property
`xmpNote:HasExtendedXMP` (namespace `http://ns.adobe.com/xmp/note/`), and the
**extended XMP**, a whole XMP tree of its own written without a packet
wrapper, whose MD5 digest, as 32 hexadecimal digits with A-F in capitals, is
the GUID that property holds. The extended serialization is cut into
portions, each in an APP1 of its own: the signature
`http://ns.adobe.com/xmp/extension/` and a NUL (35 bytes), the GUID (32, no
NUL), the full length and this portion's offset in it (32-bit unsigned each,
big-endian, as every number in a JPEG is; Part 3 gives no byte order and
ExifTool writes them big-endian), then the portion, at most 65,458 bytes
(65,535 less 2 + 35 + 32 + 4 + 4).

**Reading.** Once every segment is read (a main packet may come after its
extended segments), the loader reads the main packet's GUID - through the
packet's namespace declarations, in attribute or element form - and puts back
together the segments that carry it, by their offsets, in any order (Part 3
asks a reader to tolerate any order). A segment's GUID must be the main
packet's byte for byte, which is how this reads Part 3's rule that only
segments whose GUID matches the main packet's are incorporated; a GUID in
lower case on both sides is therefore taken, and one in lower case on one side
only is not, which is what ExifTool does. It keeps the result under
`GIMG_JPEG_RAW_APP1_XMP_EXTENDED` (the serialization alone, no segment
headers) only when every segment of that GUID states the same length, none
runs past it, they cover every byte (overlapping only where they agree: a
repeated segment is harmless), and its MD5 digest is the GUID. The segments it
was made of then leave the unknown APP segments. Anything less is a recovery:
a warning (refused under `strict`) and the segments stay among the unknown APP
segments as they came, so a save writes them back unchanged. Each case has its
own sentence (see "What a decode or a load recovers from" below): extension
segments with no main packet, a main packet that does not parse or names no
GUID, segments of another GUID (or too short for their header), a GUID no
segment carries, lengths that disagree, a portion past its length, a gap,
bytes two segments disagree about, a zero length, a digest that does not
match. The length is held to `max_metadata_size` before anything that size is
taken (`GIMG_ERR_LIMIT` past a cap the caller set; past the built-in guard the
segments stay as they came, and it is said).

The digest check is this reader's and not every reader's: ExifTool merges a
portion whose bytes changed after the digest was taken. Part 3 gives the
digest as the GUID so that mismatched or modified extended XMP can be
detected, and a reader that has the digest and does not compare it detects
nothing.

**The two parts are kept, and given as one.** Part 3 has "a JPEG reader"
recompose the two into a single data model tree and remove
`xmpNote:HasExtendedXMP`. The document holds the main packet as it came and the
extended serialization beside it, so that a JPEG save writes them back as they
were, and `gimg_meta_raw_xmp()` gives the one packet they make: the main
packet's x:xmpmeta and rdf:RDF around every rdf:Description of both parts
(the main packet's first), each property copied byte for byte, each
Description of the extended part carrying the namespace declarations and
`xml:` attributes its own packet gave it (and an empty default namespace where
the main packet's would otherwise reach it), no `HasExtendedXMP`, and a fresh
packet wrapper. An extended part whose digest is not the GUID the main packet
names is not part of the packet and is left out, as Part 3 has a reader do. A
pair that does not make one tree - one of them not an XMP tree this library
reads, or a property in both - is `GIMG_ERR_CORRUPT`. That joined packet is
what the PNG, TIFF and WebP writers carry (see [API options, "What a save could not carry"](../api-options.md)), and
a JPEG writer given a packet from another format writes it, split as below
when it is past one APP1.

**Writing.** A main packet of at most 65,502 bytes is written as it is. An
extended part beside it is written immediately behind it - cut afresh into
portions of 65,458 bytes, in order, as Part 3 says a writer should - when the
main packet names it by its digest; otherwise only the main packet is written
and the save report says the extended XMP was dropped, since a reader ignores
segments of a GUID the main packet does not name. A main packet that came
from a file with its extended part, and is 65,503 or 65,504 bytes, still fits
one APP1 and is written as it is: it cannot be split again. A packet past
65,502 bytes (which refused the save with `GIMG_ERR_LIMIT` once past one APP1
until 2026-11-29) is **split**:

- The packet is read as an XMP tree: an optional `x:xmpmeta` (or `x:xapmeta`)
  holding one `rdf:RDF`, whose children are `rdf:Description` elements. Names
  are resolved through their namespace declarations, never by prefix.
- Both parts keep the source's own `x:xmpmeta` and `rdf:RDF` start tags, so
  every declaration and the toolkit attribute in them. Each `rdf:Description`
  keeps its `rdf:about`, its own declarations and its `xml:` attributes in
  whichever part it has properties.
- Every property - an attribute of a Description or a child element of one -
  is copied byte for byte, whole, into one part. All start in the main packet
  and are moved to the extended part in the order of Part 3's 1.1.3.2 until
  the main packet fits: `xmp:Thumbnails`, then every property in the Camera
  Raw namespace (`http://ns.adobe.com/camera-raw-settings/1.0/`), then
  `photoshop:History`, then the rest, largest first. Part 3 deletes
  `xmp:Thumbnails` rather than moving it; this writer drops no property, so it
  moves it out first instead. The size of the main packet is measured with
  its `HasExtendedXMP` in place, as 1.1.3.1 asks. The main packet gets one more
  Description naming the extended part's digest; a stale
  `xmpNote:HasExtendedXMP` in the source is dropped.
- The main packet gets a fresh wrapper (`<?xpacket begin="..."
  id="W5M0MpCehiHzreSzNTczkc9d"?>` ... `<?xpacket end="w"?>`) and no padding;
  the extended part none (1.1.3.1 gives the wrapper to the standard portion
  alone). Comments and processing instructions inside the
  tree, and the source's padding, are not carried. A packet that fits once
  that padding is gone is written as one packet, naming no extended part.
- Refused with `GIMG_ERR_LIMIT`, and a sentence in the save report saying why:
  a block too large for one APP1 that does not start with the XMP signature; a
  packet that is not a well-formed XMP tree, holds a DOCTYPE, a top-level
  element other than `rdf:Description`, an RDF attribute other than
  `rdf:about` on one, an attribute in no namespace, text between properties,
  or puts `rdf:RDF` in the default namespace; a main packet that does not fit
  even with every property moved out (its `rdf:RDF` or `x:xmpmeta` start tag is
  larger than the room); and an oversized packet beside an extended part of
  its own, which cannot be split again. A packet of 65,503 or 65,504 bytes
  that cannot be split is written whole instead, since it fits one APP1.

`GIMG_META_STRIP_GPS` leaves both parts out, as it does the main packet. Other
formats carry neither part (an extended XMP block is XMP that arrived in JPEG
form, reported dropped by every other writer, as the main packet is).

What other readers make of this writer's output, and this reader of another
writer's, is checked by `tests/codec/test_jpeg_extended_xmp.cpp` against
three pinned references. **ExifTool** (13.25) is the one that reads extended
XMP: it merges what this writer split, every property with its value and no
warning (`tests/data/jpeg/exiftool_extended_xmp.py`); it writes extended XMP
of its own, which this reader puts back together; and on ten arrangements
of one file's segments - as written, reordered, repeated, the GUID in lower
case on both sides, on one side, another GUID, a portion missing, a length
changed, a portion's byte changed - the two take the same ones, but for the
changed byte above. ImageMagick reads the main packet byte for byte, and as
its `app1` profile every extension segment's payload, which says where each
segment begins and ends; Pillow reads the main packet, and
`tests/data/jpeg/check_extended_xmp.py` reassembles the segments itself,
checks the digest with Python's hashlib and parses the main packet, the
extended part and the source with expat, comparing the properties.

**Checked against Part 3 itself** (January 2020): the segment layout above
(1.1.3.1's list and its 65,458), capital A-F in the GUID, no packet wrapper on
the extended part, order (written in order behind the main packet; read in
any), the 65,502 bytes of a main packet, and the partitioning order. ExifTool's
own output agrees on the layout, the capitals, the order, the 65,458-byte
portions and the missing wrapper. Its partitioning is its own: given a
`photoshop:History` and two larger Dublin Core properties, it moved the two
and kept History, where 1.1.3.2 moves History first; Part 3 mandates no
procedure, so neither is wrong.

## Color and sampling

- **Color:** Grayscale (1 component); three components as YCbCr or as RGB; four as CMYK or, with an Adobe APP14 transform of 2, YCCK; any other count as channels with no color meaning. Four-component frames are **written** as well as read: `GIMG_Save_Options.jpeg_cmyk_transform` picks 0 (CMYK, the components unchanged, so a raster from a CMYK JPEG survives a round trip) or 2 (YCCK). That marker is the only thing in a JPEG that distinguishes the two, so it is written whatever the metadata policy says - it is not metadata - and JFIF, which declares three-component data to be YCbCr, is not written beside it. Chroma subsampling applies to a YCCK frame’s two chrominance components and to nothing else: C, M, Y and K are four ink amounts, and libjpeg gives all four 1x1 as well. A three-component frame whose channels carry no color meaning also gets an Adobe marker of transform 0, because three is the count a decoder would otherwise guess at. T.81 describes no color space at all, so which of these a frame carries is decided the way libjpeg decides it (`jdapimin.c`): a JFIF APP0 means YCbCr, else an Adobe APP14 transform, else component identifiers 'R', 'G', 'B', else YCbCr. A three-component frame that already carries RGB is passed through rather than converted — treating one as YCbCr changes every pixel.
- **Sampling factors:** every H and V from 1 to 4 that T.81 B.2.2 allows and A.2.3's ten-data-unit MCU limit permits — twelve combinations — decoded byte-exactly against libjpeg-turbo 3.0.4 in both upsampling modes. The fancy filters are libjpeg's: h2v1 for 4:2:2, h2v2 for 4:2:0, h1v2 for 4:4:0; every other ratio replicates, as libjpeg's `int_upsample` does. A ratio that does not divide is refused by libjpeg itself (`JERR_FRACT_SAMPLE_NOTIMPL`) and is nothing this codec can be checked against.

## CMYK polarity

A JPEG's four components are the Adobe convention - 0 is full ink - which is
what `GCOL_CMYK_POLARITY_INK` names. The decoder states it on **every**
four-component frame, whatever the coding process; it used to be set by the
baseline path alone, so the same image came back saying 0 is full ink when it
was baseline and saying nothing at all when it was progressive or twelve-bit.

The writer reads it too. A raster that says `GCOL_CMYK_POLARITY_REFLECTION`
holds the complement, and writing those samples as they stand produced a
photographic negative of the picture the caller had labelled; such a raster is
complemented on the way out. The TIFF writer applies the same rule the other
way round (a TIFF's separated samples are 0 for no ink, so it complements an
`INK` raster), so a raster that states its polarity is the same picture in
either file. An **unstated** polarity means what it means to every writer:
0 is no ink by default, so such a raster is complemented like a
`REFLECTION` one, and `GIMG_Save_Options.cmyk_unstated` =
`GIMG_CMYK_UNSTATED_FULL_INK` reads it as a JPEG's own and writes it as it
stands (see [API options, "Color info"](../api-options.md)). Pillow and ImageMagick read the
JPEG and the TIFF of one unstated raster as the same samples. Until
2026-11-30 an unstated raster was written as it stood, the negative of what
the TIFF writer made of it.

**Inks that are not CMYK are refused.** A `GIMG_CHANNEL_UNKNOWN` raster
that states a `cmyk_polarity` is a page of inks - a TIFF InkSet 2 page
decodes to one - and JPEG can say nothing about inks but the Adobe marker's
"these four are C, M, Y and K". Written out, four such inks would read back
as Adobe CMYK, one as gray (a negative, the polarity being lost), and any
other count as components of no meaning; so the save returns
`GIMG_ERR_UNSUPPORTED` for every count and every process, writes nothing, and
puts one error saying so in `GIMG_Save_Report.diagnostics`. TIFF is the
format for them. An UNKNOWN raster that states **no** polarity claims nothing
about its channels and is written as T.81 components, as before: read back,
two or five and more come back as UNKNOWN, while one, three and four are
given the meaning their count carries by convention (gray; RGB, from the
Adobe marker of transform 0 this writer adds; Adobe CMYK), because a JPEG
has no way to say "no meaning" for those counts.

To turn a CMYK raster into RGB - the only route into a PNG or a BMP, neither
of which has CMYK - use `gimg_ops_convert_pixel_format`; see
[API options](../api-options.md). No writer does it on your behalf.

## Color on save

**Exif's ColorSpace follows a changed description.** When the raster's
description has been changed from what the file's APP2 profile means (with no
profile: states something), a ColorSpace tag (0xA001) the document's Exif holds
is set to 1 for the whole of sRGB and 0xFFFF ("uncalibrated", Exif 2.32 4.6.6)
for anything else, in place; nothing else in the block changes and no tag is
added. An unchanged description writes the block as it was, whatever its tag
says. A block that cannot be read is written as it was and reported ("Exif
ColorSpace not updated"). A built document's raster that states nothing leaves
the tag alone. Until 2026-12-01 the tag was never touched.

A JPEG has one place to state a color space: APP2 segments introduced by
`ICC_PROFILE\0` (ICC.1:2010 Annex B.4). There is no equivalent of PNG's
`gAMA` or `cHRM`, so a color model that arrived without a profile has nowhere
of its own to go - only an ICC profile survives a save.

**So one is built for it.** A BMP with a calibrated V4 header naming Adobe RGB
and a gamma of 2.2 carries no profile at all; saved as a JPEG it used to keep
neither half, because there was nowhere in the format to put them. Such a
raster now gets an ICC matrix/TRC profile synthesized from what
`GCOL_Color_Info` states: `rXYZ`, `gXYZ`, `bXYZ` and `wtpt` for the gamut,
and a tone curve for the transfer function (a gray frame: `wtpt` and `kTRC`).

This is the only place in the library that manufactures a color statement
rather than repeating one, and the rules that keep it honest are worth
stating:

- **A profile the source carried always wins.** Synthesis happens only where
  there is nothing to repeat. A raster that carries a profile has that
  profile written byte for byte, whatever else its color info says.
- **Half a model is written as nothing.** A gamut without a transfer
  function, or a transfer function without a gamut, cannot become a
  matrix/TRC profile without inventing the missing half, so nothing is
  written. That is what such a raster got before this existed.
- **Every gamut and curve libs/color can write gets a profile.** Named
  gamuts and any others, and the curves of a description: linear, sRGB, a
  gamma, a parametric curve, BT.1886, PQ, HLG, a table, and a curve for each
  channel.
- **A profile that says something else is not written.** Every built
  profile is read back with libs/color's parser before it is used, and is
  written only when its primaries and white point are the raster's
  (coordinates within 0.001) and each channel's tone curve is the raster's
  within 0.0002. The same builder, with the same check, is what every writer
  that synthesizes a profile uses.
- **Primaries with no white point name their space.** A BMP's calibrated
  header states three primaries and has nowhere to put a white; primaries
  that are exactly a named space's (Adobe RGB, sRGB) are that space, white
  included. Primaries that name nothing get no profile, because the white
  would be made up.
- **A profile for the frame's color space.** A three-component frame gets an
  RGB matrix profile. A one-component frame gets a gray one (ICC.1 grayTRC),
  which states the white point and the curve: it needs no primaries, and the
  primaries a raster does state are reported as dropped, since a gray profile
  has nowhere to put them. A CMYK frame would need output tables nobody stated
  and gets none.
- **A model that gets no profile is reported, not dropped in silence.** In
  each of those cases the save report ([API options, "What a save could not carry"](../api-options.md))
  carries one warning under the ICC profile row, *"Color description dropped:
  a JPEG states color only as an ICC profile, and ..."*, saying which (a
  profile that read back as another model is reported as none built). The
  writer asks the raster whether it states a gamut, a white point or a
  transfer function, not the profile builder whether it built anything:
  libs/color answers `GCOL_OK` with no bytes both when it declines half a
  model and when it holds no colorants for a gamut, and until 2026-11-30 the
  writer took that answer as success and wrote an untagged file without a
  word. A raster that states nothing gets no warning; `GIMG_META_DROP_ALL`
  and `GIMG_META_KEEP_RAW_ONLY`, which write no profile, report none.

The profile is 492 bytes for a stated gamma and 976 for the sRGB transfer
function, whose curve has to be tabulated: 256 sample points, which measures
within 0.78 of 65535 of the true curve, the floor set by rounding the samples
themselves. For comparison littleCMS's own sRGB profile is 588 bytes, the
difference being that it is a v4 profile stating the curve in closed form.
The colorants are the published D50-adapted values, so a consumer comparing
this profile to the one everyone else ships finds the same primaries rather
than a rounding of them.

**The segments the file came with win while the raster still says what they
say.** A document loaded from a JPEG that
carried APP2 ICC has those segments written back verbatim, single or
multi-part, and nothing is synthesized on top of them. A description changed
after the load takes their place: when the raster may not be the load's (its
description has been set, or it was made some other way) and it no longer
states that profile - or, for segments that are no usable profile, now states
something - the segments are left out and the raster's description is written
as for a document that brought none, under `GIMG_META_KEEP_RAW_ONLY` too. A
raster that then states nothing writes no profile and is reported ("Color
description dropped: the raster's description was changed ..."). Editing
pixels, setting the same description again or attaching a copy keeps the
segments byte for byte. Until 2026-12-01 the old profile was written whatever
the raster said. That includes segments
whose payload the loader left out of the raster's colour description because
it is not a usable profile (see the recovery table): the raw blocks (tag
`0xE2`, and `0xE201` for how the file split them) are the file's segments as
it held them, and do not say their bytes are a profile; only the raster's
colour info reports one.

**A document that brought none gets one from its raster.** That is the case
for anything that did not arrive as a JPEG. The profile on the raster's
`GCOL_Color_Info` is written as APP2, split when it does not fit in one
segment: each carries `ICC_PROFILE\0`, its own 1-based number and the count,
which is how a reader reassembles it. One segment holds 65519 bytes of
profile, so a 121908-byte press profile takes two.

The count is one byte, so 255 segments - about 16.7 MB - is the format's
ceiling. A profile past it is written as no profile rather than a truncated
one, because a reader has no way to tell an incomplete profile from a whole
one.

`GIMG_META_DROP_ALL` and `GIMG_META_KEEP_RAW_ONLY` write no profile:
DROP_ALL is asked for a file with nothing attached, and KEEP_RAW_ONLY for the
segments the file arrived with and no others (a profile that has gone stale is
replaced, as above).
`GIMG_META_KEEP_COMMON_ONLY` does write it, as PNG's *Color on save* does -
a color space describes what the samples mean rather than being something
attached to them.

Until this was wired up the APP2 writer read only from raw metadata, so a BMP
carrying a V5 embedded ICC profile came out as an untagged JPEG and the
profile was read only to be dropped. The check is that bmpsuite's
`q/rgb24prof.bmp`, saved as a JPEG, hands Pillow 3048 bytes identical to those
in the BMP, which littleCMS reads as *sRGB IEC61966-2-1 black scaled*.

**The Adobe APP14 marker is not metadata** and is written whatever the policy
says; see *Color and sampling* above. It is what tells a decoder whether four
components are CMYK or YCCK, and a file without it is read by libjpeg's
fallback rather than by anything the file said.

## Precision and 12-bit support

- **Extended precision (12-bit):** T.81 Table B.2 gives a DCT-based frame a sample precision of 8 or 12; precision up to 16 exists only for lossless (SOF3). This codec therefore writes and accepts 8 and 12 only. **12-bit encode:** sequential at precision 12 emits SOF1 (extended sequential DCT), single scan, DQT Pq=1; progressive at precision 12 emits SOF2 with two scans (DC then AC), the same extended DHT and 12-bit coefficient range. Both **native 12-bit raster** (GRAY12/RGBA12, uint16_t 0..4095) and the **save option** (`jpeg_precision=12`, with library bit-depth conversion from an 8- or 16-bit raster) are supported; a 16-bit raster is written at 12-bit, and `jpeg_precision=16` returns `GIMG_ERR_UNSUPPORTED`. The extended DHT uses a 242-symbol AC table (162 + 80); note that T.81 F.1.2.2 only needs SSSS up to 14 at 12-bit (226 symbols), so this table is wider than the spec requires — it is not a spec requirement and is under review. 12-bit encode is checked against libjpeg-turbo 3.0.4 at every quality from 80 to 100, sequential and progressive, and the decoded pixels agree exactly; an earlier defect at qualities 88–90 and 94–99, where the encoder produced a file its own decoder rejected, is gone.
- **Decode capabilities (advertised via codec caps):** **Progressive decode:** SOF2 (progressive DCT), multi-scan (DC, AC initial, AC/DC refinement per T.81 Annex G); non-seekable streams supported. **12-bit decode:** SOF1 (extended sequential) and SOF2 with precision 12; DQT Pq=1 (16-bit quant table entries); output format GRAY16 or RGB16, 12-bit samples left-justified. 12-bit decode and encode take any component count: a four-component frame at P=12 decodes to **GIMG_PIXEL_CMYK16** (samples left-justified) and is written back from one, and wider counts go to a GIMG_CHANNEL_UNKNOWN raster the same way. The JPEG codec registers `GIMG_CAP_16BPC` to say that its output raster can be 16 bits per channel, not that it reads 16-bit JPEG — no such frame exists.
- **12-bit raster (encode input):** Native 12-bit formats **GIMG_PIXEL_GRAY12** and **GIMG_PIXEL_RGBA12** use uint16_t per sample, value 0..4095 (no left-shift in raster). Bit-depth conversion (8↔12↔16) is a first-class library API (`ghoti.io/image/bitdepth.h`, `gimg_ops_convert_bit_depth`); JPEG (and other codecs) use it when raster depth differs from codec precision.

## Conformance and tested scope

Implementation follows ISO 10918-1 baseline and progressive for 8-bit and 12-bit. SOS scan header is as in Annex B: after Ns and the component entries (Cs, Td|Ta per component), the segment ends with Ss (1 byte), Se (1 byte), and one byte with Ah in the high 4 bits and Al in the low 4 bits (successive approximation bit positions). Decode and encode support refinement scans (Ah>0): DC refinement (Ss=0, Se=0) and AC refinement with run-length then one bit per coefficient; a dedicated AC refinement DHT (Th=2) is emitted when needed. **Huffman tables (DHT):** Hard-coded tables in the encoder and DHT writer are spec-matching: 8-bit tables (DC/AC luminance and chrominance) match T.81 Annex K Tables K.3–K.6 (bit-count arrays and symbol order); cross-checked against libjpeg-turbo standard tables. Extended precision tables use 17-symbol DC (size 0..16) and 242-symbol AC (162 + 80 for size 11..15); T.81 F.1.2.2 needs only DC 0..15 and AC 1..14 at 12-bit, so these are wider than required and are under review; DHT payload length obeys B.2.4 (value bytes = sum of 16 bit counts). Decoder rejects DHTs where the number of value bytes does not equal that sum. Golden decode tests use reference files in `tests/data/jpeg/` (generated by `tests/data/jpeg/generate.py`); pixel hashes (FNV-1a 64-bit) and metadata are compared. **External oracles.** Three, chosen per claim, because no single one covers the standard:

- **libjpeg-turbo 3.0.4**, built from source, is the byte-exact oracle wherever it can read or write the case at all. Decode is compared exactly across 8- and 12-bit, sequential/progressive/arithmetic with and without restart intervals, lossless at 8/12/16-bit with all seven predictors, and every sampling factor in both upsampling modes. Encode is checked the other way: files this library writes, decoded by it, across subsampling x arithmetic x progressive x non-interleaved x restart — all exact. **There is now a 12-bit oracle**, contrary to what this document said before.
- **Thomas Richter's codec** (the ISO group's reference for T.81) is the only implementation here of hierarchical frames and of SOF11, so it is the oracle for Annex J and for arithmetic lossless. Its IDCT and chroma upsampler are not libjpeg's, so those comparisons carry a small tolerance, justified by single-frame controls decoded through the same path.
- **Pillow** validates the Python-generated fixtures (`pillow_decode_hash.py`) and the encode output in `tests/out/jpeg/` (`verify_jpeg_output.py`). For CMYK it is *not* the oracle: Pillow inverts Adobe CMYK and libjpeg does not, and matching libjpeg is what this codec does, so those references come from libjpeg directly (`tests/data/jpeg/cmyk_ref.c`).

- **Frames written by T.81 itself, for what no second decoder reads.**
  `tests/codec/test_jpeg_dct12_spec.cpp` writes its own files from
  coefficients it chooses, with a Huffman encoder built from the
  specification (Annex C's code construction, checked against the codes
  Table K.3 prints), for 12-bit extended sequential frames (SOF1, P = 12:
  gray and three components, 4:4:4 and subsampled, interleaved and one
  component a scan, sizes that are not whole blocks, restart intervals, DC
  categories to 15 and AC to 14, 16-bit quantization entries), with 8-bit
  SOF0 and SOF1 through the same encoder as the control. A decoded sample
  must be within one of T.81's reconstruction of the coefficients in double
  precision (A.3.3), and no more than 6% of them one away, IEEE 1180's
  figure for an inverse DCT (measured: 1.1% at 8 bits and 3.4% at 12). Each
  was seen to fail on a planted decoder defect: the sign extension of
  categories above 12, two zigzag entries swapped, and DC predictions not
  reset at a restart.
- **Arithmetic-coded frames written by T.81 itself**, in
  `tests/codec/test_jpeg_arith_spec.cpp`: the Annex D coder with the F.1.4
  and H.1.2.3 models, for SOF9 at 8 and 12 bits (conditioning tables with
  other L, U and Kx than the defaults, restart intervals, one and three
  components, interleaved and not) against the reconstruction above, and
  SOF11 at precisions 2, 8, 12 and 16, every predictor, point transforms,
  restart intervals, one and three components, which must decode exactly
  (measured: 1.7% of the DCT samples one away). The coder is calibrated
  before it is used: it reproduces the code string T.81 prints for its own
  test sequence (K.4.1), and the same models, run as a decoder, read files
  other encoders wrote - the reference codec's SOF11 files decode to its
  decodes exactly and code back to its bytes, and libjpeg-turbo's SOF9
  files decode to coefficients this library's decode reconstructs exactly
  and code back to its bytes. The magnitude contexts of a lossless
  difference start at X1_Context(Db), which H.1.2.3.2 sets at 100 when the
  difference above is zero or small and at 129 when it is large (positive
  or negative); this library and the test take exactly that (the reference
  codec's files cannot tell it from 129 for any nonzero Db, and the fixtures
  here can). Each part was seen to fail on a planted decoder defect: the Kx
  boundary moved, one Qe value changed, and the lossless magnitude contexts
  chosen on a nonzero difference above.
- **Hierarchical sequences written by T.81 itself**, in
  `tests/codec/test_jpeg_hier_spec.cpp`, with the two coders above: a DHP
  segment (B.3.2), non-differential frames SOF1, SOF2, SOF3, SOF9, SOF10 and
  SOF11, every differential frame (SOF5, SOF6, SOF7, SOF13, SOF14, SOF15,
  progressive ones as spectral bands), EXP asking for both expansions, for
  either alone, and for none (a frame refining at the same resolution,
  B.3.3), 8, 12 and 16 bits, gray and three components (4:4:4, 2x2 and 2x1
  first components), a frame of one component of three, restart intervals,
  point transforms in differential lossless frames, and Table J.2's AC
  category 15. The expected components are T.81's, computed in the test
  (A.3.3 in double precision; A.3.1's clamp of a non-differential frame;
  J.2.3's differential models; J.1.1.2's expansion; the modulo of J.2.1 at
  16 bits), within one per DCT frame in the sequence and exact for lossless
  sequences and for a DC-only base whose transform any decoder computes
  exactly - which is what pins the clamp and the 16-bit modulo, and that
  `jpeg_hierarchical_unclamped` gives the other reading of the same file.
  Seen to fail: the parent of the clamp (every DCT sequence and the DC-only
  base) and of the per-sum modulo (the 16-bit sequence), and the writer's
  base reconstructed unclamped. **What is not covered without T.83:** its
  compliance bitstreams and their decodes (the conformance test data of
  T.83's three diskettes), so no file another encoder wrote to the
  compliance rules is decoded here except the ISO reference codec's; and
  whatever T.83 says that T.81 does not - in particular how a sum outside
  0..2^P - 1 between frames below 16 bits is represented, which is read here
  as signed (above), and the accuracy a compliant hierarchical decoder must
  reach, for which the per-frame IEEE 1180 tolerance above stands in.

Each oracle has a reach, and past it the tests say so rather than
pretending.  libjpeg cannot read a frame of more than four components back
(`jdmarker.c` `get_sos` matches a scan's Cs against only the first
MAX_COMPS_IN_SCAN of them), so the wide-frame fixtures are spliced from
grayscale files it did write, with its decode of each kept as the expected
plane.  The reference codec is the only other implementation of Annex J here;
it reads every form this encoder writes, and its lossless hierarchical decode
differs from the original at two samples of 984, by one each, where ours is
exact - J.1.1.2 says of the expansion that "the division indicates
truncation, not rounding", which is what both halves of this codec do, so
that difference is recorded rather than matched.  A lossless pyramid needs no
oracle at all: lossless is a claim about the pixels, and the test asserts
equality with the original.

Where nothing can check a case, the tests say so rather than pretending: a subsampled lossless frame has no correct writer anywhere (libjpeg-turbo declines to subsample a lossless frame; the reference codec's own round trip through one is off by 215 of 255), so those fixtures assert memory safety and dimensions only. **Official reference software:** ISO/IEC 10918-7:2023 (ITU-T T.873) specifies the JPEG 1 reference software; it is not freely distributed (ISO/ITU purchase). See `tests/data/jpeg/README.md` for oracle options. **Fuzzing.** Ten libFuzzer harnesses — load and encode for PNG, JPEG, BMP, GIF and TIFF — each keep a seed corpus under `tests/fuzz/corpus/<name>/`, built with ASan and UBSan. Only `*.seed` files are tracked; campaign units are gitignored. Errors are returned as `GIMG_ERR_FORMAT`, `GIMG_ERR_CORRUPT` or `GIMG_ERR_LIMIT`, never a crash. The sanitizer test build passes `-fno-sanitize-recover=undefined`, so undefined behavior fails the run instead of printing a line into a log: a signed-overflow shift in the EXIF reader had been reported by all four harnesses at once and gone unacted upon precisely because nothing failed. **Previously recorded deviations, both now gone:** progressive AC scans were written with Ns>1, which G.1.2.2 forbids — they are written one component per scan and libjpeg reads them; and the SOS parameters Ss/Se/Ah/Al were read without being checked, so a file could name a spectral band running backwards and steer the entropy decoder with it — they are validated on load against B.2.3, with the lossless reading of those same fields (H.1: Ss is the predictor, Se is zero, Al the point transform) handled separately.

## Compliance checklist

Short reference for supported markers, precision, entropy, and limitations. Update when adding or restricting features.

| Area | Supported | Rejected / limitation |
|------|------------|-------------------------|
| **Frame (SOF)** | All fourteen of Table B.1: SOF0 (8-bit only), SOF1/SOF2 (8/12-bit), SOF3 (lossless, P=2–16, read **and written**), SOF5–SOF7 (differential, in a hierarchical sequence), and the arithmetic counterpart of each — SOF9, SOF10, SOF11, SOF13–SOF15. Nf 1–255, read and written | SOF0 with P≠8 → GIMG_ERR_FORMAT; a DCT-based SOF with P=16 → GIMG_ERR_UNSUPPORTED (Table B.2 allows 16 only in a lossless frame) |
| **SOS (lossless)** | Ss = predictor selection 1–7 (T.81 H.1, Table H.1); Se = 0; Ah = 0; Al = point transform | predictor outside 1–7, Se≠0, Ah≠0, or Al ≥ precision → GIMG_ERR_FORMAT |
| **DAC** | Parsed; conditioning applied per T.81 B.2.4.3, including between scans; a segment of no entries (La = 2, which the ISO reference codec writes between scans and libjpeg reads) defines nothing | Tc>1, Tb>3, DC L>U, or AC Kx outside 1..63 → GIMG_ERR_FORMAT |
| **Entropy** | Huffman (Annex F, DHT) and adaptive binary arithmetic (Annex D, DAC), both read and written, for every process including lossless (SOF11) and hierarchical | — |
| **DHT** | T.81 B.2.4.2: Tc/Th + 16 bit counts + value bytes; value bytes = sum of counts | Tc above 1, Th above 3, or a segment shorter than the table it declares → GIMG_ERR_FORMAT (until 2026-12-01 the segment was read up to there without a word); bytes after the last table, too few to start one, are damage that is passed over |
| **DRI/RST** | Restart interval, RST0–RST7 within scan data; DRI may be redefined between scans (B.2.4.4) | A DRI whose payload is not 2 bytes → GIMG_ERR_FORMAT, between scans as anywhere (until 2026-12-01 an empty one there was passed over). A segment between scans is held to `max_chunk_size` like any other |
| **Scan arrangement** | Interleaved (A.2.2) and one non-interleaved scan per component (A.2.3), read and written, for sequential, progressive, lossless and hierarchical frames. Write with `GIMG_Save_Options.jpeg_non_interleaved`; a frame of more than four components is split whether asked or not, because B.2.3 caps Ns at 4 | Refused together with `jpeg_progressive` (Annex G has its own scan script), a lossless frame, or `jpeg_hierarchical_levels` |
| **Hierarchical (Annex J)** | DHP, EXP, differential frames; sequential, progressive and lossless sequences, Huffman and arithmetic, **read and written** (`jpeg_hierarchical_levels`, with `jpeg_progressive` or `jpeg_lossless_predictor` choosing the process as B.3.1 requires of every frame alike). A lossless pyramid reconstructs the original bit for bit. One, three and four components, so a CMYK pyramid too | `jpeg_precision` other than 8: a pyramid’s reconstruction is built at 8 bits → GIMG_ERR_UNSUPPORTED. More than four components → GIMG_ERR_UNSUPPORTED: every frame would have to be split (B.2.3), and there is no other implementation of Annex J to check a wide sequence against — libjpeg has no hierarchical mode and the reference codec does not take one this wide, so a round trip through this library alone could not tell a private misreading from a correct one |
| **Progressive scan work** | Each progressive scan is checked against the earlier scans of the same component (G.1.1.1.2): a coefficient is sent once (Ah = 0), then refined with Ah equal to the Al it was last left at. A frame has at most 64 scans per component (a three-component frame, 192), because every scan is a full pass over the image. The bound clears libjpeg's and mozjpeg's default scripts several times over | A repeated or overlapping band, or a refinement that does not follow its first scan → GIMG_ERR_FORMAT; more scans than the bound → GIMG_ERR_LIMIT. The bound is built in, not a `GIMG_Limits` field |
| **DNL** | After first scan only; must match SOF height if SOF height ≠ 0; **supplies the height when SOF gives Y = 0** (B.2.2, B.2.5) | DNL before first scan → GIMG_ERR_FORMAT; DNL height ≠ SOF height → GIMG_ERR_FORMAT; save never emits DNL |
| **Precision** | 8 (baseline), 8/12 (SOF1), 8/12 (SOF2) — T.81 Table B.2 allows no other value in a DCT frame; 2–16 in a lossless frame | SOF0 with 12-bit → GIMG_ERR_FORMAT; P=16 in a DCT frame → GIMG_ERR_UNSUPPORTED (16-bit belongs to lossless SOF3 only) |
| **Color** | Grayscale; YCbCr or RGB (3 components); CMYK or YCCK (4 components, 8- and 12-bit, every process), read **and written**; any other count as GIMG_CHANNEL_UNKNOWN; every H/V sampling factor 1–4 that A.2.2's MCU limit allows | `jpeg_cmyk_transform` other than 0 or 2 → GIMG_ERR_INVALID, whatever the raster and the format (see [API options, "Every option value is one its field defines"](../api-options.md)) |
| **APP/COM** | APP0 (JFIF/JFXX), APP1 (EXIF/XMP), APP2 (ICC), APP13/14, COM, unknown APP round-trip | — |
| **Abbreviated formats (B.4)** | Both, read and written: a table-specification stream (`gimg_jpeg_tables_load`, `GIMG_Save_Options.jpeg_abbreviated = 2`) and an image with no tables (`GIMG_Load_Options.jpeg_tables`, `jpeg_abbreviated = 1`). Checked both ways against libjpeg-turbo, which implements them natively | Refused with `jpeg_hierarchical_levels` (its frames carry their own tables, B.3.1) and with a lossless frame (its Huffman table is generated from the coefficients it codes) |

## Edge cases and test coverage

Short list of dimension/stream edge cases; update when adding tests. See `image/tasks/image-phase-2.3-jpeg-quality-maintainability.md` task 2.3.3.3.

| Edge case | Covered by |
|-----------|------------|
| **1×1** | SaveRgb1x1ThenLoadDecode (encode→load→decode round-trip) |
| **8×8** | make_minimal_jpeg (SOF0 8×8), baseline_8x8_gray fixtures, ProgressiveMinimalDimensions8x8And16x16, DecodeMinimalJpegReturnsError |
| **16×16** | baseline_16x16_ycbcr fixtures, ProgressiveMinimalDimensions8x8And16x16 |
| **Non-MCU width/height** | Supported; dimensions in SOF; decode uses padded MCUs; no dedicated “non-MCU” fixture (same as 8×8 / 16×16 for minimal) |
| **Restart interval 1** | SmallRestartIntervalsChangeNothingButWhereTheCoderResets — intervals 0, 1, 2 and 3 across subsampling × progressive × arithmetic × non-interleaved, each asserted to put RST markers in the file and to decode to the same pixels as no interval at all. Also DRI=4 and 8 (make_minimal_jpeg_with_dri, EncodeRestartIntervalThenLoadDecodeAndLibjpegOracle, ProgressiveWithRestartIntervalRoundTrip), and 54 combinations of interval 1–3 checked byte-exactly against libjpeg-turbo while this was written |
| **Empty / minimal scan** | make_minimal_jpeg (minimal scan data), make_minimal_progressive_jpeg; DecodeMinimalJpegReturnsError (decode fails on empty scan) |
| **DNL-only height** | `dnl_zero_height.jpg` + DnlSuppliesAHeightTheFrameHeaderLeftAtZero. libjpeg refuses such a file outright, so the reference is its decode of `dnl_stated_height.jpg` (the same image with the height in the SOF); the ISO reference codec, which does implement DNL, reads the zero-height one and agrees |
| **DNL after first scan** | make_minimal_jpeg_with_dnl_after_scan (DNL matches SOF 8); LoadJpegWithDnlMismatchFails, LoadJpegDnlBeforeScanFails (negative) |
| **RST in scan** | make_minimal_jpeg_with_rst_in_scan (RST5), LoadJpegWithRstInScanSucceeds |

## What a decode or a load recovers from

Where a file is damaged in one of the ways below the decoder or the loader
goes on, and says so: a decode appends a `GIMG_DIAG_WARNING` to
`GIMG_Decode_Options.diagnostics` for each recovery, and under
`GIMG_Decode_Options.strict` refuses it with one `GIMG_DIAG_ERROR` instead and
the result its `cause` names; a load appends its warnings to the diagnostics
passed to `gimg_doc_load()`, and under `GIMG_Load_Options.strict` is refused
the same way, at its first damage or its first recovery when there is none
(see [API options, "What a decode or a load recovers from"](../api-options.md)). Every decode recovery is damage
(`GIMG_ERR_CORRUPT`). At load, a thumbnail in a form this library does not
read is valid content the model cannot hold
(`GIMG_DIAG_CAUSE_UNREPRESENTABLE`, `GIMG_ERR_UNSUPPORTED`), and extended XMP past the built-in size guard is
left out for the default of `max_metadata_size` (`GIMG_DIAG_CAUSE_LIMIT`,
`GIMG_ERR_LIMIT`); the rest is damage. The
pixels are the same whether diagnostics are asked for or not. `codec_name` is
`"jpeg"`, `item_index` is 0 for the image and a thumbnail's own index for a
thumbnail, and
`part_index` is the scan, numbered from 0 in the order the file's SOS segments
come (across every frame of a hierarchical sequence). `chunk_or_tag_id` is the
marker's second byte.

| Recovery | When | Marker | Offset |
|---|---|---|---|
| The entropy-coded data of a scan ends inside the scan's last block; the rest of that block is zero (sequential and progressive Huffman scans, including the length of an EOB run in a refinement scan, which used to refuse the scan) | decode | `0xDA` | the marker that ends the scan's data |
| Huffman-coded data is left after a scan's last block, past the padding of its last byte (B.1.1.5); it is not decoded (sequential, progressive, lossless and hierarchical scans) | decode | `0xDA` | where the data left over starts |
| Arithmetic-coded data is left after a scan's last decision: a nonzero byte, or a marker, after the first byte the decoder never read (all four kinds of scan; see below for why the first is not counted) | decode | `0xDA` | where the unread data starts |
| With `jpeg_zero_fill_truncated_scans`, a scan's data runs out, or holds a bit pattern no code matches, and is decoded as zero bits (one warning per scan) | decode | `0xDA` | the marker that ends the scan's data, or where the pattern is |
| A restart marker is missing where a restart interval ends; decoding goes on, and a later one is taken where it turns up | decode | `0xD0` | where the marker should have been |
| A restart marker is out of turn (B.2.1 numbers them 0 to 7 in order); it is taken as the next interval's | decode | `0xD0` | the marker |
| A scan reads Huffman table 0 or 1 that no DHT defined before it, and T.81 Annex K's is used by class and number: DC table 0 Table K.3, DC 1 Table K.4, AC 0 Table K.5, AC 1 Table K.6 ("a scan reads AC Huffman table 1 and no DHT defined one before it (T.81 B.2.3); T.81 Annex K's Table K.6 (chrominance AC), the motion-JPEG convention, was used"). T.81 gives Huffman tables no default (4.8), calls the result unpredictable (B.2.4.2) and has a scan's tables installed before it (B.2.3), so the stream is incomplete: damage, reported once per table per scan. This is the motion-JPEG convention, whose frames carry no DHT at all. A DHT that defines the table only after the scan is not used for that scan (a definition serves the scans after it, B.2.4.2). Every Huffman frame: one scan or several, 8 or 12 bits, hierarchical, progressive and lossless. A table a scan does not read - the AC table a progressive DC scan names, the DC table an AC scan or a DC refinement names - is neither wanted nor reported. What other decoders do, each asked as a black box on files built byte by byte: libjpeg-turbo's djpeg (2.1.5 and 3.0.4) reads a sequential DCT frame so, to the same samples, with or without the late DHT, and refuses a progressive or lossless one; libavcodec 7.1.5 reads every frame so, lossless included; Go 1.27 `image/jpeg` and image-rs `jpeg-decoder` 0.3.2 refuse both forms; stb_image reads the file as if it had no table. None of them uses the later definition. A refusal is not a reading | decode | `0xC4` | the scan's data |
| A scan reads Huffman table 2 or 3 that no DHT defined before it, and one after it in the same frame does; that definition is used (the last; "a scan reads an AC Huffman table that no DHT defined before it (T.81 B.2.3 has it installed by then); the definition after it was used"). Damage. No convention gives these numbers a table, none of the decoders above reads such a file with either, and where no definition follows the scan is refused. "In the same frame": a table segment ahead of a frame header is that frame's (B.2.1), so in a hierarchical sequence (B.3.1) a later frame's table is none of an earlier frame's, and the earlier scan is refused; in the last or only frame a DHT before EOI counts. A table installed before the scan and defined again after it is read as installed (B.2.4.2), with nothing said | decode | `0xC4` | the scan's data |
| A component's first scan finds no table in its quantization destination, and a DQT later in the same frame defines one; the last such definition is used ("a scan dequantizes with a quantization table that no DQT defined before it (T.81 B.2.2 has it installed by then); the definition after it was used"). B.2.4.1 calls the result of a table never defined "unpredictable". stb_image and Go's image/jpeg read the later one; djpeg, Pillow, ImageMagick and image-rs jpeg-decoder refuse the file (strict here), and libavcodec's picture is neither. In a hierarchical sequence a DQT behind a frame that another follows is the next frame's. With no definition at all the decode is refused. Damage, once per frame | decode | `0xDB` | the component's first scan's data |
| A quantization destination's table changes between two scans of one component (a progressive frame; B.2.2, and B.2.4: "shall not be altered between progressive DCT scans of a given component"). The table of the component's first scan is used, as libjpeg reads it; `jpeg_requantized` = `GIMG_JPEG_REQUANTIZED_LAST` takes the last scan's, as stb_image, Go's image/jpeg and image-rs jpeg-decoder do; `GIMG_JPEG_REQUANTIZED_PER_SCAN` dequantizes what each scan codes of a coefficient (its first bits, or a refinement's one) by the table in force at that scan, as libavcodec (ffmpeg 7.1) does: compared on gray, YCbCr (4:4:4, 4:2:2, 4:2:0, 4:4:0, 4:1:1), RGB, CMYK and YCCK Huffman progressive files at 8 and 12 bits, with interleaved DC scans, restart intervals and successive approximation. libavcodec reads neither arithmetic coding nor a hierarchical sequence's differential frames, so for those the rule is this library's alone, applied the same way. The same table defined again changes nothing and is not reported. Damage, once per frame | decode | `0xDB` | the component's first scan's data |
| A quantization table of 16-bit elements (Pq = 1) used in an 8-bit DCT frame (B.2.4.1: "Pq shall be zero for 8 bit sample precision"); it is read as written, as every decoder named above reads it. Damage, once per frame, wherever the DQT stands. Until 2026-12-01 one ahead of the frame header passed without a word and one behind it failed the load | decode | `0xDB` | the component's first scan's data |
| A component of the frame is coded by no scan; it decodes as zero (a sample of 0 in a single-scan frame, a coefficient of 0, so mid-gray, in a multi-scan one) | decode | 0 | 0 |
| A DQT or DHT segment has bytes after its last table, too few to start another; they are ignored ("bytes after a DHT segment's last table were ignored", the same for DQT). djpeg, Pillow, ImageMagick and image-rs jpeg-decoder refuse such a file; libavcodec and Go's image/jpeg read one with a DQT so. Damage | load | `0xC4`, `0xDB` | the segment |
| A DQT segment with no table in it (B.2.4.1 has one or more); it is ignored. djpeg reads past one too. Damage. Until 2026-12-01 it was refused | load | `0xDB` | the segment |
| An EXP segment that no differential frame follows: ahead of a non-differential frame, or after the last frame. It is ignored (B.3.3 applies it to the next frame, "which shall be a differential frame"). Damage. An EXP ahead of a scan header is refused | load | `0xDF`; the frame header's for the first case | the frame header, or `EOI` |
| Bytes that are neither a marker nor fill come between two segments; they are skipped | load | the marker after them | where they start |
| A restart marker or a second SOI outside any scan; it is ignored | load | `0xD0`-`0xD7`, `0xD8` | the marker |
| A JPEG thumbnail (Exif IFD1, JFXX) cannot be read; it is dropped, what its load refused is kept as warnings, and one more says it was dropped | load | 0 | where the thumbnail starts |
| A thumbnail the file holds is not one this reader can take, and is dropped with the same warning: an Exif IFD1 that holds one (it has a Compression, JPEGInterchangeFormat or StripOffsets entry) whose entries the parser calls corrupt (a JPEG or strip past the block, a zero length), an uncompressed one whose strips are shorter than its pixels or overlap, or whose depth (other than 8 or 16, or 16-bit RGB), photometric interpretation (other than 0, 1 or 2), BitsPerSample or size (past 65,536 pixels) is not read here, or a compression none of the three readers takes; a JFIF or JFXX thumbnail whose segment holds fewer bytes than its pixels, of zero size, past the size bound, or of an extension code JFIF 1.02 does not define (until 2026-11-30 also a JFXX 1- or 3-byte one without the JFIF APP0 it follows, which is now read and its place reported). Until 2026-11-29 each of these was dropped silently. An uncompressed YCbCr or planar RGB one is dropped the same way when it cannot be read: a subsampling of 0 or past 4, samples other than three of eight bits, a PlanarConfiguration other than 1 or 2, a strip table of the wrong length, RowsPerStrip not a multiple of the vertical subsampling across several strips, a strip past the block or shorter than its samples. Each is damage (its cause `GIMG_DIAG_CAUSE_DAMAGE`; strict refuses it as `GIMG_ERR_CORRUPT`). Every form Exif 2.3 allows is read (see "Exif thumbnails in TIFF form" below); until 2026-11-30 a YCbCr or planar RGB one was dropped as a valid file the document could not hold (`GIMG_DIAG_CAUSE_UNREPRESENTABLE`), and before that a planar RGB one was read as though it were chunky, its colours wrong and nothing said | load | 0 | the Exif APP1 or the JFIF or JFXX APP0 that holds it |
| The Exif thumbnail is in TIFF TechNote 2's form, IFD1 Compression 7: "the Exif thumbnail is in TIFF TechNote 2's form (IFD1 Compression 7), which Exif 2.3 does not define for a thumbnail; it is read as TechNote 2 has it where it can be". Exif 2.3 4.6.5 defines 1 and 6 for IFD1, so the file is damaged whether or not the thumbnail can then be read; it is said first, and the thumbnail is read where it can be (one strip, joined to its JPEGTables), the reading every reader that takes it gives. One split across several strips is read as TechNote 2 has it: each strip its own JPEG stream (joined to JPEGTables the same way), decoded, and the strips stacked top to bottom; each strip's frame must be as wide as the first and as IFD1's ImageWidth, each but the last as tall as RowsPerStrip, the last no taller, and the sum ImageLength where IFD1 states them ("the image dimensions given in the SOFn marker shall agree with the logical dimensions of that particular strip"), else the thumbnail does not make one picture and is dropped with the warning above, as one whose strip is no stream is. Until 2026-11-30 a split one was not read. A JPEG save writes it as Compression 6 (see "Saving thumbnails"). Until 2026-11-30 it was read without a word. Damage | load | 0 | the Exif APP1 |
| An uncompressed YCbCr Exif thumbnail breaks a rule that leaves it a reading, and is read that way: "the Exif thumbnail breaks a rule of Exif 2.3 or TIFF 6.0 that leaves it a reading (...), and was read that way" - no YCbCrSubSampling, which Table 21 makes mandatory (read as TIFF's default of 2, 2); a subsampling other than Exif's 2, 1 and 2, 2 (1, 2, 3 or 4 in each field, read by section 21's layout); a size that is not a whole number of subsampling units (read padded); a YCbCrPositioning other than 1 or 2 (the reading does not depend on it); YCbCrCoefficients or ReferenceBlackWhite that are not a conversion (their defaults are used, as the TIFF reader uses them). Damage | load | 0 | the Exif APP1 |
| Extended XMP segments that do not make one (each case its own sentence: see [Extended XMP](#jpeg_extended_xmp)); they stay among the unknown APP segments as they came, and no `GIMG_JPEG_RAW_APP1_XMP_EXTENDED` block is made | load | `0xE1` | the main XMP packet's APP1, 0 when there is none |
| The APP2 ICC profile is not one (too short, no `acsp`), is damaged, or is a matrix/TRC profile whose white, colorants or curve are not usable (see [API options, "Color info"](../api-options.md)); it is left out of every decoded raster's colour description and stays in the document's raw APP2 blocks, so a JPEG save writes it back. Until 2026-11 it was attached | load | `0xE2` | the APP2 segment that completed it |
| A JFIF APP0, JFXX APP0 or Exif APP1 out of its place (see "Segment order" above), each its own sentence: "a JFIF APP0 after a segment that is not an APP segment, where JFIF 1.02 puts it directly after SOI; it was read there", the same for "an Exif APP1" ("where Exif 2.3 puts it"), "a JFXX APP0 with no JFIF APP0 before it...", "a JFXX APP0 that does not directly follow the JFIF APP0...", "a JFXX APP0 behind a JFIF APP0 older than version 1.02..."; each is read where it stands. With `jpeg_app_after_scan` = `GIMG_JPEG_APP_AFTER_SCAN_IGNORE`, one after a scan is instead "left out (jpeg_app_after_scan)". Damage | load | `0xE0`, `0xE1` | the segment |
| A second (or later) JFIF APP0 or Exif APP1: "a second JFIF APP0, where JFIF has one; the last is the document's, and each earlier one is kept beside it" (with `jpeg_duplicate_jfif` = `GIMG_JPEG_DUPLICATE_JFIF_FIRST`, "...the first is the document's, and this one is kept beside it"), "a second Exif APP1, where Exif has one; the first is the document's, and this one is kept beside it". Every one is a raw block, the document's first. Damage | load | `0xE0`, `0xE1` | the later segment |
| The Exif directories up to IFD1's entry table cannot be read (IFD0 or IFD1 past the block, or cut short), so whether a thumbnail is there cannot be told: "the Exif directories could not be read, so a thumbnail they hold was not looked for" | load | 0 | the Exif APP1 |

Not recoveries, though reported in the same place: a thumbnail dropped because
**the memory for it was refused** - the copy of an uncompressed Exif one's
strips or of a TechNote 2 one's reassembled stream, the memory stream, load or
decode of a compressed one, its raster, the document's second item, or the
copy of the record of what its decode recovered from, for any of the forms
(Exif compressed, uncompressed or TechNote 2; JFIF; JFXX JPEG, 1 or 3 bytes a
pixel) - says "an embedded thumbnail was dropped: the memory to hold it was
refused", and one whose own load or decode was refused by the load's limits
says "an embedded thumbnail was dropped: it is past the load's limits". A
lenient load goes on without it, with that warning. A strict load fails with
`GIMG_ERR_OOM` or `GIMG_ERR_LIMIT`, that sentence its `GIMG_DIAG_ERROR`, as it
does for any other allocation or limit it runs into: nothing is wrong with the
file, and `GIMG_ERR_CORRUPT`, which strict returned until 2026-11-29, said
there was. (Until 2026-11 every form but the compressed ones dropped such a
thumbnail silently.)

**Exif thumbnails in TIFF form.** Exif 2.3 4.5.8 records an uncompressed
thumbnail as baseline TIFF RGB or as TIFF 6.0 YCbCr, and Table 21 lets either
be chunky or planar. All four are read. YCbCr is read by TIFF 6.0 section 21's
layout - a chunky data unit is the luma of h by v pixels and then one Cb and
one Cr; a planar image has a luma plane and two chroma planes 1/h as wide and
1/v as tall - strip by strip as RowsPerStrip divides it, and converted by the
same function the TIFF reader converts a page with (ReferenceBlackWhite's
expansion of section 20, then the matrix YCbCrCoefficients makes, defaulting to
0.299, 0.587, 0.114, which is Exif's Annex D default and TIFF's). A unit's
chroma is given to each of its pixels: the nearest-sample reconstruction for
both YCbCrPositioning values, which Exif lets a reader follow whatever the
field says, so the reading does not depend on it (an interpolating reader would
place the chroma by it). **Absent ReferenceBlackWhite is taken as the full range,
0, 255, 128, 255, 128, 255.** Exif 2.3 states 0, 255, 0, 128, 0, 128 as its
default for YCbCr, but section 20's expansion of that puts zero chroma at code
0 and no code below it, so no chroma is negative - no green is reachable - and
the 128 a writer gives a gray pixel reads as saturated magenta: it cannot be
what a writer means, and contradicts Annex D's sYCC, whose chroma is centred on
128. libtiff, given the same
directory as a TIFF of its own, reads the full range, and so does the TIFF
reader here: every reader that decodes these reads the full range, and none
takes Exif's printed default, so no option offers that reading - it would
read every such thumbnail as no writer means it and no other reader gives it. A ReferenceBlackWhite the file states is used as it states it,
that one included. No other reader decodes these forms from a JPEG (ExifTool
extracts compressed thumbnails only, and its `-validate` objects to any
uncompressed thumbnail in a JPEG, which Exif 2.3's Table 3 calls possible), so
the tests compute the expected pixels from the specification; libtiff reads
the same directories to the same pixels with the full range, and within two
codes of them with headroom, rounding each expanded value first where section
20 does not.

**Every thumbnail is an item.** A JPEG may hold several: Exif's IFD1
thumbnail, the JFIF APP0's own, and one in each JFXX APP0 (JFIF 1.02 allows any
number of JFXX segments behind the JFIF APP0, each with a thumbnail - a JPEG,
a palette and one byte a pixel, or three bytes a pixel), and Exif's beside the
JFIF ones breaks neither specification. Each one read becomes an item of its
own, a `GIMG_ITEM_THUMBNAIL` of item 0, in this order: Exif's (item 1, the one
a JPEG save writes into IFD1), then JFIF's, then the JFXX ones as the file
gives them - the order ExifTool lists them in. A strict load takes such a file
and says nothing. Every JFXX segment is kept, in file order, as a raw block of
its own (`gimg_meta_raw_get()` gives the first, `gimg_meta_raw_count()` and
`gimg_meta_raw_get_at()` each in turn), and a JPEG save writes each
again. Until 2026-11-30 the document held one thumbnail, the first of Exif's,
JFIF's and JFXX's; one behind it was left out with a warning ("an embedded
thumbnail was left out: the document holds one...") that a strict load refused
as `GIMG_ERR_UNSUPPORTED`, and a later JFXX segment replaced the one before it,
so a file of two lost the first altogether.

**Saving thumbnails.** Each thumbnail item of a loaded JPEG is named by the
segment it came in - Exif's APP1, the JFIF APP0, a JFXX APP0 - and a JPEG save
writes it there again:

- **Untouched, as it came.** An item that still holds the raster the
  segment's bytes hold has those bytes written: each JFIF and JFXX segment
  byte for byte (the JFIF density is the document's either way), and the Exif
  APP1 as the metadata policy has it, its IFD1 thumbnail not re-encoded. An
  explicit `exif_thumbnail_format` or `exif_thumbnail_quality` asks for the
  Exif one to be re-encoded. The one exception is below.
- **TIFF TechNote 2 thumbnails become Exif's JPEG.** An IFD1 that says
  Compression 7 is not written back, even untouched: Exif 2.3 does not define
  the value, and the writer writes none Exif does not define. It is written
  as Exif's JPEG, Compression 6, with JPEGInterchangeFormat and its length,
  and IFD1's resolution kept. It is made one complete JPEG interchange
  stream - every table its scans read in it, from SOI to EOI - from its own
  data, without re-encoding, where that can be done:
  - a strip that is one already is pointed at as it is;
  - a strip that is abbreviated is joined to JPEGTables as a reader joins
    them (SOI, the tables, the frame and the scan);
  - the Huffman tables the decoder read each scan with, where the stream left
    them to a reader, are written into it before that scan, by the decoder's
    own rule (one function decides for both): for table 0 or 1, T.81 Annex
    K's by class and number - Table K.3 for DC 0, K.4 for DC 1, K.5 for AC 0,
    K.6 for AC 1 - and for table 2 or 3 the one the stream defines after the
    scan (see the recoveries above). A baseline thumbnail with no DHT
    at all, the motion-JPEG form, is read and so written (until 2026-11-30 it
    was not read, and was dropped). The stream then states exactly what was
    read and needs no reader's default; libjpeg-turbo's djpeg, which refuses
    such a progressive stream, reads it;
  - a thumbnail split across strips has its strips joined into one frame, a
    restart marker at each seam (TechNote 2 lets a writer join strips that
    way): the first strip's headers with the whole height, a restart interval
    of one strip's MCUs, and each strip's entropy-coded data in turn. This
    needs each strip to be a sequential frame of one scan over every
    component, the same as the others in all but height, with the same
    tables and no restart interval of its own, and each but the last a whole
    number of MCU rows (TechNote 2 requires RowsPerStrip to be a multiple of
    8 times the largest vertical sampling factor).

  No coefficient changes, and the save report says "Thumbnail form changed:
  ... from the same JPEG data, not re-encoded, so no pixel of it changed",
  adding "the Huffman tables it was read with, which its stream left to a
  reader (T.81 Annex K's for tables 0 and 1), were supplied in it" when
  tables were written in, and "its strips were joined into one JPEG stream, a
  restart marker at each seam" for strips. For strips whose color is
  subsampled it says "so no coefficient of it changed" instead, and that a
  decoder that interpolates subsampled color may read the rows beside a seam
  a little differently from the strips read alone: the strips were read
  alone, and the joined frame interpolates across the seam (djpeg's default
  upsampler differs by at most 5 levels in the two rows at each seam, its box
  upsampler not at all). A thumbnail no such stream can be made of (strips of
  a progressive frame, strips whose tables differ) is re-encoded from the
  thumbnail as read, and the report says "... it was re-encoded as Exif's
  JPEG ..."; one there is no raster for either (strips that are no streams,
  or that do not make one picture, so never read) is left out of the Exif,
  and the report says "Items dropped: the Exif thumbnail was in TIFF
  TechNote 2's form ...". ExifTool's `-validate` says OK of each written file
  and objects to the Compression 7 one it came from, and the thumbnail it
  extracts is what IFD1 names; djpeg decodes each, the relabelled ones to the
  very pixels of the JPEG they were cut from and the joined ones to the
  strips' own decodes stacked. Until 2026-11-30 an untouched one went back as
  it came, Compression 7, then (briefly) a stream on a reader's default
  tables was re-encoded and a split one left out.

  A caller's Exif block with no "Exif\0\0" identifier, a bare TIFF
  structure, is written as it is under `GIMG_META_PRESERVE_ALL` and
  `GIMG_META_KEEP_RAW_ONLY` (it is not parsed), except that an IFD1 in it
  that says Compression 7 is rewritten the same way and reported the same
  way; it has no item to re-encode from, so one no stream can be made of is
  left out of it. Until 2026-11-30 such a block went out as it came.
- **Changed, from the raster.** An item given another raster
  (`gimg_item_set_raster()`), or whose raster was written to - a call to
  `gimg_raster_pixels()`, which hands out a writable pointer, or
  `gimg_raster_set_color_info()` - is written from its raster. The library
  cannot see what a writable pointer was used for, so asking for one counts as
  a change; read through `gimg_raster_pixels_const()` to leave a thumbnail as
  it came. Comparing pixels would call a colour change no change. A JFIF one is
  written three bytes a pixel in the JFIF APP0 when it fits (at most 255 by 255,
  65,533 bytes in all), and otherwise as a JPEG in a JFXX segment directly
  behind it, which JFIF 1.02 gives for that; a JFXX one in its own form (a JPEG
  for 0x10; three bytes a pixel, 0x13, for 0x13 and for a palette one, 0x11,
  the same pixels), else in the other; Exif's in the form the options name
  (JPEG by default, or uncompressed: the two forms Exif 2.3 defines for IFD1;
  TIFF TechNote 2's Compression 7 is read, as damage, but never written, and
  `exif_thumbnail_format` = 7 is `GIMG_ERR_INVALID`), its IFD1 rebuilt inside
  the document's own Exif. One no
  form holds - past 65,533 bytes in every form, or in a pixel format none
  takes - is left out and reported ("Items dropped: a thumbnail no JFIF or
  JFXX segment can hold ...", "... a thumbnail Exif's IFD1 cannot hold ...").
- **Removed, out of the file.** When the item is gone (the document shrunk
  past it, or it is no longer a thumbnail of item 0), the JFIF APP0 is written
  without a thumbnail, the JFXX segment is not written, and the Exif loses its
  IFD1. Nothing is reported: the caller removed it.
- **The Exif keeps its tags.** IFD1 is replaced or removed inside the Exif
  the document holds: IFD0, the Exif, GPS and Interoperability IFDs and their
  values stay where they were (a MakerNote's own offsets with them), the bytes
  only the old IFD1 used are cut off where they end the blob and zeroed where
  they do not, and the new IFD1 goes on the end. Until 2026-11-30 a JPEG save
  that wrote a thumbnail built the Exif afresh from the orientation alone, so
  every other tag - the camera, the dates, the exposure, the GPS IFD - was
  dropped from every save of a photograph with a thumbnail, and an untouched
  thumbnail was re-encoded each time; and the JFIF and JFXX segments were
  written as they came whatever had become of their items, so a replaced,
  edited or removed thumbnail was saved as the old one.

A segment no item came from (one a caller attached) is written as it is. A
hand-built document's second item, and one added to a JPEG whose Exif had no
thumbnail, goes into IFD1 (of the document's Exif, or of one made for it when
the document has neither Exif nor an APP0); an item no segment names past
that is reported as dropped. A JFXX segment is written behind a JFIF APP0 of
version 1.02 or later, raised from an older one (JFXX is 1.02's), so the
writer never makes the misplaced JFXX a load reports. A frame written without
a JFIF header (CMYK, YCCK, lossless RGB, a non-color hierarchical sequence)
has no place for a JFIF or JFXX thumbnail: they are left out and reported. A
copy of a document (`gimg_doc_copy()`) carries all of this: its save is the
original's. The writer's output was checked with ExifTool (`-validate`, every
thumbnail listed and extracted) and djpeg; the tests pin each case.

What a thumbnail's own decode recovers from is reported at load, as of its
item and at its place in the file, and again by every decode of that item,
which strict refuses. A thumbnail assembled from the strips IFD1 names has no single
place in the file and is reported at the APP1 segment that holds it.

Not recoveries, and not reported: the zero bytes an arithmetic decoder reads
once a scan's data ends (T.81 D.2.9 makes that part of decoding, and a real
encoder's output relies on it; an arithmetic scan cut short is therefore
indistinguishable from a complete one), an arithmetic decoder's search for the
next restart marker, the first byte and any zero bytes left after an
arithmetic-coded scan's last decision (below), and a TEM marker, which B.1.1.3
leaves for private use.

**What an arithmetic scan's leftovers can and cannot say.** The decoder reads
ahead of its decisions and, past the end of the segment, is fed zero bytes
(D.2.9), so "the decoder stopped before the end" is not on its own evidence of
anything. How far behind the encoder it can be is fixed by Annex D, though.
The encoder emits its k-th byte after 8k + 3 renormalization shifts (D.1.6:
CT starts at 11) and FLUSH (D.1.8) writes two more, the bytes of the final C
register; the decoder primes two bytes (D.2.7) and reads its (2 + j)-th on
shift 8(j - 1) + 1. Both make the same shifts, except that the decoder
renormalizes at the head of a decision and the encoder at its tail, so after
the scan's last decision the decoder is short by that decision's shifts, at
most 15 (A falls no lower than the smallest Qe, 1). Over every phase of the
shift counters that leaves the decoder at most one byte behind what the
encoder wrote. So: one unread byte is not reported, because it may be the
encoder's last; zero bytes are not reported, because a zero the encoder never
wrote decodes the same as the zero the decoder would have been fed; and a
nonzero byte, or a marker, after the first unread byte is data no decision
claims, which is reported. What this cannot see: a single stray byte (it is
indistinguishable from FLUSH's last), and stray data the decoder read into its
lookahead in place of the zeros it would have been fed (it changes the last
decisions' arithmetic rather than being left over). Every arithmetic fixture
here, from libjpeg, Thomas Richter's codec and this library, and every
arithmetic configuration this library writes, reports nothing; the one that
reports data left over is `lossless_arith_subsampled.jpg`, a subsampled
lossless frame its own encoder's decoder does not read back, whose MCUs as
A.2.2 and H.1.1 define them use less data than was written
(`tests/codec/test_arith_leftover.cpp`).

Refused rather than recovered: a scan that runs out anywhere but inside its
last block (unless `jpeg_zero_fill_truncated_scans` is set), a scan with no
data, a file that ends before its EOI, a lossless scan that runs out inside a
difference (this used to decode the last sample of a cut scan to a wrong value
with `GIMG_OK`), and a marker segment inside scan data whose length is below
two (which used to be read as the start of another segment).

`jpeg_zero_fill_truncated_scans` replaces the environment variable
`GIMG_JPEG_RECOVER_STUFF_ZERO`, which the decoder no longer reads; it also
no longer writes a line to standard error when it fills.

## Decode cost

A small file can ask for a great deal of decoding.  This is what bounds it, and what does not, counted as 8x8 blocks the entropy decoders visit (a visit counts even when the block is skipped inside an end-of-band run), so the figures are facts about the file and not about a host.  A lossless frame has no blocks: its decoder reads one difference per sample, as a DCT decoder reads one per coefficient, so every 64 samples a lossless scan decodes count as one block, rounded up per scan.  Every process is counted - sequential, progressive, lossless and hierarchical, at every precision each allows, with either entropy coder - and the tests that state these figures build one file of each kind and check both the count and the rule below that holds that kind.  Times are from a release build at -O1 on a 32-thread x86-64 host.

What holds each kind to its pass:

- **Sequential and lossless frames** (any precision, either coder): each component is coded once (T.81 A.2.3); a scan that codes a component an earlier scan coded is `GIMG_ERR_FORMAT` at load.  So the work is one pass over each component, whatever the file's size.
- **Progressive frames** (8 or 12 bits, either coder): at most 64 scans per component, no band sent twice; past that, `GIMG_ERR_LIMIT` at load (the third row below).
- **Hierarchical sequences** (frames of any process): the frames' summed area (the second row below).
- **Every kind**: one pass covers at most `max_decoded_pixels` pixels, and a frame whose working set (pixels times components times the bytes a sample takes in the decoder's buffers: one for an 8-bit frame of one interleaved scan, four for every other single frame, eight for a hierarchical sequence) passes `max_memory` is refused at load.  That is the check that stops a lossless frame of 255 components, a few hundred bytes long, from asking for gigabytes of planes.

| Case | Worst case | Rule |
|------|------------|------|
| **Arithmetic scan with no entropy data** | One pass over the frame: 4.2 million blocks and 0.48 s at 16384 x 16384 (2^28 pixels, eight times the default `max_decoded_pixels`), from a 96-byte file | None beyond the pass. T.81 D.2.9 has the decoder read zeros once the data ends, and that is what a real encoder's flat frame decodes from: this library's writer puts **3 bytes** of entropy data behind a flat 4096 x 4096 or 8192 x 8192 gray frame (47 to 50 for one differing pixel), so a floor on entropy bytes per MCU would refuse the writer's own output. The cost is bounded by the pixel and memory limits, as for any frame |
| **Hierarchical frames** | Before: each of the 32 frames the count allows could be as large as the image DHP declares, so 822 bytes made 32 passes (2.1 million blocks, 0.26 s at 2048 x 2048). Now at most 8 | The frames' areas, in blocks of every component, must add up to at most 8 times the image DHP declares, plus one block per component for each of the 32 frames the sequence may hold, else `GIMG_ERR_LIMIT` at load. A pyramid sums to 4/3 of its top frame at any depth; 8 leaves six more full-size frames of refinement |
| **Progressive scans that are cheap each** | At most 64 visits per block of the image per component: 63 Huffman scans of one end-of-band run each cost 16.5 million visits (200 ms) at 4096 x 4096 from 2.3 kB; 64 arithmetic scans of no data, 16.8 million (130 ms). At the default limits (2^25 pixels, and pixels times components at most 2^29, which the loader's working-set check against `max_memory` enforces for a progressive frame) that is at most 2^29 visits, several seconds, against a fraction of that for one pass | No further cap. A legal frame already has at most 64 scans per component (1024 in all) and scans may not repeat or overlap a band, so the existing scan bound is the work bound; a visit cap tighter than it would refuse the 64 one-coefficient scans a script may legally use |

## Not implemented

Nothing of T.81 is known to be missing. What is bounded rather than absent, and why: a DCT frame is written at 8 or 12 bits, which is all Table B.2 allows; a hierarchical sequence is built at 8 (its reconstruction would need its own pass at 12) and at up to four components (see the checklist — no oracle exists for a wider one, and a self-consistent round trip is not evidence). A lossless frame writes any precision from 2 to 16 and any component count.

Frames of every size T.81 allows are read and written: X and Y are sixteen bits (B.2.2), so up to 65535 a side, through every process. A raster wider or taller than that is refused by the writer with `GIMG_ERR_UNSUPPORTED` and an error in the save report saying why. (Both directions used to stop at 32768, a cap of this library's own that nothing in the decoder or encoder needed: the reader returned `GIMG_ERR_LIMIT` whatever the caller's limits said, and the writer refused a 65535-wide raster of any process with `GIMG_ERR_UNSUPPORTED` and no reason.) One bound of this library's own remains, and the caller's limits set it: a frame whose working set - pixels times components times the bytes a sample takes in the decoder's buffers - is more than `max_memory` is refused at load.

---

Back to [Format and specification references](formats.md).
