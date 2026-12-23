@page format_png PNG and APNG
<a id="md_documentation_2formats_2png"></a>
<a id="md_libs_2image_2documentation_2formats_2png"></a>

# PNG and APNG

What this codec implements of ISO/IEC 15948 and of the APNG extension, where
it is deliberately stricter than libpng, and how each claim was checked. The
library's format index is the
[format and specification references](formats.md).

## Normative references

- **Specification:** ISO/IEC 15948:2004 (PNG — Portable Network Graphics), and the PNG Specification (W3C Recommendation 10 Nov 2003) at <https://www.w3.org/TR/PNG/>.
- **Data representation (image layout, filtering, interlace):** <https://www.w3.org/TR/PNG-DataRep.html>
- **Filter algorithms (None, Sub, Up, Average, Paeth):** <https://www.w3.org/TR/PNG-Filters.html>
- **Interlaced data order (Adam7):** W3C §2.6 — <https://www.w3.org/TR/PNG-DataRep.html#DR.Interlaced-data-order>
- **APNG:** APNG extension (animated PNG); see <https://wiki.mozilla.org/APNG_Specification> and common implementations.

The PNG codec uses the document/codec allocator for all codec-owned
allocations, including chunk reading when a temporary buffer is needed for a
large payload.

## Parts implemented

- **Chunk layout and CRC:** Signature (5.2), chunk structure — 4-byte length (big-endian), 4-byte type, payload, 4-byte CRC (5.3). CRC-32 over type+payload per PNG spec.
- **Chunk ordering:** Critical and ancillary chunk order per spec (5.6, Table 5.3): IHDR first; PLTE (and tRNS if present) before IDAT for palette images; IDAT contiguous; IEND last. What the loader does with a chunk repeated or out of that order is under "Chunks repeated or out of order". On save, preserved ancillary chunks are written before PLTE, which is where Table 5.3 requires cHRM, gAMA, iCCP, sBIT, sRGB, cICP, mDCV and cLLI and where it permits pHYs, sPLT, eXIf and the text and time chunks - except bKGD and hIST, which Table 5.3 places *after* PLTE and which are therefore held back until it has been written. An unknown safe-to-copy chunk that came after IDAT is written after the last IDAT and fdAT, before IEND (14.2: an editor does not move one across IDAT); until 2026-11-30 it was moved before IDAT.
- **Critical chunks:** IHDR (11.2.1), PLTE (11.2.2), IDAT (11.2.4), IEND (11.2.5). For palette images, PLTE (and optional tRNS) must appear before IDAT.
- **Ancillary chunks:** tEXt, zTXt, iTXt, iCCP, sRGB, gAMA, cHRM, eXIf, and others as raw or typed per spec (11.3).
- **Color chunk policy:** PNG Third Edition 4.3 Table 1 ranks the color chunks **cICP (1), iCCP (2), sRGB (3), cHRM and gAMA (4)**: of the ones a file carries, the highest-ranked chunk the decoder understands is the image's color description and the rest are ignored (11.3.2: each is "ignored unless it is the highest-precedence color chunk understood by the decoder"), whatever order they come in. A chunk that is not understood - an iCCP whose compression method is not 0, that does not inflate or is not a profile; a cICP with a matrix other than identity, a range flag past 1, or a narrow range - is reported (a strict decode refuses it: as damage, except that a narrow range is valid and only not decoded here, `GIMG_ERR_UNSUPPORTED`) and the next one down speaks. The chosen chunk is applied to `GCOL_Color_Info`; iCCP bytes are stored for round-trip in ancillary and (when chosen) the decompressed profile is attached to the decoded raster. Until 2026-11-30 sRGB outranked iCCP, so a file carrying both was read as sRGB whatever its profile said, and a cICP or iCCP that could not be read left the image without a description. `GIMG_Decode_Options.png_srgb_chrm_gama` = `GIMG_PNG_SRGB_CHRM_GAMA_APPLY` gives ImageMagick's reading of an sRGB chunk beside cHRM or gAMA (see below).
- **Filtering and interlace:** Filter types (None, Sub, Up, Average, Paeth) per [PNG-Filters](https://www.w3.org/TR/PNG-Filters.html); Adam7 interlace (seven passes) per [Interlaced data order](https://www.w3.org/TR/PNG-DataRep.html#DR.Interlaced-data-order).
- **pHYs** (11.3.4.3): a density in pixels per meter arrives as a DPI through `gimg_meta_common_dpi()`; unit specifier 0, which states a pixel aspect ratio and no physical size, arrives through `gimg_doc_pixel_aspect_ratio()`. That second case used to be dropped, which lost the only thing such a chunk says.
- **bKGD** (11.3.4.1): the colour a viewer is told to put behind the image, reported through `gimg_doc_background_color()` - the same accessor GIF's Background Color Index arrives through. See "The background colour" below; it is reported, never painted.
- **HDR metadata** (11.3.2.7, 11.3.2.8): mDCV and cLLI. Neither is interpreted; their lengths are checked on read (24 and 8 bytes) and they are written back as the file held them. Both are unsafe to copy by their names, and are copied because the writer knows them (14.2), by every policy that keeps what a file came with. mDCV describes the display the content was mastered on, which no pixel edit changes, so it is copied while the cICP beside it is the file's (see "Color on save"). cLLI states the maximum and frame-average light levels of the image's own pixels, so it is copied only while they are the file's (see "cLLI after an edit"); nothing recomputes it. The writer never makes one up, and never writes mDCV without the cICP 11.3.2.7 requires beside it. See "The draft names mDCv and cLLi" below.
- **APNG:** acTL, fcTL, fdAT; frame timing, dispose (None/Background/Previous), blend (Source/Over) per APNG spec.
- **The static image that is not a frame.** An APNG whose IDAT no fcTL precedes has an image a viewer without APNG shows and the animation does not (4.9.1). It is the document's item after the last frame, of role `GIMG_ITEM_STATIC_IMAGE`, so that the frames are items 0 to N-1 as in any animation; it decodes as a still PNG does, and a save writes it back as IDAT with every frame in fdAT. A gray one beside frames that decode as RGBA is written as RGBA, in the frames' colour type. Until 2026-12-01 it was not an item, and a save wrote frame 0 as IDAT (a one-frame animation as a still PNG of that frame), without a word.
- **A grayscale APNG with alpha.** The extension composes every frame onto an output buffer that starts fully transparent black, and dispose_op BACKGROUND clears to it, whatever the colour type; PNG's form for gray with alpha is colour type 4. So a colour-type-0 animation (without tRNS) whose frames can leave the canvas transparent - the first frame does not cover it, or a frame disposed to the background (or the first, to the previous content) is not drawn over by the next - decodes to RGBA frames whose colour channels are the gray, as image-rs reads it. `GIMG_Decode_Options.png_gray_canvas` = `GIMG_PNG_GRAY_CANVAS_OPAQUE` gives Pillow's reading instead, a GRAY8 or GRAY16 canvas where those pixels are opaque black; the two references disagree, so both are offered. An animation whose frames always cover the canvas decodes to GRAY8 or GRAY16 either way, as before. Until 2026-11-30 the opaque canvas was the only reading.
- **One colour type for every frame on save.** One IHDR and one tRNS govern an APNG, so the writer chooses them from every frame and not frame 0 alone: frames that arrived as grayscale stay grayscale (colour type 0, with a tRNS when one transparent gray holds all their transparency and no opaque pixel has it) or become gray with alpha (colour type 4); frames that arrived as gray with alpha stay 4 while they are gray; truecolour stays 2 under the same tRNS rule; anything else is 6. The rule is the same for a still image. Until 2026-11-30 frame 0 decided: a later frame's transparency was written as opaque under frame 0's tRNS-less IHDR, a later frame that needed another colour type refused the save, a grayscale frame with partial alpha went to 6, and a frame that arrived as colour type 4 stayed 4 after gaining colour, which wrote its red channel as the gray. acTL's `num_plays` is reported through `gimg_doc_loop_count()`, the same document-level accessor GIF's NETSCAPE2.0 count uses: 0 means forever, and a still PNG has no acTL and so declares nothing at all. Saving takes the count from the document, so a PNG round trip preserves it and a count carried in from a GIF is written too. It used to come from the loaded PNG's own state instead, which made `gimg_doc_set_loop_count()` a no-op that reported success on an APNG and wrote zero on anything else. Nothing falls back to that state now: the loader put the acTL's value in the document, so a document that declares none is one a caller cleared on purpose. Unlike GIF, APNG cannot say "no count" - acTL is what makes a PNG an APNG and always carries a `num_plays` - so a document declaring none is written as 0, the format's own word for forever. `num_plays` is a PNG four-byte unsigned integer (11.3.6.1), so a count above 2147483647 is written as 2147483647.
- **APNG decode cost:** a frame is drawn on the canvas the frames before it left, so decoding frame *N* used to decode frames 0 to *N*-1 first and walking an *N*-frame file cost N(N+1)/2 frame decodes. The document keeps two kinds of canvas, in a cache shared with the GIF and animated WebP decoders. The *head* is the canvas as it stood after the last frame decoded (and, when that frame disposes to the previous content, the rectangle it saved), and a decode of any frame at or after that point starts there, so a forward walk draws one frame a decode; frame 0 always replaces it, so a looping player's second pass is as cheap as its first, and otherwise it only moves forward. *Checkpoints* are the canvases that are the input to frames k, 2k, 3k, ..., with k = ceil(sqrt(N)) (fewer than sqrt(N) of them), each with the rectangle saved by the frame before it when that frame disposes to the previous content; a decode takes each one it draws through and starts from the later of the head and the checkpoint at or below its frame, so once that checkpoint exists no decode draws more than k frames, in any order, and a reverse walk costs about N + N(k+1)/2 frame decodes. A forward walk passes through no checkpoint's frame and takes none. What the cache holds is bounded: the head (one canvas, plus one more for the saved rectangle), at most floor((N-1)/k) checkpoints of one or two canvases each, and a log of the frames' recoveries (one `GIMG_Diagnostic` each). Every block is taken through the document's allocator and so under the `max_memory` of the decode that takes it; a checkpoint is taken only when the cap has room for it, the checkpoints (and the window) never hold more than the share of that decode's `max_memory` its `GIMG_Decode_Options.anim_keep` names together (a quarter by default, 1 to 100 percent, or nothing at `GIMG_ANIM_KEEP_NONE`), and a decode that runs out of memory after taking some gives them back and is made again without them, as is the turn to an eXIf orientation made after the decode in the same call, so a checkpoint only ever costs speed: the smallest `max_memory` a cold decode of the last frame of `testAnim_decode_cost`'s 48-frame APNG succeeds under is 4112 bytes with the cache and without, and the test compares the two for an oriented APNG as well. With `GIMG_Decode_Options.anim_backward` = `GIMG_ANIM_BACKWARD_WINDOW` a decode that draws up from a checkpoint also keeps the canvases between it and its frame (the *window*, at most k - 1), so the decodes of a reverse walk after it draw one frame each: about 2N frame draws for the walk instead of N(k+1)/2, for up to twice the checkpoints' memory (`testAnim_decode_cost`: 400 frames, a quarter to a third of the bounded walk's allocation calls). The pixels do not depend on the cache: sequential, reverse, backward-stepping, random and looping orders are compared byte for byte with a cold decode of each frame in `testAnim_decode_cost`, which also counts allocations: a forward walk of 48 frames costs 357 calls against 157 for decoding the last frame cold, and a reverse walk of 100 frames 2234 against 315 (7.1 times; 15453, 51 times, before the checkpoints, when each frame of it replayed from frame 0).

**cLLI after an edit.** MaxCLL and MaxFALL (11.3.2.8) are measured over every pixel of every frame, as the light the samples stand for, so they depend on the samples and on the color description that says what light a sample is. A PNG save of a PNG-loaded document copies cLLI, byte for byte, while the document has the frames it was loaded with and each holds either no raster or a decode of itself (`gimg_item_decode()` or `gimg_item_ensure_decoded()`) that nothing has changed. Otherwise it is left out and the save report says "Format-specific metadata dropped: cLLI ...". A change is: `gimg_raster_pixels()` (a writable pointer counts, whether or not anything was written through it; read with `gimg_raster_pixels_const()`), `gimg_raster_set_color_info()` or any operation that does either, a raster made some other way (a copy included), another item's or document's decode, or a frame added or removed.

## Chunks repeated or out of order

PNG 5.6 (Table 7) says which chunks a file may hold once and where each goes. Breaking either is damage: the load recovers as below with a `GIMG_DIAG_WARNING` for each, and a strict load refuses with `GIMG_ERR_CORRUPT`. What was measured is libpng 1.6.48 (ImageMagick 7.1.1-43, netpbm), image-rs and Pillow 11.1.0; pngcheck 3.0.3 refuses all of these but knows nothing of APNG's order.

| What | Default | The other reading |
|---|---|---|
| A second cHRM, cICP, gAMA, iCCP, mDCV, cLLI, sBIT, sRGB, bKGD, hIST, eXIf, pHYs, tIME or tRNS, a second sPLT of one palette name, or a truecolor image's second suggested PLTE | The first is used; the other is not kept (libpng; image-rs for tRNS) | `GIMG_Load_Options.png_duplicate_chunk` = `GIMG_PNG_DUPLICATE_CHUNK_LAST`: the last (Pillow) |
| A second acTL | Dropped; the first is used (image-rs) | none: no reference takes the last |
| cHRM, cICP, gAMA, iCCP, mDCV, cLLI, sBIT or sRGB after PLTE or IDAT; tRNS, bKGD, hIST, pHYs or sPLT after IDAT; a palette image's tRNS or bKGD before PLTE; hIST before PLTE; a truecolor image's PLTE after its tRNS or bKGD, or after IDAT | Ignored, and a save does not write it (libpng; image-rs for tRNS) | `GIMG_Load_Options.png_misplaced_chunk` = `GIMG_PNG_MISPLACED_CHUNK_APPLY`: read, and written back in its place (Pillow) |
| eXIf after IDAT | Read, and written before IDAT (every reference reads it) | the same under either |
| An acTL after IDAT or after an fcTL or fdAT; a second fcTL, or any fdAT, before IDAT; an fcTL or fdAT with no acTL | Read as the static image: one item, no animation, and a save writes a still PNG. PNG 13.1 has a decoder display the static image; libpng and Go do, image-rs and Pillow mostly refuse such a file | none |

"The first" and "the last" are among the copies that are read: one ignored for its place does not stand for one that is in it.

**An error in an animation reads the static image.** PNG 13.1: "when any error is encountered decoders should discard all subsequent frames, stop the animation, and revert to displaying the static image". The errors a load finds - a sequence number out of order, skipped or repeated; more or fewer fcTL chunks than the acTL declares, or none declared; a frame with no data; an acTL, fcTL or fdAT of the wrong length; a dispose or blend operation APNG does not define; a frame rectangle with no area or past the canvas, or a first frame in IDAT that does not cover it; an fdAT with no fcTL before it; and a frame whose compressed data does not decode (below) - are each damage: one warning, one item, no animation, a save writes a still PNG, and a strict load refuses with `GIMG_ERR_CORRUPT`. A broken animation in a file with no IDAT has nothing to fall back on and is refused (`GIMG_ERR_CORRUPT`). libpng, ImageMagick and Go read the static image of every such file (they do not read APNG); image-rs refuses the sequence, rectangle and frame-data errors; Pillow shows the frames before the error and then fails. Until 2026-12-01 each of these refused the whole file.

**Other readings of the chunks** (`GIMG_Load_Options.png_apng_errors`; every error stays damage). With more fcTL chunks than declared, Pillow and image-rs play the declared count: `GIMG_PNG_APNG_ERRORS_IGNORE_EXTRA`. `GIMG_PNG_APNG_ERRORS_PLAY` is ffmpeg 7.1's reading, measured as a black box:

| In the file | Under `PLAY` |
|---|---|
| Sequence numbers out of order | Not checked; the chunks are taken in file order |
| An acTL that declares more or fewer frames than there are fcTL chunks | The frames the file has are played (held to `max_frame_count`) |
| A dispose operation past 2 | Read as none |
| A blend operation past 1; a frame rectangle with no area; an fdAT shorter than its sequence number, or holding no data | The frame is left out |
| A rectangle past the canvas; an fcTL that is not 26 bytes; an fcTL no fdAT follows | The animation ends before it |
| Any of these in the first frame; no frame left; the chunk-order errors of the table above; acTL missing its length or frames | The static image, as by default |

ffmpeg's canvas after a frame with an undefined blend operation or data it cannot inflate holds black where the file says nothing of the kind; a frame left out here leaves no trace, so a later frame that covers only part of the canvas can differ from ffmpeg's.

**Rows under a wrong or missing Adler-32.** A zlib stream that holds every row of its image, and no Adler-32 that agrees with them - it is wrong, missing or part missing, or the DEFLATE data stops without its last block - is read, as damage: a still image's decode warns, an APNG frame is warned about by the load and by its decode, and a strict decode (and a strict load of such an animation) refuses with `GIMG_ERR_CORRUPT`. Chrome 156 and image-rs read all of these; libpng 1.6.48 and Go refuse all of them; Pillow 11.1.0 and ffmpeg 7.1 refuse a wrong Adler-32 and read most of the missing ones. A refusal is not a reading, so there is no option for it; the one that differs is ffmpeg leaving out an APNG frame whose Adler-32 is wrong, which `GIMG_PNG_BAD_DATA_SKIP` does. DEFLATE data that is damaged after the last row is not this: none of those readers reads it, and it fails as below. Until 2026-12-01 a wrong or missing Adler-32 failed too.

**A frame whose data does not decode.** The data fails when its zlib header is not one PNG 10.3 accepts, its DEFLATE data is damaged (wherever in it) or stops before the last row, it holds fewer rows than the frame, or a row has a filter type 9.2 does not define. The load inflates every APNG frame to find it, through a 16 KiB window, so loading an APNG costs about what decoding each frame's rows costs. `GIMG_Load_Options.png_bad_data` chooses; the failure is damage under every value:

| Value | A frame that fails | Readers that do the same |
|---|---|---|
| `GIMG_PNG_BAD_DATA_STATIC` (default) | The static image, as for any other error. Where the frame that fails is the IDAT image, the one item left fails to decode | libpng, Go (PNG 13.1) |
| `GIMG_PNG_BAD_DATA_SKIP` | Left out, as is a frame with a wrong Adler-32 under all its rows; the others play. With none left, the static image | ffmpeg, for data it cannot inflate |
| `GIMG_PNG_BAD_DATA_READ` | Kept, its rows read as far as the data goes and the rest as zero samples; the decode reports it, and a strict decode refuses | Pillow and ffmpeg for data that stops short |

`READ` also applies to a still PNG and to a static image, whose data the load does not inflate: by default such a decode fails (`GIMG_ERR_CORRUPT`, or `GIMG_ERR_FORMAT` for the header), and under `READ` it gives the rows there are, unless there are none. Chrome shows a frame's error and plays the frames that do not depend on it, and Firefox shows such a frame blank; neither is a file's reading of its own and neither has a value.

**Data past the image** - further rows, or bytes after the zlib stream - is read by every reader measured (libpng warns; Go refuses further rows but not trailing bytes), so the image decodes under every value, with a warning, and a strict decode refuses. Until 2026-12-01 it failed the decode.

Refused whatever the options say, as libpng, image-rs and Go refuse them: a second IHDR; a palette image's second or late PLTE; IDAT chunks that are not consecutive; an unknown critical chunk. 
**Data after IEND** is damage: IEND "marks the end of the PNG datastream" (11.2.4) and nothing follows it (15.3). It is ignored with a warning, and a strict load refuses; libpng, ImageMagick, Pillow, image-rs and Go all read past it without a word. It is noticed on a stream that knows its length; one that does not is not read past IEND, since that read could block on a connection whose next bytes are another message. **mDCV without cICP** is damage: "a cICP chunk must accompany the use of mDCV" (11.3.2.7). The chunk stays in the document and no save writes it, which the save report says. **iCCP beside sRGB** is not damage: both places say a datastream "should not" hold the pair (Table 7, 11.3.2.3), which does not forbid it; precedence has iCCP speak, and both are kept.

Until 2026-11-30 both copies of a repeated chunk were written back, a misplaced chunk was read without a word and written before PLTE (which gave a libpng reader a chunk it had been ignoring), a second or late tRNS or suggested PLTE, a second acTL, an acTL after IDAT and an fcTL or fdAT without acTL were refused, and an fdAT or second fcTL before IDAT was animated or failed to decode.

## Save metadata policies

On PNG save, `GIMG_Save_Options.metadata_policy` controls which ancillary chunks are written:

- **GIMG_META_PRESERVE_ALL:** Emit all ancillary chunks from the loaded document (and eXIf from doc meta_raw when the doc was not loaded from PNG). PLTE/tRNS are always emitted when required for the image.
- **GIMG_META_DROP_ALL:** Emit no ancillary metadata; only signature, IHDR, PLTE/tRNS (if palette), IDAT, IEND.
- **GIMG_META_STRIP_GPS:** Only actual GPS data is stripped. eXIf is parsed; the GPS IFD (and GPS-related tags) are removed; the remaining Exif is re-serialized and written as the eXIf chunk. Non-GPS Exif (orientation, datetime, etc.) is preserved. tEXt, zTXt, and iTXt chunks whose keyword is "GPS", "GPS " (with trailing space), or "EXIF:GPS" (case-insensitive) are omitted. Other ancillary is preserved.
- **GIMG_META_NORMALIZE_EXIF:** eXIf is normalized (e.g. orientation set to 1 / applied, duplicate tags removed) and written as a single eXIf chunk. Other ancillary is preserved. Implemented in Phase 1.5: Exif module sets orientation tag to 1 (normal) when present.
- **GIMG_META_KEEP_RAW_ONLY:** Emit only ancillary chunks that are *not* known semantic metadata. Omitted: iCCP, sRGB, gAMA, cHRM, eXIf, tEXt, zTXt, iTXt, and any chunk unsafe to copy (below). Emitted: any other ancillary chunk type (e.g. cICP, mDCV, cLLI while the pixels are unchanged, and unknown or private chunks that are safe to copy) in read order. eXIf from doc meta_raw is not written. PLTE/tRNS are emitted when required for the image.
- **GIMG_META_KEEP_COMMON_ONLY:** Emit only metadata that maps to common metadata. The color chunks are written from the decoded raster's `GCOL_Color_Info` (see **Color on save** below). No eXIf, no text chunks, no other ancillary. PLTE/tRNS are emitted when required for the image.

**Unrecognized chunks.** A chunk this library does not know is written only when it is safe to copy (the fourth letter of its name is lower case): PNG 14.2 forbids an editor that has changed a critical chunk to copy an unsafe one, and a save re-encodes the image data. That holds under every policy that copies chunks (until 2026-11-30 `GIMG_META_KEEP_RAW_ONLY` copied unsafe ones). The chunks this library knows are those of the Third Edition, sPLT, mDCV and cLLI among them; until 2026-11-30 sPLT was treated as unknown, and so, being unsafe to copy, was dropped by every save but `GIMG_META_KEEP_RAW_ONLY`.

**The draft names mDCv and cLLi.** Drafts of the Third Edition spelled mDCV and cLLI with a lower-case fourth letter, and this library used those spellings until 2026-11-30, so a conforming file's mDCV and cLLI were taken for unknown unsafe chunks and dropped on save without a loss warning. The case of that letter is the safe-to-copy bit, so the old and new names are different chunk types (5.4). ExifTool 13.25, ImageMagick 7.1.1-43, Pillow 11.1.0 and pngcheck 3.0.3 read the contents of neither spelling, so there is no second reading to offer: `mDCv` and `cLLi` are unrecognized safe-to-copy chunks, preserved under their own names like any other, their lengths unchecked. A file carrying both spellings keeps both; this library takes a value from neither, so neither takes precedence.

**What the save report names.** The text, XMP and private chunks a PNG carries are written for a document this codec loaded from its chunk list; eXIf is written from the raw block under the format id `"png"`. A document whose chunk list holds no XMP packet (an iTXt, tEXt or zTXt of keyword `XML:com.adobe.xmp`) gets the one `gimg_meta_raw_xmp()` gives - a JPEG's main and extended XMP joined, or a TIFF's or a WebP's packet - as an uncompressed iTXt chunk of that keyword with no language tag, as Adobe XMP Specification Part 3 has a PNG carry one, under the policies that write text chunks (not under `GIMG_META_STRIP_GPS`). The loader keeps a file's iTXt XMP packet, inflated when the chunk was compressed, as a raw block under the format id `"png"` and the iTXt chunk type, which is what the other writers read; a packet in a tEXt or zTXt chunk stays the PNG writer's alone. Exif, further comments and text fields that arrived in another format are not converted into chunks, and a save with `GIMG_Save_Report.diagnostics` set says so, one warning per kind ([API options, "What a save could not carry"](../api-options.md)). The resolution (pHYs) and the description (tEXt `Description`) are written from the common metadata whatever the source; `GIMG_META_KEEP_COMMON_ONLY` writes the resolution and not the description, and reports the description as dropped. A thumbnail, level or alternate item becomes a frame of the APNG, which is reported as its role being dropped; the loop count and the frame delays are written only for more than one item. Under the policies that keep everything, a background color the image's bKGD cannot name (a palette without that color, a grayscale image with a color) is reported, and so is a pixel aspect ratio beside a resolution, since the two share pHYs. An APNG writes each item's disposal and blends nothing (every frame is the whole composited canvas), so an item's blend operation is reported dropped.

## Color on load

The decoder takes the highest-ranked color chunk it understands, by Table 1
of the Third Edition: cICP, then iCCP, then sRGB, then cHRM and gAMA (the
*Color chunk policy* above). The readers at hand agree where they read the
chunks at all: ImageMagick (libpng) applies an iCCP over an sRGB chunk in
either order, and takes the iCCP beside a cICP, which it does not read; Pillow,
GdkPixbuf and ExifTool rank nothing, reporting every chunk a file carries.

They part on an sRGB chunk beside cHRM or gAMA. Table 1 ignores both there;
ImageMagick reads a cHRM's primaries and a gAMA's gamma over the sRGB chunk (a
file with sRGB and a gAMA of 1.0 is linear "RGB" with gamma 1 to it, one with
sRGB and a Display P3 cHRM has P3 primaries). `GIMG_Decode_Options.png_srgb_chrm_gama`
chooses: `GIMG_PNG_SRGB_CHRM_GAMA_IGNORE` (0, the default) is Table 1's
reading, `GIMG_PNG_SRGB_CHRM_GAMA_APPLY` ImageMagick's - a cHRM other than
sRGB's own primaries and white replaces the gamut, and a gAMA other than the
45455 11.3.2.5 Table 17 pairs with sRGB replaces the curve, the sRGB chunk
stating the rest. A cHRM and gAMA that agree with the sRGB chunk leave it
whole under either (they are what this library writes beside it; see *Color
on save*), and an iCCP or cICP the decoder understands outranks all
three under either. The fixtures `png_prec_*` in tests/data/png hold each
disagreement, and tests/codec/test_color_on_read.cpp pins both readings and
ImageMagick's and Pillow's answers.

## Color on save

Every color chunk written says what the raster says, and nothing it does not;
what no chunk can say is reported. PNG Third Edition ranks the color chunks
cICP, then iCCP, then sRGB, then cHRM and gAMA (Table 1), and an sRGB or
iCCP chunk is one "embedded profile", of which a file without cICP has at most
one (11.3.2.3).

**The chunks the file came with speak while the raster still says what they
say.** A document loaded from a PNG that carried sRGB, iCCP, gAMA, cHRM or
cICP has those chunks preserved verbatim, byte for byte, and nothing is added
from the raster's `GCOL_Color_Info` on top of them. That holds for a chunk the
decoder left out of the raster's color description (an iCCP that is not a
profile, a cHRM or gAMA it cannot use; see the recovery table): the chunk is
the file's, and the raster never reports it as the image's color.

**Exif's ColorSpace follows a changed description.** Exif's own statement of
the colour is the ColorSpace tag (0xA001) of the Exif IFD: 1 for sRGB, 0xFFFF
for "uncalibrated" (Exif 2.32 4.6.6). When the first frame's description is
not what the file's colour chunks mean (as below), or, with no chunks, states
something the file did not, a tag the eXIf block holds is set to 1 for the
whole of sRGB and to 0xFFFF for anything else, a description that states
nothing included; nothing else in the block changes, and a block with no tag
gains none. An unchanged description writes the block as it was, whatever its
tag says. A block that cannot be read is written as it was and the save report
says "Exif ColorSpace not updated". A built document's raster that states a
description is held to it; one that states nothing leaves the tag alone.
Until 2026-12-01 the tag was never touched.

**A description changed after the load takes their place.** The first frame's
description is compared with the file's when its raster may not be the load's:
`gimg_raster_set_color_info()` (or an operation that sets it) has been called
on it, or it was made some other way. It is the file's when it equals what a
decode attaches from those chunks, under either `png_srgb_chrm_gama` reading,
so editing pixels, setting the same description again, or attaching a copy
keeps the chunks. Otherwise all of cICP, iCCP, sRGB, gAMA and cHRM are left
out and the raster's description is written as below - including a raster that
states nothing, such as one made with `gimg_raster_create()` and given no
description, which writes no color chunk and is reported ("Color description
dropped: the raster's description was changed ..."). mDCV describes the
content its cICP does, so it stays only if the cICP written is the file's own
bytes; otherwise it is left out and reported. `GIMG_META_KEEP_RAW_ONLY`, which
keeps a file's cICP, writes the new description in the place of a stale one.
One PNG has one description: a later frame, or a static image, whose raster was
given another is reported. Until 2026-12-01 the file's chunks always won, so a
changed description never reached the file and nothing said so.

**A document that brought no color chunk gets them from its raster.** That is
the case for anything that did not arrive as a PNG. The first row that
applies is written:

| Raster's `GCOL_Color_Info` | Written |
|---|---|
| The whole of sRGB: primaries and white that `gcol_gamut_identify()` names sRGB (within 0.001), and the sRGB transfer | `sRGB`, with the rendering intent, then the `gAMA` and `cHRM` 11.3.2.5 recommends beside it, holding exactly Table 17's values (below) |
| An ICC profile is attached | `iCCP`, deflated, keyword "ICC Profile" |
| A gamut (primaries and a white) and a power curve, either alone, or both | `cHRM` for the gamut, `gAMA` for the curve; linear is a gamma of 1 |
| A gamut and a curve that H.273 names: primaries 1 (sRGB), 9 (BT.2020) or 12 (Display P3), or none; the sRGB curve (13), BT.709's (1), linear (8), gamma 2.2 or 2.8 (4, 5), PQ (16), HLG (18), or none | `cICP` (matrix 0, full range), with `cHRM` for the gamut and, for the sRGB curve, the `gAMA` 45455 of 11.3.2.5 Table 17 beside it for a reader that does not act on `cICP` |
| A model libs/color builds a profile for (`gimg_color_icc_synthesize()`: read back and used only when it states the raster's model): an RGB profile for colour types 2, 3 and 6, a gray one for types 0 and 4 | `iCCP` holding that profile: Adobe RGB with the sRGB curve, say; on a gray image with `cHRM` beside it for primaries the profile cannot hold, which are reported |
| Anything else that states something | what `cHRM` and `gAMA` can say of it, and one warning in the save report |
| Nothing stated | nothing |

**The sRGB chunk comes with Table 17's `gAMA` and `cHRM`.** 11.3.2.5
recommends that an encoder writing `sRGB` "also write a gAMA chunk (and
optionally a cHRM chunk) for compatibility with decoders that do not use the
sRGB chunk", and says "Only the following values shall be used". So the whole
of sRGB is written as three chunks, in this order and byte for byte (CRCs
included, the same for every color type):

| Chunk | Payload |
|---|---|
| `sRGB` | the rendering intent, 0 to 3 |
| `gAMA` | 45455 (`00 00 B1 8F`) |
| `cHRM` | white 31270 32900, red 64000 33000, green 30000 60000, blue 15000 6000 |

They are Table 17's constants, not the raster's coordinates (which may differ
from sRGB's by up to 0.001 and still be sRGB). A reader that ranks the chunks
by Table 1 ignores the two; one that lets them speak over `sRGB` - ImageMagick,
or this library's `GIMG_PNG_SRGB_CHRM_GAMA_APPLY` - finds them agreeing with
it. So the file reads as the whole of sRGB with its intent everywhere: here
under either `png_srgb_chrm_gama` value; to pngcheck 3.0.3 (no errors); to
ExifTool 13.25 (`SRGBRendering` as before, now with `Gamma` 2.2 and the
chromaticities); to Pillow 11.1.0 (`srgb` as before, now with `chromaticity`
and `gamma` 0.45455); and to ImageMagick 7.1.1-43 ("Colorspace: sRGB" or
"Gray", `png:sRGB` with the intent, the same pixels converted to linear RGB,
Lab and XYZ). What ImageMagick shows differently is metadata, not color: its
reported gamma is 0.45455, the value the `gAMA` holds, where the `sRGB` chunk
alone gave 1/2.2 as 0.454545, and a gray file now shows the `cHRM`'s
chromaticities, where the chunk alone showed none.
Until 2026-11-30 `sRGB` was written alone. A document loaded from a PNG keeps
the color chunks it came with, so a file holding `sRGB` alone is written back
the same way; a re-save of one of these three keeps all three, in order.

**A Display P3 or BT.2020 raster with the sRGB curve is not sRGB.** Display
P3's own transfer is the sRGB curve, so this is the common case, and until
2026-11-30 the writer chose the `sRGB` chunk whenever the transfer was sRGB's:
such a raster was saved stating sRGB's primaries and read back as sRGB, by
this library, libpng, Pillow and ExifTool alike, without a word. It is now
written as `cICP` 12 (or 9) and 13, which ExifTool reads as "SMPTE EG 432-1"
and "sRGB or sYCC"; ImageMagick 7.1.1-43 and Pillow 11.1.0, which do not act
on `cICP`, read the `cHRM` and `gAMA` beside it as the P3 gamut and the sRGB
curve's gamma, so no reader takes it for sRGB. The sRGB curve with no gamut is
`cICP` 2 (unspecified) and 13, where the `sRGB` chunk used to state primaries
the raster never had. PQ and HLG, which used to be written as `cHRM` alone and
lose the curve in silence, are `cICP`'s own case.

**`cHRM` is written for every gamut it can state, sRGB's primaries
included.** It used to be left out for sRGB's primaries beside a gamma, on the
reasoning that they are what a PNG without the chunk means; PNG says no such
thing (13.14 only suggests a decoder assume BT.709's primaries), 12.2 strongly
encourages an encoder that knows the primaries to write `cHRM`, and this
library's own reader read such a file back with no gamut at all. `cHRM` needs
a white point: primaries with none (a BMP V4 header has nowhere to put one)
are written with the white of the space they name, and primaries that name
nothing, or a white point alone, have no `cHRM` and are reported. Until
2026-11-30 a BMP's calibrated primaries went out with a white of (0, 0), which
no reader can use.

**What cannot be stated is reported.** A gamut H.273 does not name with a
curve that is not a power curve goes into a profile. Where none can be built
the file keeps what `cHRM` or `gAMA` can say and gets one warning under the ICC profile row of the save
report ([API options, "What a save could not carry"](../api-options.md)): *"Color description dropped: a PNG states
a gamut as cHRM ... and none of these could state all the raster says"*. So do
a white point alone, and the primaries of a gray image whose curve only a
profile states (a gray profile holds a white point and a curve; `cHRM` beside
it holds the primaries for a reader that does not act on `iCCP`). The sweep in
`tests/codec/test_color_on_save.cpp` holds the writer to this for every
description the library can hold: what a saved file reads back as is what the
raster stated, and when it is less, there is exactly one warning.

On the way in, `cHRM` is read into `GCOL_Color_Info.gamut` exactly: the white
point and the three primaries as the file stated them, with no table in
between. `gcol_gamut_identify()` is what puts a name to the result, and a
gamut it has no name for is unlabelled rather than lost - the coordinates are
still there, and a save writes them back out. A `cHRM` of the
wrong length never reaches this: the loader enforces the fixed length of every
chunk whose shape the specification fixes, and refuses the file.

`gAMA` holds the encoding exponent x 100000 in four bytes (sample =
light^gamma; 11.3.2.2 stores 1/2.2 as 45455), and a `GCOL_TRANSFER_GAMMA`'s
`gamma_value` is the decoding exponent, as libs/color applies it and as a BMP's
bV4Gamma states it, so each is the reciprocal of the other: a gamma of 2.2 is
written as 45455, and 45455 reads as 2.19998. Until 2026-11 the chunk's value
was read and written as it stood, so a `gAMA` of 45455 read as an exponent of
0.45 (a transform of a mid-grey into sRGB came out near white) and a raster
stating 2.2, a BMP's among them, was written as 220000. A gamma outside 0.01 to 100 goes
unsaid: the reader leaves such a `gAMA` out of what it loads (see the recovery
table), as libpng applies no gamma outside that range. That also keeps every
value written well inside what the chunk holds: a BMP's V4 gamma is 16.16
fixed point and reaches 65535, and converting a gamma past what four bytes
hold to `uint32_t` is undefined behaviour rather than a large number - UBSan
caught exactly that at 4.98588e+09 while fuzzing this path.

The sRGB chunk takes the whole of sRGB, the transfer included. Matching on
the primaries alone was too loose: a BMP with a calibrated V4 header naming
sRGB's primaries and a gamma of 2.2 is not an sRGB image, and writing sRGB for
it threw the gamma away and claimed a curve the file never stated. Matching on
the transfer alone was too loose the other way (above).

The profile the `iCCP` branch deflates is **owned by the writer**, not
borrowed from the raster. The raster is destroyed as soon as the image data is
deflated, and every chunk is written after that, so a borrowed pointer was a
read of freed memory - and because the deflating happens inside
`libghoti.io-compress`, which is not sanitizer-instrumented, no harness saw
it. The file came out with an `iCCP` of the right length whose first sixteen
bytes were glibc's free-list pointer. See `tests/fuzz/README.md`.

Until this was wired up the whole of the above was reachable only from
`GIMG_META_KEEP_COMMON_ONLY`, so under every ordinary policy a BMP carrying a
V5 embedded ICC profile came out as an untagged PNG and the profile was read
only to be dropped. `GIMG_META_DROP_ALL` and `GIMG_META_KEEP_RAW_ONLY` still
drop it, as they drop the rest.

## A refused save writes nothing

A save that is refused leaves the output stream untouched. Several refusals are
only found after frame 0 has been encoded - an APNG frame of another size or
colour type, an Exif chunk that a stripping policy cannot rewrite, a kept
palette the image has left - so the file is composed in memory and handed to the
stream whole, only on success. A sink that fails during that hand-over is
reported as an error, never as success, and can leave a partial file.

## Byte order of 16-bit samples

PNG stores a 16-bit sample big-endian (7.1). A 16-bit raster (`GIMG_PIXEL_GRAY16`,
`GIMG_PIXEL_RGBA16`) holds each sample as a `uint16_t` in the host's byte order,
as every raster of that depth does (see the note in `raster.h`). The codec
converts at the file boundary and nowhere else: decoding reads the two file
bytes as `(hi << 8) | lo` and stores the value into the raster as a `uint16_t`;
encoding loads the raster's `uint16_t` and writes `hi` then `lo`. Both go
through `memcpy`, so no alignment or effective type is assumed of the buffer.
The result is that a file decodes to the same sample values, and a raster is
written to the same bytes, on a little-endian and a big-endian host. The
same holds for the pieces that read raster samples without being the codec
proper: the choice of colour type and the tRNS key search on save, and the
16-bit APNG compositing, all of which compare sample values, not bytes.
Alpha that tRNS adds to a 16-bit image is 0 or 65535.

Earlier code stored each decoded sample as the byte pair (low, high), which is
the host's order only on a little-endian machine, and so a big-endian host got
byte-swapped samples from every 16-bit PNG while the operations in `ops` read
the same raster as `uint16_t`.

## A chunk's length is 31 bits

A chunk's length field may not exceed 2^31 - 1 (5.3). `gimg_png_write_chunk`
refuses a larger payload with `GIMG_ERR_LIMIT` before writing anything, and a
non-zero size with no payload with `GIMG_ERR_INVALID`; it used to clamp the
length and write a chunk whose header disagreed with its data. Every caller
passes the error on, which makes a save refuse (and, as above, write nothing).
Image data is written in chunks of at most 32768 bytes, so this limit is
reached only by an ancillary payload (a text description, an embedded profile or
Exif block); a `Description` too long for the chunk is now refused instead of
being left out.

## The background colour

bKGD (11.3.4.1) names a colour to present the image against. What its payload
means depends on the colour type in the IHDR beside it: one byte is a palette
index, two bytes a gray level, six bytes three 16-bit samples, and in every
case only the low `bit_depth` bits of a sample carry data.

**It is reported, never painted.** The spec says so itself - there is no
requirement that a viewer use it - and the decoders real files are authored
against mostly do not:

| | reads bKGD | composites onto it |
|---|---|---|
| here | yes, as RGBA | no |
| ImageMagick 7 | yes | **yes** - `-flatten` and `-alpha remove` both produce it |
| Pillow 11.1 | **no** - `im.info` has no such key at all | no |
| GdkPixbuf | no | no |
| Chromium | no - a transparent pixel stays `0,0,0,0` on a canvas | no |
| libpng | yes (`png_get_bKGD`) | only if the application asks (`png_set_background`) |

ImageMagick is the only one that acts on it, and it is the reason the value is
worth reporting: compositing over a reported colour is one line in a caller,
while un-compositing a background the decoder painted is not possible at all.

### Reading it

The value arrives as 8-bit RGBA, because by the time a caller has a decoded
raster the palette an index referred to is gone. Samples at other depths come
to eight bits by 13.12, the rule the pixels took, so the background matches an
image area painted the same value. The alpha is always 255: bKGD names a colour
to put *behind* the image, and a transparent one would say nothing.

A payload whose length is wrong for the colour type states nothing, rather than
a colour guessed from the bytes that are there - `png_gray8_bad_bkgd.png` has
three bytes where colour type 0 calls for two, and reading the first two would
give a plausible gray that never looked wrong.

### Writing it

The document owns the value, the same way it owns a unit 0 pHYs. The chunk the
file arrived with is dropped and the chunk written is made from whatever the
document now says - otherwise `gimg_doc_set_background_color()` would be a
no-op that reported success, with the accessor giving the new colour and the
file keeping the old one.

For a document nobody edited that re-make is the *same bytes*: the original
payload is put back verbatim when it still states what the document states and
the colour type has not changed. That matters because the document holds eight
bits a sample and a 16-bit file's bKGD holds sixteen - rebuilding it every time
would turn `1234 5678 9abc` into `1212 5656 9a9a` on a round trip that changed
nothing. `png_rgb16_bkgd.png` is the fixture that catches it.

Where the colour type cannot hold the colour asked for, **nothing is written**:

| colour type | can state | what a colour it cannot state does |
|---|---|---|
| 0, 4 (gray) | one gray level | refused unless the three samples already agree |
| 3 (palette) | an index into the PLTE being written | refused unless that palette holds the colour |
| 2, 6 (colour) | any colour | always writable |

An absent advisory chunk is a smaller lie than a wrong one, and a nearest
palette entry or a luminance would be a colour the caller never asked for and
could not tell apart from one they did. ImageMagick makes the other trade:
asked for a lime background on a grayscale PNG it promotes the image to
truecolour and warns that it cannot write the gray requested. Growing the
pixels to carry an advisory chunk is the wrong way round for a library - the
pixels are the payload.

Clearing the background writes no bKGD at all, which is the only way PNG has to
say nothing. It is written after PLTE, where Table 5.3 puts it and where the
index a palette image needs is finally known, and it is not written under
`GIMG_META_DROP_ALL`, `GIMG_META_KEEP_RAW_ONLY` (which passes the file's own
chunks through untouched) or `GIMG_META_KEEP_COMMON_ONLY` (a background is not
one of the fields `GIMG_Meta_Common` calls common).

A colour type change still retargets the chunk where it can - a 4-bit gray
background on an image promoted to colour type 6 becomes three equal 8-bit
samples - because the document's value and the file's agree there, and the
rewrite is the exact translation of what both say.

## Conformance

- **PNG:** Implementation follows PNG 1.2 (W3C Recommendation 10 Nov 2003) and ISO/IEC 15948:2004, with the color chunks the Third Edition adds. Chunk layout, ordering, filtering, and interlace (Adam7) are as specified. No intentional deviations.
- **APNG:** Follows the APNG extension as implemented by Mozilla (<https://wiki.mozilla.org/APNG_Specification>). acTL, fcTL, fdAT chunk semantics; default image vs first frame; dispose (None/Background/Previous) and blend (Source/Over) are implemented per that specification. **16-bit RGBA blend (OVER):** Component-wise alpha blend is implemented per spec; 64-bit intermediates are used for composite math to avoid overflow.
- **Color types and depths:** Every combination Table 11.1 allows is **read**: grayscale at 1, 2, 4, 8 and 16; truecolor at 8 and 16; palette at 1, 2, 4 and 8; grayscale+alpha and truecolor+alpha at 8 and 16. All of them are **written** as well, but the depths below 8 and the palette color type are reached by preserving what a frame arrived as, not by choosing them for a raster that came from somewhere else: a sub-byte frame goes back out at its own depth when every sample survives the rescaling of 13.12 in both directions, and at 8 bits otherwise, so nothing is rounded away silently. A raster with no PNG history is written at 8 or 16 bits in the color type its channels call for.
- **Transparency on save:** tRNS is written for palette images, and for color types 0 and 2 when the raster's alpha is something tRNS can express - every pixel wholly opaque or wholly transparent, one transparent color, and no opaque pixel wearing it (11.3.2.1). An image whose alpha needs more than that is written with an alpha channel (color type 4 or 6) instead of losing it.
- **Pixel aspect ratio:** a `pHYs` whose unit specifier is 0 states a ratio
  and no physical size (11.3.4.3). The two values are pixels per unit along X
  and along Y, so a pixel is 1/X wide and 1/Y tall, and the document's width
  over height is Y/X: a pixel twice as wide as it is tall is written X 1, Y 2
  (until 2026-11-28 this read and wrote X/Y, the inverse of GIF). It is read into
  `gimg_doc_pixel_aspect_ratio()`, written back from it, and a ratio the caller
  sets or clears now beats the chunk the file arrived with - without that,
  setting one changed what the accessor reported and not what was written, and
  the old value came back on the next load. A unit 1 `pHYs` is a resolution and
  follows the document's DPI the same way (see the `pHYs` row below); when a document has
  both, the resolution is written, because a size says everything a ratio does
  and more. The same property crosses to GIF and JPEG, which state it in their
  own ways - see [GIF](gif.md) for the shared model and for what other
  decoders do with it.
- **Palette on save:** A palette is built for a raster that did not arrive with one only where that is lossless - at 256 colors or fewer there is exactly one palette that reproduces the image, so nothing is being decided about the picture, only about how it is stored - and only where it is the smaller file, which is measured by encoding both forms rather than estimated. On images of the shape that benefits, a 48-color diagram and an 8-color icon with transparency, the saving is 59% and 78%; across the conformance suite, where most files are already palette or grayscale, two more files change form and no file gets larger.
- **Row filters:** All five of clause 9 are written, chosen per row by the heuristic 12.8 recommends (smallest sum of absolute filtered bytes read as signed). `GIMG_Save_Options.png_filter` pins one instead. Each Adam7 pass is filtered as its own image (9.2). On the published conformance suite the result is about 9% smaller than the suite's own files.
- **Integrity:** Both of PNG's checks are enforced. The CRC on every chunk (5.5), and the Adler-32 that ends every zlib stream (10.3, RFC 1950) - the second being the only one that catches data which still inflates but to the wrong bytes. The zlib header is validated too: compression method 8, window no larger than the format allows, and no preset dictionary, which PNG forbids and which would otherwise shift the DEFLATE data by four bytes.

## Compliance checklist

Short reference for chunks, depths, filters, and limitations. Update when adding or restricting features.

| Area | Supported | Rejected / limitation |
|------|------------|-------------------------|
| **IHDR (11.2.1)** | Every color type and bit depth combination of Table 11.1 is read; all are written too, though the sub-byte depths and color type 3 are reached by preserving a frame's own, not chosen for a raster with no PNG history (see Color types and depths above). Compression method 0, filter method 0, interlace 0 or 1 | Any other combination, a zero dimension, or an unknown method &rarr; `GIMG_ERR_FORMAT` |
| **PLTE (11.2.2)** | Required for color type 3; accepted and **ignored** for 2 and 6, where it is a suggested palette, and kept for round-trip. A palette is also **built** for a raster that arrived without one, when the image has no more than 256 distinct colors and the palette form is the smaller file - both forms are encoded and the smaller kept, since DEFLATE makes the arithmetic hard to predict. Indices are written at the smallest depth that holds them (1, 2, 4 or 8), and entries with alpha are placed first so tRNS can stop early (11.3.2.1) | Length not a multiple of 3, zero, or over 256 entries &rarr; `GIMG_ERR_FORMAT`; present for color type 0 or 4 &rarr; `GIMG_ERR_FORMAT` ("shall not appear"). More than 256 colors stays truecolor: reducing them would be color quantization, which is an image-processing decision and not a codec's - `gimg_ops_quantize()` does it on request ([Palettes and colour reduction](../modules/palette.md)), and the reduced raster then takes the palette path above with no option changed. Not attempted for an animation, whose frames must share one color type. `GIMG_Save_Options.png_palette` = `GIMG_PNG_PALETTE_NEVER` turns the building off; a frame that arrived as a palette is written back as one either way |
| **tRNS (11.3.2.1)** | Read for color types 0, 2 and 3. Written for 3, and for 0 and 2 when the alpha channel fits what the chunk can say | Must precede IDAT and follow PLTE; one only, and one that breaks either is set aside as "Chunks repeated or out of order" says. Length is fixed by color type - 2 bytes for 0, 6 for 2, no more entries than PLTE for 3 - and any other length &rarr; `GIMG_ERR_FORMAT`. Present for color type 4 or 6 &rarr; `GIMG_ERR_FORMAT` ("shall not appear"): those carry alpha already, and keeping both would leave two sources of transparency and no rule for which wins |
| **IDAT (11.2.4)** | Contiguous, concatenated into one zlib stream; written split at 32768 bytes | Non-contiguous &rarr; `GIMG_ERR_FORMAT`. A file with no IDAT at all loads (its chunks are readable) and fails when a picture is asked of it |
| **Filters (clause 9)** | All five, both directions: None, Sub, Up, Average, Paeth. Filtering is on bytes with bpp rounded up to one, so it works unchanged below 8 bits | A filter byte above 4 is not a type Table 9.1 defines, so the row cannot be reconstructed &rarr; `GIMG_ERR_CORRUPT`, on the interlaced path as well. libpng and Pillow both refuse such a file |
| **Interlace (clause 8)** | Adam7, read and written, at every bit depth. Below 8 bits samples are placed by bit: a pass row is not a byte-slice of an image row | — |
| **zlib (10.3)** | RFC 1950 wrapper checked on read: method, window, FDICT, and the trailing Adler-32 | Bad header &rarr; `GIMG_ERR_FORMAT`; failed inflate or Adler-32 mismatch &rarr; `GIMG_ERR_CORRUPT` |
| **Ancillary, interpreted** | tEXt, zTXt, iTXt (description), iCCP, sRGB, gAMA, cHRM, eXIf (orientation), cICP | A text chunk that cannot be decoded - a compression method other than the 0 of 11.3.3, a truncated keyword, a zlib stream that fails its own checks - is skipped and the image still loads, which is what libpng does with one. It is not a reason to refuse a picture. The chunks whose length the spec fixes are checked on read - gAMA 4, cHRM 32, sRGB 1, pHYs 9, tIME 7, cICP 4, mDCV 24, cLLI 8 (the last two since 2026-11-30) - and any other length &rarr; `GIMG_ERR_FORMAT`, since there is nothing to interpret a short one as and keeping it would write the same malformation back out |
| **Ancillary, preserved only** | sBIT, tIME, sPLT, hIST, mDCV, cLLI, and any unknown chunk, kept in read order and written back by the policies that preserve what a file came with (an unknown one only when safe to copy) | Not acted on when decoding. sBIT is advisory and a decoder is not required to use it; mDCV and cLLI describe a mastering display and the content's light levels and mean something only to an HDR pipeline this library does not have |
| **Ancillary the document owns** | bKGD (11.3.4.1) is reported through `gimg_doc_background_color()`, and the chunk written comes from the document rather than from the file - see "The background colour". A unit 0 pHYs (11.3.4.3) is the same arrangement for `gimg_doc_pixel_aspect_ratio()` | Otherwise the setter would be a no-op that reported success: the accessor would give the new value and the file would keep the old one, which only a round trip reveals. The file's own bytes still go back verbatim when they state what the document states, so an untouched round trip is byte for byte |
| **Ancillary whose shape follows the color type** | bKGD (11.3.4.1), sBIT (11.3.2.4) and hIST (11.3.4.2) are laid out according to the color type, and the one being written is not always the one the frame arrived as. A background color translates wherever the destination can hold it - gray becomes R=G=B, a palette index becomes the color it names, a color becomes gray only when its samples already agree - rescaling between depths by 13.12 | sBIT does not survive a change of depth: rescaling spreads the value over the whole of the new sample, so a count taken before it would misdescribe what is stored. hIST has no meaning without the palette it counts. Those are dropped, as is any of the three whose length was already wrong for the file it came from: an absent advisory chunk is a smaller lie than a wrong one |
| **pHYs (11.3.4.3)** | Read into the document's common metadata as dots per inch, and written from it. An inch is exactly 0.0254 m, so the conversion is integer arithmetic - 5000/127 and back - and every resolution from 1 to 1200 dpi survives the round trip exactly. A chunk with a unit other than 0 or 1, or with zero pixels per unit on either axis (a ratio with a zero term under unit 0, a pixel of no size under unit 1), is ignored with a load warning, and a strict load refuses it (one of the wrong length is refused, as for every chunk whose length the specification fixes). The zero term used to be dropped without a word under unit 0, and under unit 1 to become a resolution with that axis at 0 | Only unit specifier 1 states a physical size. Unit 0 gives an aspect ratio, which says how a pixel is shaped and not how big it is, so it yields no dpi. The pHYs the file came with is written back byte for byte while it still states the document's DPI (so an untouched round trip is exact); a DPI the caller set or cleared replaces it. It used to be written back whatever the document said, so an edited or cleared DPI never reached the file |
| **Color precedence** | cICP > iCCP > sRGB > cHRM and gAMA, Table 1 of the Third Edition (4.3), in whatever order the chunks come; the highest-ranked chunk understood speaks | Primaries 1, 9 and 12 and transfers 1/4/5/6/8/13/14/15/16/18 are translated, PQ and HLG included. Code points outside those - theatrical DCI-P3 (11) among them - leave that half unsaid rather than approximated. A matrix other than identity (PNG 3rd ed. requires identity of an RGB image), a range flag past 1, or a narrow range (valid, but not decoded here) is not understood: the chunk is ignored with a warning and the next one down speaks. The chunk is preserved either way. Until 2026-11-30 the order here was cICP > sRGB > iCCP, which this row called the Third Edition's; it was not |
| **APNG** | acTL, fcTL, fdAT; dispose None/Background/Previous, blend Source/Over; 8- and 16-bit compositing | Chunks out of order and every other error in the animation read as the static image (but see `png_apng_errors` and `png_bad_data`), and a second acTL is dropped ("Chunks repeated or out of order"). A frame must lie inside the canvas the IHDR describes - width and height above zero, `x_offset + width` at most the image width and likewise for the height - or the animation is an error like the others and no frame of it is composed. That is a memory-safety constraint and not a formality: compositing writes the frame into the canvas at that offset. The compositing clips as well, so no path can write past the canvas even if one reached it with bad values |
| **Orientation** | All eight of CIPA DC-008 Table 6, applied to the decoded raster | — |

## Where this library is stricter than libpng

A three-way differential over 41 deliberately non-conforming files - this
library, libpng via `pngtopnm`, and Pillow - leaves six cases where this
library refuses what both reference decoders accept. Each is a "shall" in the
spec that libpng reports as a warning and carries on from, which is its stated
policy rather than a disagreement about the text:

| Case | Clause |
|---|---|
| PLTE present for color type 0 or 4 | 11.2.3, "shall not appear" |
| tRNS with more entries than PLTE | 11.3.2.1 |
| tRNS present for color type 4 or 6 | 11.3.2.1, "shall not appear" |
| IDAT chunks not consecutive | 11.2.4, "shall appear consecutively" |
| more scanlines than the IHDR declares | clause 8 |
| tIME of a length other than 7 | 11.3.5 |

The remaining disagreements run the other way and are all cases where a
reference decoder is stricter than the spec requires, or where the spec leaves
the choice open: data after IEND, a gamma of zero, an sRGB rendering intent
outside 0..3, and a palette index naming an entry the palette does not have -
which decodes to black here, is bounds-checked, and is what libpng does too.
Each of those is reported as a recovery, and refused under strict; see the
next section.

## What a decode or a load recovers from

Each of these is reported, when the caller supplies diagnostics, as one
`GIMG_DIAG_WARNING` with codec `"png"`, and each fails a decode under
`GIMG_Decode_Options.strict`, or a load under `GIMG_Load_Options.strict`,
with the result its `cause` names (see
[API options, "What a decode or a load recovers from"](../api-options.md)): `GIMG_ERR_CORRUPT` for damage;
`GIMG_ERR_UNSUPPORTED` (`GIMG_DIAG_CAUSE_UNREPRESENTABLE`) for what a valid
file may state and this library does not hold - a cICP narrow range, cICP code points the colour
library has no description for, a gAMA outside 1000 to 10000000, a profile
whose curve exponent is outside 0.01 to 100, a text chunk longer than the
codec reads; `GIMG_ERR_LIMIT` (`GIMG_DIAG_CAUSE_LIMIT`) for an iCCP that
inflates past the built-in guard with no `max_metadata_size` set. `chunk_or_tag_id` is the chunk type as a
big-endian four-character code, `offset` the position of that chunk's length
field, and `part_index` is always `GIMG_DIAG_NO_INDEX`. The pixels are the same
whether the warning is asked for or not.

The load's recoveries from a chunk repeated or out of order, and from an error in an animation, are under "Chunks repeated or out of order".

| When | What was wrong | What the decoder does | Item | Chunk and offset |
|---|---|---|---|---|
| Decode | Image data past the image's rows, or past the zlib stream | Ignored. Until 2026-12-01 the decode failed | The item decoded | IDAT or fdAT |
| Decode | Every row there, and no Adler-32 that agrees with them: wrong, missing, or DEFLATE data with no last block. Until 2026-12-01 the decode failed | The rows are read | The item decoded | IDAT or fdAT |
| Decode | Under `png_bad_data` = `READ`, image data that stops before the last row, or breaks | The rows there are; zero samples for the rest | The item decoded | IDAT or fdAT |
| Decode | A palette index past the PLTE entries (11.2.3) | That pixel is opaque black | The frame whose data holds it | The frame's first IDAT or fdAT |
| Decode | cICP with a matrix other than 0, a range flag past 1, or a narrow range (the last `GIMG_DIAG_CAUSE_UNREPRESENTABLE`) | Ignored; the next color chunk in precedence (iCCP, sRGB, then cHRM and gAMA) speaks. Until 2026-11-30 the image was left without a color description | The item decoded | cICP |
| Decode | cICP whose colour primaries or transfer characteristics (other than 2, "unspecified") the colour library has no description for | That half of the colour description is left unsaid (both: untagged); nothing else is consulted | The item decoded | cICP |
| Decode | sRGB rendering intent above 3 | Perceptual (0) is used | The item decoded | sRGB |
| Decode | iCCP with no keyword terminator, a compression method other than 0, or no room for a zlib stream | The chunk is ignored; sRGB, then cHRM and gAMA, speak instead | The item decoded | iCCP |
| Decode | iCCP whose profile does not inflate, with no `max_metadata_size` set | The chunk is ignored; sRGB, then cHRM and gAMA, speak instead (with the cap set this is `GIMG_ERR_LIMIT`, as before). Until 2026-11-30 the image was left without a color description | The item decoded | iCCP |
| Decode | iCCP with no memory to inflate into | The image is left without a colour description, with a warning. Not damage in the file, so not refused as one: a strict decode fails with `GIMG_ERR_OOM` (with `GIMG_ERR_LIMIT` when `max_memory` is what refused the allocation), the warning's sentence its `GIMG_DIAG_ERROR`. It was `GIMG_ERR_CORRUPT` under strict until 2026-11-29 | The item decoded | iCCP |
| Decode | gAMA of zero | Ignored | The item decoded | gAMA |
| Decode | gAMA outside 1000 to 10000000, a gamma outside 0.01 to 100: libpng applies none there, and past 2^31 - 1 it is not a PNG four-byte integer (5.1) (see [API options, "Color info"](../api-options.md)) | Ignored; a cHRM beside it is kept. Until 2026-11 any gAMA above zero was kept. The chunk stays in the document, so a PNG save writes it back | The item decoded | gAMA |
| Decode | cHRM whose white point and primaries are not usable: a y of zero, three primaries on one line, or a white on the line through two (see [API options, "Color info"](../api-options.md)) | The chunk is ignored; a gAMA still speaks. It used to be kept, and a colour transform of the raster called the caller's argument invalid. The chunk stays in the document, so a PNG save writes it back | The item decoded | cHRM |
| Decode | iCCP whose profile, inflated, is not one (too short, no `acsp`), is damaged, or is a matrix/TRC profile whose white, colorants or curve are not usable | The chunk is ignored; sRGB, then cHRM and gAMA, speak instead, as for a malformed iCCP. It used to be attached. The chunk stays in the document as the file held it, so a PNG save writes it back | The item decoded | iCCP |
| Decode | iCCP with no memory to read the profile once inflated | As for no memory to inflate it: left out with a warning, and a strict decode fails with `GIMG_ERR_OOM` | The item decoded | iCCP |
| Load | Data after IEND, on a stream that knows its length (11.2.4) | Ignored | `GIMG_DIAG_NO_INDEX` | IEND |
| Load | mDCV with no cICP in the file (11.3.2.7) | Kept in the document; no save writes it | `GIMG_DIAG_NO_INDEX` | mDCV |
| Load | eXIf that is not valid Exif | Kept for round trip; its orientation is not applied | `GIMG_DIAG_NO_INDEX` | eXIf |
| Load | bKGD that does not fit the colour type or palette | No background colour is reported | `GIMG_DIAG_NO_INDEX` | bKGD |
| Load | pHYs that names a unit other than 0 or 1 | No resolution or pixel aspect ratio is reported, and it is not written back | `GIMG_DIAG_NO_INDEX` | pHYs |
| Load | A Description or Comment text chunk that does not decode | Kept; not read as the description | `GIMG_DIAG_NO_INDEX` | its type |

Decoding an APNG frame composes the frames before it, so a recovery in an
earlier frame is reported, under that frame's item index, whenever a later one
is decoded - and refused under strict - whether the decode starts from nothing
or from a canvas an earlier decode left in the cache: the cache keeps the
recoveries with the canvases.

Not recoveries, and not reported: image data that ends before the rows the IHDR
declares, or a zlib stream that fails, is refused (`GIMG_ERR_CORRUPT`), as is
every CRC mismatch; and an fcTL `delay_den` of 0 is passed
through, because the APNG specification defines it to mean 100.

## Tested scope

- **Reference files** in `tests/data/png/`, generated by `tests/data/png/generate.py`: every color type and bit depth, interlaced and non-interlaced pairs of the sub-byte depths, zlib streams with a damaged wrapper, a suggested palette on truecolor, and the Third Edition color chunks. Fixtures are generated rather than vendored, and each was checked against two independent decoders before any test was written on it.
- **Interlaced and non-interlaced pairs** carry a property that needs no reference decoder: Adam7 is a reordering, so the two members of a pair must decode alike. The `.raw` files beside them hold the expected pixels computed from 13.12, which pins both members to the spec rather than to each other.
- **Encoder output is checked by a decoder that is not ours.** `verify_png_output.py` reads back what the encoder wrote with Pillow and compares it to those same expected pixels, because our decoder agreeing with our encoder would prove nothing about either.
- **Encoder output is checked by pngcheck.** `verify_png_pngcheck.py` runs the pinned pngcheck 3.0.3 over every PNG and APNG the tests wrote: every CRC, the chunk order and the rules between chunks, and the image data inflated with every row's filter byte checked, none of which Pillow's `verify()` does. pngcheck 3.0.3 knows neither APNG's chunks nor the Third Edition's, so each fdAT frame is also checked as a PNG of its own, and a file whose only fault in pngcheck's eyes is a cICP, mDCV or cLLI chunk (or one of the draft spellings mDCv, cLLi) is checked again without them (their CRCs checked by the script). Every run also builds damaged copies - a wrong IDAT CRC, a filter byte of 5 in IDAT and in an fdAT frame, a wrong CRC beside and inside a cICP chunk - and fails unless each is refused.
- **Conformance corpus.** The published PNG test suite (PngSuite, 176 images) is used as a development oracle from a scratch directory, not vendored: of the 162 valid files, 159 decode identically to libpng and 3 differ only because `pngtopnm` does not apply tRNS to a truecolor image, where Pillow and the spec agree with this library; all 14 deliberately corrupt files are rejected and none is wrongly accepted. All 162 round-trip to identical pixels, interlaced or not.
- **Fuzzing.** `fuzz_png_load` and `fuzz_png_encode` each have a seed corpus under `tests/fuzz/corpus/<name>/`, built with ASan and UBSan and `-fno-sanitize-recover=undefined`. Only `*.seed` files are tracked; campaign units are gitignored.
- **Round-trip is checked against a decoder that is not ours**, with the oracle's own limits accounted for rather than tolerated: Pillow reports tRNS in `info['transparency']` but does not apply it when converting a mode `L` image to RGBA, so the sweep applies it, scaling the value from the file's bit depth by 13.12 first. All 162 valid conformance images now round-trip with no differences at all.
- **Sixteen-bit APNG on files the test writes**, in
  `tests/codec/test_apng16_spec.cpp`: a PNG writer built from ISO/IEC 15948
  and the APNG extension (CRC-32 and Adler-32 checked against their
  published check values, stored deflate blocks, every filter type, Adam7)
  at colour types 0, 2, 4 and 6, progressive and interlaced, eight frames
  through every dispose_op and blend_op with overlapping rectangles. Each
  frame must be the extension's rules applied to the canvas before it:
  exactly, except that an OVER at partial alpha, which neither the extension
  nor PNG rounds, may be less than one away. Each part was seen to fail on a
  planted defect (OVER ignoring the canvas alpha, PREVIOUS not restored,
  Paeth's tie broken the other way). The gray case keeps to frames that
  cover the canvas; the transparent canvas of a grayscale animation is
  covered by `png_apng_ct0_canvas*.png` (below).
- **A grayscale APNG's transparent canvas**: `png_apng_ct0_canvas.png` and
  its 16-bit twin, each against a file holding the same frames already
  expanded to RGBA, in `PngDecode.AGrayscaleApngIsComposedWithAlpha`, and the
  8-bit one against image-rs in the second-reference sweep; what the writer
  makes of it is read back by libpng (through ImageMagick), Pillow and
  image-rs.
- **Deliberate strictness is listed above**, under "Where this library is stricter than libpng".
- **Color a document brought from another format** is covered in
  `testPng_encode`: an ICC profile on the raster comes back byte for byte
  through a save and load, an sRGB transfer becomes `sRGB`, a gamma or a
  linear transfer becomes `gAMA`, a gamma outside 0.01 to 100 becomes nothing,
  and a PNG that arrived with its own color chunk keeps exactly that one.
  `testBmp_decode` carries the end-to-end pair: a BMP with a V5 embedded
  profile, saved as a PNG, keeps the profile intact.
- **Previously recorded deviations, all now gone:** a gamma that `gAMA` cannot
  state was converted to `uint32_t` anyway, which is undefined behaviour and
  not a large number, and was reachable from any BMP with a large V4 gamma;
  the Adam7 reassembly copied whole bytes per pixel, so below 8 bits it both smeared each sample over its neighbors and wrote past the end of every row; the palette writer stored one byte per index into a row sized for packed ones; the zlib Adler-32 and header were never read; PLTE on a truecolor image was rejected rather than ignored; only filter None was ever written; a truecolor image with tRNS lost its transparency on save; six of the eight EXIF orientations returned `GIMG_ERR_UNSUPPORTED`, which made any image carrying one fail to decode; an APNG frame declared past the edge of its canvas was composited there anyway, which was a heap write past the end of the canvas buffer reachable from any such file; a filter byte above 4 was treated as filter None rather than refused, so a corrupt row decoded to wrong pixels and reported success; bKGD and hIST were written before PLTE rather than after it, which cost the histogram entirely in libpng; and bKGD, sBIT and hIST were copied verbatim into files written with a different color type, so promoting a grayscale image with tRNS to truecolor left a two-byte bKGD where the format calls for six - which libpng reported as "bKGD: invalid".

---

Back to [Format and specification references](formats.md).
