@page format_webp WebP
<a id="md_documentation_2formats_2webp"></a>
<a id="md_libs_2image_2documentation_2formats_2webp"></a>

# WebP

Phases A–G of the WebP codec: the RIFF/`WEBP` container, `VP8X` canvas
geometry, chunk inventory (including bitstream chunks nested in `ANMF`),
carriage of `ICCP` / `EXIF` / `XMP `, **VP8L lossless picture decode**,
**ALPH plane decode**, **ANIM/ANMF animation** (frame items with offset,
duration, dispose and blend; decode returns the composited canvas),
**VP8L lossless encode**, a **VP8 lossy encode** (Intra16 or 4×4
predictors, a coefficient trellis, a finer segment, and an alpha plane;
see Save and `make webp-rd`), and **animation encode** (each item is the
canvas; the file stores the changed rectangle as a keyframe). See [Formats](formats.md).

Claims below are checked. The structure gate is `webpinfo` (committed
fixtures under `tests/data/webp/` plus outside corpora from
`tools/oracle/fetch.sh webp-refs`). Pixel identity for those same trees —
stills vs `dwebp -pam` (with this library's EXIF orientation apply),
animations vs `anim_dump -pam` — is `verify_webp_pixels.py`. Committed
fixture PAMs remain the unit-test goldens. Lossless saves are left in
`tests/out/webp/` and checked by `verify_webp_output.py`: `dwebp -pam`
must match the source pixels, our decoder must match `dwebp`, and the
file's size and encode time are printed beside `cwebp -lossless -exact`.
A VP8 keyframe is decoded, coefficient partitions, segmentation, and
the loop filter included, and matches `dwebp`. Chroma is upsampled
with the 9-3-3-1 kernel. A nonzero frame scale is left at the coded
size. An interframe predicts from the last, golden, and altref
pictures of the same sequence; a still interframe has no reference and
is corrupt. Lossy saves are accepted by `dwebp`; rate/distortion vs
`cwebp` is gated by `make webp-rd` at matched size. The reference is the pinned
`libwebp` 1.5.0 image in
`tools/oracle/containers/IMAGES` (`deb13-10`). This library does not
contain libwebp's source.

## Normative references

- **WebP Container Specification** (Google). Not an ISO/ITU standard; retrieved
  alongside the Phase A implementation (2026-09-29). Where it is silent,
  libwebp's `webpinfo` behaviour is treated as the practical reference for
  chunk listing.
- **VP8** (RFC 6386, *VP8 Data Format and Decoding Guide*). Keyframes and
  interframes. A still image's interframe is corrupt: it has no reference
  picture. An animation keeps the last, golden, and altref pictures across
  frames. Reconstruction follows that RFC. Keyframe pixels match `dwebp`,
  coefficient partitions and segmentation included. The 9-3-3-1 chroma
  upsample is the display step `dwebp` applies; the RFC leaves that
  conversion unspecified. The container tools refuse an interframe
  animation, so that path is checked by shifting `dwebp -yuv` of the
  keyframe.
- **VP8L** (Google's "WebP Lossless Bitstream Specification"). The prose is
  incomplete in places; **libwebp is the specification** wherever they
  disagree. Decode is required to be byte-identical to `dwebp`.
- **ALPH** is specified only by libwebp's decoder: header byte, uncompressed
  or headerless-VP8L payload, spatial unfilters, optional level reduction.
  Alpha samples in the VP8L path ride in the green channel.

Codec-owned allocations use the codec's allocator (default when NULL).

## Parts implemented

- RIFF form type `WEBP`, chunk walk with odd-size padding.
- `VP8X` feature flags and canvas width/height.
- Simple `VP8 ` / `VP8L` files: canvas from the bitstream header peek.
- Nested `ALPH` / `VP8 ` / `VP8L` inside `ANMF`, listed at absolute offsets the
  way `webpinfo` does.
- `ICCP`, `EXIF`, `XMP ` attached as `meta_raw` under format id `"webp"` with
  the chunk fourcc as the tag; EXIF orientation into `meta_common` when
  parseable. The `ICCP` profile is also put on every raster the decoder
  returns (a still's, or each animation canvas), as the PNG, JPEG and TIFF
  decoders do theirs, so a loaded WebP saved as JPEG, PNG, TIFF or BMP carries
  it; the raw block stays, which is what a WebP save reads while the raster still
  states that profile. Once the first frame's description has been changed - its
  raster's description set, or another raster attached that states something
  else - the block is stale and the raster's description is written instead
  (under `GIMG_META_KEEP_RAW_ONLY` too; a raster that states nothing writes no
  `ICCP` and is reported), and a later frame of an animation whose raster was
  given another description is reported. Until 2026-12-01 the old profile was
  written whatever the raster said. A ColorSpace tag in the `EXIF` chunk is
  restated with it, 1 for sRGB and 0xFFFF otherwise, as a JPEG save does
  ([JPEG](jpeg.md), *Color on save*). An `ICCP` payload
  that is not a usable profile is put on no raster (see the recovery table)
  and still stays in the raw block, as the file held it: the raw block is the
  chunk, and does not say its bytes are a profile.
- `max_decoded_pixels` applied to the canvas product at load.
- `max_chunk_size` applied to every chunk's declared payload, in
  `webp_push_chunk()` - the one function both the top-level RIFF walk and the
  nested walk inside an `ANMF` payload call, so a cap cannot be stepped around
  by putting a bitstream inside a frame. Added 2026-10-02; before that a RIFF
  file was the format this cap most obviously described and the one it did not
  reach.
- `max_metadata_size` applied to each `ICCP`, `EXIF` and `XMP ` chunk, through
  the same `gimg_metadata_verdict()` the other five codecs use. Added
  2026-10-02; before that these three were bounded by the length of the file
  and nothing else, and WebP was the only codec in this library that did not
  read the cap.
- **VP8L decode** to `GIMG_PIXEL_RGBA8`: prefix codes, LZ77, colour cache, and
  the four inverse transforms (predictor, cross-colour, subtract-green,
  colour-indexing). Top-level `VP8L` only (simple files and `VP8X`+`VP8L`
  with alpha carried in the VP8L stream).
- **ALPH decode** to an owned `width × height` alpha plane: methods 0
  (uncompressed) and 1 (headerless VP8L), filters none / horizontal /
  vertical / gradient. Level-reduction dithering is not applied — default
  `dwebp` leaves it off, so PAM alpha is the unfiltered plane.
- **VP8 decode** to `GIMG_PIXEL_RGBA8`: boolean decoder, segment / filter /
  quant / probability headers, intra prediction, inter prediction, the
  coefficient partitions of section 9.5, IDCT/WHT, the section 15 loop
  filter, the 9-3-3-1 chroma upsample, and the fixed-point YUV→RGB
  conversion `dwebp` uses. A nonzero frame-scale field is ignored and the
  coded size is emitted. An animation keeps the last, golden, and altref
  pictures across its frames, so an interframe predicts from earlier frames
  of that decode. The three are pointers to shared pictures, so refreshing or
  copying one moves no pixels, and a frame is kept as a reference only when
  the frame after it is a lossy inter frame: a run of key frames, or of
  lossless frames, holds none. Dispose and blend still follow the ANMF flags. When an
  `ALPH` chunk is present, its plane replaces the opaque alpha channel
  sample-wise. A still interframe is corrupt. A version above 3 is
  unsupported.
- **Animation** (`ANIM` / `ANMF`): one `GIMG_ITEM_FRAME` per ANMF (or a single
  `IMAGE` when there is only one frame), with duration in ms/1000, dispose
  `NONE`/`BACKGROUND`, and blend `SOURCE`/`OVER`. Frame offsets stay in
  codec-private state. Decode of item *i* returns the full VP8X canvas after
  compositing frames `0…i`, matching `anim_dump`. `ANIM` loop count and
  background colour are carried on the document. `max_frame_count` caps ANMFs.
  Each decode used to composite frames `0…i` from nothing, so walking an
  *N*-frame file cost N(N+1)/2 frame decodes. The document keeps two kinds of
  canvas, in a cache shared with the GIF and APNG decoders. The *head* is the
  canvas the last decode returned, and a decode of a frame at or after it
  starts there, so a forward walk decodes one frame a decode; frame 0 always
  replaces it, so a looping player's second pass is as cheap as its first,
  and otherwise it only moves forward. *Checkpoints* are the canvases that
  are the input to frames k, 2k, 3k, ..., with k = ceil(sqrt(N)) (fewer than
  sqrt(N) of them); a decode takes each one it draws through and starts from
  the later of the head and the checkpoint at or below its frame, so once
  that checkpoint exists no decode composites more than k frames, in any
  order. A forward walk passes through no checkpoint's frame and takes none.
  A frame that needs nothing from the frames before it for bitstream state
  (a lossless frame, a lossy key frame) starts from the canvas alone. A lossy
  inter frame continues from the VP8 sequence state the frame before it left
  (the reference pictures, the probabilities, the segment map), so a canvas
  whose next frame is one is kept with that state. The head holds the
  decoder's own: it is handed to the cache when a decode ends and taken back
  by the next one that needs it, not copied, and its three references share
  their pictures, so on top of the canvas it holds one picture (1.5 bytes a
  pixel) for each reference that differs from the others, which is one when
  every frame refreshes them all and three at most. A checkpoint holds a
  copy of its own (the same one to three pictures, the probabilities and the
  segment map), copied again for each decode that starts there, so that it
  shares nothing with a decoder on another thread. So inside a run of inter
  frames as outside one: a forward walk costs one frame decode a frame
  however long the run is, any other order at most k, and a decode that
  finds the head's state out (another thread has it) starts from an earlier
  canvas, which costs time and gives the same pixels. libwebp's own encoders
  write no inter frames and `anim_dump` refuses them; this library's writes
  key frames only, so the tests build inter-frame streams by hand.
  What the cache holds is bounded: the head (one canvas, 4 bytes a pixel,
  and its sequence state when the next frame is an inter frame), at most
  floor((N-1)/k) checkpoints of one canvas and, at an inter frame, one sequence
  state each, and a log of the frames' recoveries (one `GIMG_Diagnostic`
  each). Every block is taken through the document's allocator and so under
  the `max_memory` of the decode that takes it; a checkpoint is taken only
  when the cap has room for it, the checkpoints (and the window, below)
  never hold more than the share of that decode's `max_memory` its
  `GIMG_Decode_Options.anim_keep` names together (a quarter by default, 1 to
  100 percent, or nothing at `GIMG_ANIM_KEEP_NONE`), and a decode that runs out of
  memory after taking some gives them back and is made again without them (as
  is the turn to an EXIF orientation made after the decode in the same call),
  so a checkpoint only ever costs speed (the smallest `max_memory` a cold decode
  of the last of 48 lossless frames succeeds under is 36768 bytes with the
  cache and without it). Output is the same in every order:
  `testAnim_decode_cost` and `testWebp_inter_frames` compare sequential,
  reverse, backward-stepping, random and looping walks byte for byte with a
  cold decode of each frame, and count allocations: 48 lossless frames cost
  384 calls to walk forward against 202 for decoding the last frame cold; a
  reverse walk of 100 lossless frames 2871 against 413 (7.0 times; 20502, 51
  times, before the checkpoints), and of the 49-frame file with 44 inter
  frames 3292 against 629 (5.2 times; 14756, 25 times, before).
  With `GIMG_Decode_Options.anim_backward` = `GIMG_ANIM_BACKWARD_WINDOW` a decode that draws up from a checkpoint also keeps the canvases between it and its frame (the *window*, at most k - 1), so the decodes of a reverse walk after it draw one frame each: about 2N frame draws for the walk instead of N(k+1)/2, for up to twice the checkpoints' memory (`testAnim_decode_cost`: 400 frames, a quarter to a third of the bounded walk's allocation calls). A window entry
  before a lossy inter frame keeps its own copy of the VP8 sequence state,
  which the decode that starts there takes over. On the 49-frame file with 44
  inter frames a reverse walk costs 2167 allocation calls against 3292
  bounded, and holds at most 180236 bytes above the load against 118566.
  The cache also keeps what decoding the frames it covers recovered from,
  and a decode that starts from it reports those again (see Recoveries).
- **Duration.** An ANMF duration is 24 bits of milliseconds and an item's
  delay is a 16-bit numerator over 1000, so a duration above 65535 ms is
  clamped to 65535 and the load reports it.
- **`ALPH` beside `VP8L`.** `ALPH` is the alpha of a VP8 bitstream; a VP8L one
  carries its own. RFC 9649 section 2.7.1.2 says only that a frame containing
  VP8L "SHOULD NOT" contain an ALPH, so a file with one where an ALPH may
  stand - after VP8X, before the bitstream - is valid: the ALPH is ignored, in
  a still image and in an ANMF frame alike (a frame used to apply it), and
  nothing is reported, strict or not (until 2026-11-30 the load reported it
  as damage). Where an ALPH may not stand - in a file without VP8X, whose
  simple format has none, or after the bitstream, out of the order section
  2.7 requires - it is ignored too, and the load reports it as damage. The
  references, as black boxes (2026-11-30, a VP8L with alpha and an ALPH of
  all zeros): dwebp 1.5.0 and image-rs's image-webp read the valid still
  image exactly as without the ALPH, and webpmux takes such a frame out
  without it; libwebp's demuxer (behind Pillow, and webpinfo, which calls
  the frame an error and the still image a warning) refuses both, and
  image-rs refuses the frame, which are no other reading. dwebp and image-rs
  refuse the file without VP8X.
- **`ALPH` after `VP8 `.** Section 2.7 orders the chunks of the extended
  format, ALPH before the bitstream, as a MUST, and the simple format has no
  ALPH; an ALPH after a VP8 bitstream is damage, which the load reports at
  the ALPH chunk and a strict load refuses (until 2026-11-30 it was applied
  without a report). The references read it two ways, measured as black
  boxes on 2026-11-30 (a VP8 of `cwebp -noalpha`, an uncompressed ALPH whose
  samples all differ): dwebp 1.5.0 ignores it (the still image is opaque);
  image-rs's image-webp applies it to a still image whose VP8X declares
  alpha, and ignores it in a frame, in the simple format and under a VP8X
  without the alpha flag; libwebp's demuxer (Pillow 11.1) refuses the still
  image with VP8X and the frame, and reads the simple-format file without
  the ALPH; webpmux will not take such a frame out, and webpinfo calls every
  one of them an error. Ignoring it is every reading but image-rs's still
  image, so it is the default, and `GIMG_Load_Options.webp_late_alph` =
  `GIMG_WEBP_LATE_ALPH_APPLY` applies it where image-rs does - a still
  image whose VP8X declares alpha - and nowhere else, since no reference
  applies one anywhere else. The warning says which was done.
- **`ALPH` before `VP8 ` without `VP8X`.** The simple format (section 2.5)
  is one VP8 chunk, and ALPH belongs to the extended format, so an ALPH in a
  file without VP8X is damage wherever it stands. dwebp 1.5.0, libwebp's
  demuxer (Pillow 11.1) and image-rs all refuse such a file, measured as
  black boxes on 2026-11-30, and a refusal is no other reading, so there is
  no option: the ALPH is ignored, as one after the bitstream is by default,
  the picture is the VP8's alone (opaque), and the load reports the ALPH as
  damage at its chunk, which a strict load refuses. Until 2026-11-30 it was
  applied without a report.
- **VP8L encode** of a still image (first document item): Huffman over
  literals, subtract-green when `webp_effort` ≥ 1, optional `ICCP` / `EXIF` /
  `XMP ` via `VP8X`. See Save.
- **VP8 lossy encode** when `webp_lossless = GIMG_WEBP_COMPRESS_LOSSY`:
  Intra16 or sixteen 4×4 predictors, a coefficient trellis priced at
  the neighbor context, and a finer segment quantizer on a macroblock
  the 16×16 predictors cannot
  explain. Non-opaque input adds an `ALPH` chunk, VP8L of the green
  channel when that is shorter than the raw plane; the colour stays
  straight (a fully transparent sample's RGB is zeroed). See Save and
  `make webp-rd`.

## Memory of a still decode

A decode holds the output raster, four bytes a pixel, and a working set
beside it; the figures are measured by `testWebp_decode_memory` through an
allocator that tracks its live bytes, and stated there as multiples of the
raster.

- **VP8L** decodes into one buffer of the picture's size, undoes every
  inverse transform in it (the predictor, the cross-colour and
  subtract-green transforms read a pixel before they write its slot, and the
  colour-index unpack moves its packed input to the end of the buffer first),
  converts the words to RGBA bytes in place, and hands the buffer to the
  raster. The picture exists once: a peak of about 1.1 times the raster,
  where it was about 3.3 (the decoded words, then two further full-size
  buffers for the transforms, then the raster beside them). The prefix-code
  node pool starts at 4096 nodes and doubles as the codes need, so a small
  picture does not carry a large one's tables; a meta image that names more
  groups than the rest of the stream has bits for (20 a group at the least)
  is refused before anything is sized from the count.
- **VP8** keeps the three planes (1.5 bytes a pixel), the per-macroblock mode
  records and the raster. A frame's finished picture becomes a reference
  picture (shared by the references that hold it, never copied) only when a
  later frame will read it: in an animation, when the next frame is a lossy
  inter frame. A still decode, and a key frame followed by anything else,
  makes none. The mode records, skip flags and non-zero maps are freed before
  the raster is allocated.
- **ALPH** is decoded before the colour picture when the bitstream header
  gives its size, so its working set is gone first and only the plane (one
  byte a pixel) stands beside the colour decoder. A lossless-compressed plane
  is the decoder's own green plane, unfiltered in place and trimmed, not a
  copy of it.
- `max_memory` bounds the live total of the call, as everywhere
  (`stream.h`); the whole-file read, the raster and every working buffer pass
  through it, and a request that would take the sum past it fails the call
  with `GIMG_ERR_LIMIT` before the allocator is asked. The decoder's total is
  at most the raster plus a small working set, so a cap a little above the
  raster is enough. A VP8 key frame's mode records are the largest remaining excess
  (160 bytes a macroblock, 0.6 bytes a pixel) and are held until the loop
  filter has run.

### What a header can ask for

A frame's size is stated in a few bytes, and a stream can be sound and tiny at
any size (a flat 4096 x 4096 picture is under 30 KB in either WebP, and a hand-built
one is a few hundred bytes),
so the size alone is no evidence of anything. What the decoder does is to
charge each allocation to the data that has been read, not to the declaration:

- **VP8** sizes nothing from the picture until the first partition has shown
  that it holds a mode record for every macroblock. The mode records grow as
  they are read (from 256 up, by doubling), and the planes and non-zero maps
  grow by rows as the token partitions are decoded. A partition that has run
  past its end is `GIMG_ERR_CORRUPT` as before, but is now found where it
  happens and not after the last macroblock: it only ever runs further past,
  so the verdict is the same one, reached early. A 52-byte file declaring
  16383 x 12287 asks the allocator for about 5 KB in all and returns at once;
  it asked for 447 MB and ran a million macroblocks (about a second) before.
  In an animation the three reference pictures are allocated after the first
  partition has been read, for the same reason, and a still keeps none.
- **VP8L** refuses a picture before its pixel buffer is allocated when every
  green code has two or more symbols and the bits left cannot make that many
  pixels: a symbol of such a code costs at least one bit and makes at most
  4096 pixels (the longest backward copy). A stream with a one-symbol green
  code makes pixels for nothing and is not judged by this, because it is
  sound at any size.
- **ALPH beside VP8**: the alpha plane is decoded first (above), so the
  colour frame's first partition is read before the plane is built, and a
  frame that cannot hold its macroblocks is refused without it.
- What remains is the cost of a sound, highly compressible file, which is the
  output the caller asked for. `max_decoded_pixels` and `max_memory` bound
  it, and an animation's canvas is allocated at the size the `VP8X` header
  states for the same reason.

## YUV→RGB (a match, not a derivation)

VP8 produces YUV 4:2:0. Turning that into RGB is a choice of matrix, range and
rounding. This codec **matches libwebp 1.5.0's fixed-point conversion and
fancy upsampler** exactly — the same path `dwebp` uses — rather than deriving
a floating-point conversion that would disagree by ±1 forever. Say so on every
oracle comparison: identity with `dwebp -pam` is the gate, not "close to BT.601".

## Save

Default is lossless (`VP8L`). `gimg_doc_save(..., "webp", ...)` writes a
simple RIFF/`WEBP`/`VP8L` file, or an extended file with `VP8X` when `ICCP` /
`EXIF` / `XMP ` are preserved. Options: `webp_effort` (0–9; ≥1 applies
subtract-green for lossless when the literal histogram shrinks, ≥2 also
applies one spatial predictor when that histogram shrinks and then LZ77,
≥3 adds a cross-colour transform when the finished bitstream is shorter,
≥4 also tries a palette of at most 256 colours and keeps it when the file
is smaller; the main image also keeps a Huffman image when several tree
groups encode smaller than one; for lossy, the quantizer ladder whose
effort 4 is index 26), `webp_exact`
(preserve RGB under full transparency, lossless only), and `webp_lossless`
(`GIMG_WEBP_COMPRESS_LOSSLESS` by default, or `GIMG_WEBP_COMPRESS_LOSSY` for
the VP8 encoder). A document of several items is an animation: each
item is the canvas at that moment. The written `ANMF` is the
rectangle that differs from what is already showing, grown so its
origin is even, with blending off, so a later load shows those
pixels. Each frame's bitstream is a keyframe. A frame that changes nothing is one pixel at the origin, so
its duration is kept. The frame delay
is stored as milliseconds. Dispose to background is written; dispose
to previous, and a frame that is not the canvas size, are refused.
`ANIM` always carries a loop count and a background colour, because
the chunk cannot omit either: an absent count is written as 0 (repeat
forever) and an absent colour as transparent black. A single item stays
a still. Non-8-bit sources are refused. Lossy with non-opaque alpha
writes an `ALPH` chunk, inside the `ANMF` when the file is an animation.

**Lossless.** Round-trip through this library's decoder is identity. Outside
consumers (`dwebp`, Pillow, ImageMagick) decode the bytes to the same pixels.
On the 32×32 `lossless_gradient` fixture at effort 2 and effort 4 this
encoder wrote **48** bytes against `cwebp -lossless -exact` at **60** bytes
(measured 2026-09-30 in `deb13-8`; `dwebp -pam` matched the fixture). The
stream is one predictor, the same shape as that `cwebp` file. No
cross-colour grid shortened it, so effort 4 stays at 48. Effort 1, literals
with subtract-green only when the histogram shrinks, is **1950** bytes
(2160 when subtract-green was unconditional and the image used one Huffman
group). That fixture has more than 256 colours, so the palette pass does
not apply. On `lossless_checker` effort 4 writes **46** bytes (62 without
the palette).

**Lossy.** Each macroblock is one of the four Intra16 predictors
(DC, vertical, horizontal, true motion), or sixteen 4×4 predictors
when that scores better. A 4×4 macroblock has no Y2 block: each
subblock is a full sixteen-coefficient block on probability type 3,
and its DC uses the luma DC quantizer. The score is the quantized
reconstruction's error plus the bool-coder cost of the modes and the
tokens. One bit is priced at the luma AC quantizer step, and the
earlier choice stays when the scores are equal. An
Intra16 residual is the Walsh-Hadamard of the sixteen DC coefficients
and the 4×4 DCT of the rest (RFC 6386 section 14), predicted from the
reconstruction the decoder will see. RGB becomes YUV with the ITU-R
BT.601 studio matrix that RFC cites, at scale 2^16; chroma is the mean
of each 2×2 and uses the same four predictors. After the deadzone
quantizer, a backward pass drops a coefficient when its tokens cost
more than the error it removes. A macroblock whose best DC, vertical
or horizontal predictor still leaves more than 80000 of squared error
takes a finer segment index (section 9.3). At effort 4 that index is
18, eight steps under the frame quantizer. A picture where every
macroblock agrees stays on one quantizer. The section 15 normal
filter then runs at the level whose filtered reconstruction is
closest to the source. The level is six bits either way, so a flat
picture, where every level ties, stays off. Prediction keeps the
unfiltered samples. A non-opaque picture writes
`VP8X` and an `ALPH` plane. The plane is a VP8L bitstream of the green
channel when that is shorter than the raw bytes, and the raw plane
otherwise. The colour is
straight, as WebP's alpha is: only a fully transparent sample has its RGB
zeroed before the VP8 frame. The bool
writer renormalizes from the section 7 range invariant (encoder range
is one less than the decoder range). Accepted by `dwebp` and by this
decoder. The quantizer ladder follows libwebp's single-segment
`QualityToCompression` at `cwebp` qualities 15, 35, 50, 65, 75, 80,
85, 90, 95 and 100, so effort 4 is index 26, the same index
`cwebp -q 75` writes when the frame has one segment. On a 16×32
one-pixel checkerboard at that effort both macroblocks take the
finer index and the 4×4 predictors write **186** bytes. One bright
pixel on black at effort 2 takes the finer index and is **60** bytes.
On the RD corpus the gray ramp is 102 bytes at 49.3 dB against
`cwebp -q 75 -m 0` at 104 bytes and 49.7 dB. Hopper is 3556 bytes at
34.1 dB against 3930 at 33.6 dB, and the copyleft logo is 3884 at
45.1 dB against 4574 at 43.3 dB. The 200×300 and 300×300 gray type
is 880 bytes at 47.6 dB and 1072 at 48.2 dB, against 1388 at 47.5 dB
and 1880 at 47.9 dB. The two pictures with a partial alpha plane are
in that report as well, scored on the opaque pixels. The caption is
10398 bytes at 23.8 dB against 9658 at 24.1 dB, and the transparent
image is 8746 at 26.7 dB against 9902 at 26.7 dB. Rate and
distortion vs that baseline are reported by
`make webp-rd` (PNG corpus from `tools/oracle/fetch.sh webp-rd`; axes:
bytes and PSNR-RGB over opaque pixels).

**That target is a gate, not only a report, and the bar is stated at
matched size.** Bytes and quality trade against each other, so neither
column alone can be a bar: a PSNR floor is passed by spending bytes and
a byte ceiling by dropping quality. So for each file it binary-searches
`cwebp -m 0`'s own `-q` for the largest output no larger than ours, and
compares one number - how far behind we are at the same price. Measured
2026-10-02 against libwebp 1.5.0: **mean +2.20 dB, worst -0.78 dB**
(`pillow/bw_gradient.png`, a 256x10 gradient in 102 bytes), with the
matched point landing within 2.3% of our byte count on every file and
within 0.5% on nine of twelve. The bars are 1.5 dB per file and +1.0 dB
on the mean, and a file whose matched point is further off than 3% is a
failure rather than a row, because the comparison cannot be stated for
it. `--no-bar` restores the report-only behaviour.

Armed three ways: tightening either bar names the files it catches, and
an encoder wrapper that pads every output to twice the bytes - identical
pictures, double the rate - fails on five files and on the mean while
the `psnr_ours` column does not move at all, which is the regression a
one-axis bar is unable to see.

## Compliance checklist

| Area | Supported | Rejected / limitation |
|------|-----------|------------------------|
| Container | RIFF/`WEBP`, `VP8X`, chunk walk | truncated header, RIFF size past EOF, chunk size past end → `GIMG_ERR_CORRUPT` |
| Canvas | from `VP8X` or VP8/VP8L peek | unknown size → `GIMG_ERR_CORRUPT`; over `max_decoded_pixels` → `GIMG_ERR_LIMIT` |
| Chunks | every RIFF chunk's declared payload bounded by `max_chunk_size`, nested `ANMF` bitstreams included | over the cap → `GIMG_ERR_LIMIT`; declared past the RIFF end → `GIMG_ERR_CORRUPT` |
| Metadata | `ICCP`/`EXIF`/`XMP ` on the document, each bounded by `max_metadata_size` | over the caller's cap → `GIMG_ERR_LIMIT`; past the built-in 4 MiB guard → dropped with a warning, because an oversized profile says nothing about whether the picture decodes |
| Metadata on save | `GIMG_META_STRIP_GPS` removes the GPS directory from `EXIF` and leaves `XMP ` out (it can carry a location and is not parsed); `GIMG_META_NORMALIZE_EXIF` rewrites `EXIF` | Exif the library cannot parse under either policy fails the save rather than passing through |
| Metadata not carried | `EXIF` is written from the raw block under the format id `"webp"` only; `XMP ` from that block, or, when the document has none, from the packet `gimg_meta_raw_xmp()` gives (a JPEG's main and extended XMP joined, a PNG's or a TIFF's packet); `ICCP` from the raw block, the raster's profile, or a profile built for the color model the raster states without one (`gimg_color_icc_synthesize()`, as a JPEG's is: read back and used only when it states the raster's model; until 2026-11-30 such a model was left out in silence) | Exif that arrived in another format, the resolution, the description, comments and text have no place, and a save with `GIMG_Save_Report.diagnostics` set names each kind dropped ([API options, "What a save could not carry"](../api-options.md)). A loop count or frame delays on a one-item document are dropped, and an item's thumbnail or alternate role becomes an animation frame. The decoder puts a file's profile on the raster as well as leaving it in the `ICCP` block, so a loaded WebP saved as another format carries it; `GIMG_META_KEEP_COMMON_ONLY` writes the `ICCP` from the raster (its profile, or one built for its model) and no other block, as every writer keeps color under that policy (until 2026-11-30 this writer alone wrote none under it, and reported the profile or the model as dropped). A model no profile can be built for (half a model, or a value no profile holds) is reported once, *"Color description dropped: a WebP states color only as an ICCP profile, and none could be built ..."*; libwebp's `webpinfo`, ExifTool, ImageMagick and Pillow read the built profile of an sRGB or Adobe RGB raster. The background color reaches only an animation's `ANIM` chunk; an item's disposal is written in its `ANMF` (dispose-to-previous is refused), and every frame is written without blending, so an item's blend operation is reported dropped. A file past the 4 GiB a RIFF size can state is refused with `GIMG_ERR_LIMIT` |
| VP8L decode | byte-identical to `dwebp -pam` | corrupt bitstream → `GIMG_ERR_CORRUPT` |
| ALPH plane | byte-identical to `dwebp` alpha | corrupt → `GIMG_ERR_CORRUPT` |
| VP8 decode | keyframe and, in one sequence, interframe → RGBA, optional ALPH merge, 9-3-3-1 chroma; a keyframe matches `dwebp` | a still interframe → `GIMG_ERR_CORRUPT`; version above 3 → `GIMG_ERR_UNSUPPORTED` |
| Animation | ANMF → `FRAME` items; composite matches `anim_dump -pam` | rectangle past canvas / no bitstream → `GIMG_ERR_CORRUPT`; over `max_frame_count` → `GIMG_ERR_LIMIT` |
| Encode | VP8L still (default) or VP8 lossy, with an `ALPH` plane (VP8L when shorter) when the lossy picture is non-opaque; a multi-item document is `ANIM`/`ANMF`, each frame the rectangle that changed; optional ICCP/EXIF/XMP; lossless round-trip identity | non-8-bit, a frame that is not the canvas size, or dispose-to-previous → `GIMG_ERR_UNSUPPORTED`; over the frame cap → `GIMG_ERR_LIMIT` |

## Recoveries

What the codec goes round rather than refuses is reported. At decode each
recovery appends one `GIMG_DIAG_WARNING` to `GIMG_Decode_Options.diagnostics`
when it is set, and `GIMG_Decode_Options.strict` turns it into
`GIMG_ERR_CORRUPT` with no raster (and a `GIMG_DIAG_ERROR`); the pixels are
the same either way. At load each is a `GIMG_DIAG_WARNING` in the diagnostics
passed to `gimg_doc_load()`, and `GIMG_Load_Options.strict` refuses the load
at the first damage, or the first recovery when there is none, with the
result its `cause` names (see [API options, "What a decode or a load recovers from"](../api-options.md)): a frame
duration past 65535 ms, which ANMF's 24 bits allow and an item's delay does
not hold, is `GIMG_ERR_UNSUPPORTED`; a metadata chunk past the built-in guard
is left out for the default of `max_metadata_size`, `GIMG_ERR_LIMIT`; the
rest is damage, `GIMG_ERR_CORRUPT`. All carry codec `webp`; `chunk_or_tag_id` is the
chunk's four letters read as a big-endian number (`'ANMF'` is `0x414E4D46`).

| When | What | Item, part | Offset | What the codec does |
|---|---|---|---|---|
| Decode | A VP8 partition the bool decoder runs past, by no more than the two bytes it allows (counting the warm-up's bytes a partition under two bytes lacks) | The frame; 0 for the first partition, 1 + *n* for token partition *n* | Where the partition ends | The missing bytes are read as zeros |
| Load | An ANMF duration above 65535 ms | The frame | The ANMF chunk | Clamped to 65535 ms |
| Load | `ALPH` beside `VP8L` where the container does not allow one (without VP8X, or after the bitstream), in a still image or a frame; one between VP8X and the VP8L is valid and ignored without a report | The image or frame | The ALPH chunk | Set aside |
| Load | `ALPH` after a `VP8 ` bitstream, out of the order RFC 9649 section 2.7 requires, in a still image or a frame | The image or frame | The ALPH chunk | Ignored; with `webp_late_alph` = `GIMG_WEBP_LATE_ALPH_APPLY`, applied in a still image whose VP8X declares alpha, and the warning says so |
| Load | A second `VP8 `, `VP8L` or `ALPH` chunk in a still image | 0 | That chunk | Only the first is used |
| Load | One to seven bytes at the end of the RIFF payload | none | Where they start | Ignored |
| Load | An ICCP profile that is not one, is damaged, or is a matrix/TRC profile whose white, colorants or curve are not usable (see [API options, "Color info"](../api-options.md)) | none | The ICCP payload | Left out of every decoded raster's colour description; kept in the raw blocks, so a WebP save writes it back. Until 2026-11 it was attached |

A partition that runs dry is damage and not the end of a sound stream: every
lossy file in `tests/data/webp`, from libwebp and from this library's writer,
decodes with the allowance set to zero, which the decode-diagnostics test
`DecodeDiagWebp.NoFixtureRunsDry` measures again on every run. Past the allowance
the frame is refused, as libwebp does. A partition shorter than the two bytes
Section 7.3 warms the decoder with lacks those bytes as surely as one read
past its end, so once anything is read from it they count toward the
allowance as well as the report: an empty partition the rows read from has
no allowance left for bytes past its end. (They used to be reported but not
counted, which let such a partition run two bytes further than any other
before the frame was refused.)

Decoding frame *i* of an animation composites frames `0…i`, so a recovery in
an earlier frame is reported under that frame's item, whether the frames are
decoded again or the decode starts from a cached canvas.

A lossless stream that runs out inside the extra bits of its last backward
reference used to decode that reference with a wrong distance and return
`GIMG_OK`; it is refused with `GIMG_ERR_CORRUPT`. A lossy inter frame that
keeps segmentation on without a map, when the frame before it had none,
reads segment 0 for every macroblock: segment ids persist from frame to
frame (RFC 6386 section 9.3) and start at 0, so that is the state the stream
left, not a recovery.

## Where this codec differs from libwebp

| Case | This codec | Elsewhere |
|---|---|---|
| VP8L / ALPH samples | match `dwebp -pam` | same |
| VP8 bitstream | keyframe and interframe; a keyframe matches `dwebp` | `dwebp` and `anim_dump` refuse an interframe animation |
| Anim composite | match `anim_dump -pam` | same |
| Lossless save | round-trip identity; accepted by `dwebp`; effort ≥ 2 uses one predictor and LZ77 when the residual histogram shrinks; effort ≥ 3 adds cross-colour when the file is shorter; effort ≥ 4 keeps a palette when it is smaller; a Huffman image is kept when it is smaller | gradient effort 4 is 48 bytes, `cwebp -lossless -exact` is 60; see Save |
| Lossy save | Intra16 or 4×4 predictors, trellis, segment quantizers, the section 15 normal filter, and an ALPH plane that is VP8L when that is shorter; accepted by `dwebp` and by our decoder | `make webp-rd` gates it against `cwebp -m 0` at matched size: 1.5 dB per file, +1.0 dB on the corpus mean. Effort 4 is quantizer index 26, the same single-segment index as `cwebp -q 75 -m 0` |
| Dispose to background | clears the frame rect to transparent (libwebp) | same; ANIM bgcolor is reported, not painted on dispose |
| VP8L / ALPH oracle count | one reference (libwebp) | wrappers around the same code are not additional oracles |
| VP8 oracle count | **one reference (libwebp)**, the same as VP8L | FFmpeg's and libvpx's native VP8 decoders would be independent readings and are not wired; see Not implemented |
| VP8 implementation | written here from RFC 6386, including the coefficient tables | `check-vp8-tables` regenerates `webp_vp8_proba.inc` from the RFC and diffs it |

## Tested scope

- Fixtures under `tests/data/webp/`: simple lossy/lossless, lossy+alpha,
  lossless+alpha, EXIF via `webpmux`, animation via `img2webp` / `webpmux`
  (including a non-zero frame offset and dispose-to-background), gradient and
  checkerboard lossless files, ALPH method 0/1 fixtures from `cwebp`
  `-alpha_method` / `-alpha_filter`, plus crafted uncompressed ALPH round
  trips for every spatial filter, and truncated / oversized-RIFF corrupt
  cases.
- Outside-written corpora fetched by `tools/oracle/fetch.sh webp-refs` into
  `third_party/webp-refs/` at the commits `tools/oracle/VERSIONS` names:
  Google's `libwebp-test-data`, imazen `codec-corpus` (`webp-conformance/`),
  Pillow `Tests/images/*.webp`, image-rs `tests/images/webp/` (plus the
  regression panic fixture), and golang.org/x/image `testdata/*.webp`.
  None of these are committed. Structure and pixel gates cover every file
  libwebp accepts; files it refuses (intentional bad inputs in those trees)
  are skipped.
- Structure vs `webpinfo` (`verify_webp_structure.py`).
- Still and animation pixels vs `dwebp` / `anim_dump`
  (`verify_webp_pixels.py` via `dump_webp_raster`): committed fixtures and
  outside corpora together. EXIF orientation is applied on decode (as for
  every codec); the gate remaps `dwebp`'s bitstream pixels the same way.
  Colour under a fully transparent pixel is not compared (`dwebp` keeps YUV
  residue; `anim_dump` clears it).
- Committed fixture PAMs vs unit tests for lossless/lossy/ALPH/anim.
- VP8 keyframe features vs `dwebp` (`verify_vp8_intra.py`): intra modes,
  the loop filter (including sharpness and the simple filter), and
  segmentation. Coefficient partitions and the frame-scale file are in
  the pixel gate, which decodes at the coded size.
- VP8 interframes (`verify_vp8_inter.py`). A skipped zero-motion frame
  matches `dwebp` of the keyframe. An integer or fractional motion
  vector matches that keyframe's YUV shifted with the edge repeated,
  then the 9-3-3-1 upsample: bicubic on version 0, bilinear on version
  1, and the integer sample on version 3. The same shift checks a
  top/bottom split, a golden and an altref kept from the keyframe, a
  sign-bias flip of the nearest vector, and a simple loop-filter edge
  between two macroblocks. `cwebp` and `dwebp` run in the oracle
  image. The animation is written under `tests/out/` because the
  container tools refuse an interframe payload.
- Lossless save: round-trip identity through this decoder; outside acceptance
  by `dwebp`, Pillow and ImageMagick; size vs `cwebp -lossless -exact` on
  `lossless_gradient` published on the Save section (48 vs 60 bytes at
  effort 2 and 4). Effort 4 is no larger than effort 2, which is smaller
  than effort 1, on that fixture.
- Lossy save: unit tests for a decodable round-trip, a gradient that
  stays uneven inside one macroblock, a ramp whose bit cost moves the
  top-left block off the horizontal predictor, a vertical step whose
  lower block is the vertical predictor, a one-pixel checkerboard whose
  4×4 predictors write 186 bytes, a one-pixel spike at effort 2 writes
  60 bytes, a flat block beside a checkerboard that sets the segment
  flag, a filter level that stays 0 on a flat picture and is
  15 on a horizontal ramp, an alpha plane kept exactly, and `make webp-rd`
  against `cwebp -m 0` at matched size on `third_party/webp-rd/`
  (`tools/oracle/fetch.sh webp-rd`).
- Unit tests: load, VP8L/VP8 decode, ALPH plane match, filter round trip,
  anim geometry/dispose/blend, lossless animation round-trip, a
  changed rectangle, an unchanged frame that keeps its duration, lossy
  animation decode, lossless save round-trip, lossy
  decodable / gradient / ramp / step / checker / spike / segments /
  skip / filter level / alpha.
- Fuzz: `fuzz_webp_load` with seeds from the fixture set, which loads *and*
  decodes every item, so both bitstream decoders are reachable from it; and
  `fuzz_webp_encode`, added 2026-10-02, which saves each input as VP8L and as
  VP8 and reads both results back. Both compressors on every unit on purpose:
  they share a container and nothing else, so a harness that ran only the
  default would leave the lossy encoder - the larger of the two - unreached.

## Not implemented

- **A second independent reading of the VP8 bitstream.** Every pixel gate here
  compares against `dwebp`, and Pillow, ImageMagick and GdkPixbuf all link
  libwebp, so the count is one reference and not four. What would close it: FFmpeg's native decoder (`libavcodec/vp8.c`)
  and libvpx are separate codebases written from RFC 6386, both are Debian
  packages, and both would go in the oracle image pinned by full version.
  Until then the only reading independent of libwebp is `check-vp8-tables`,
  which covers the coefficient tables and not the decoder around them.

  This entry replaces a compliance row that claimed "three readings for the
  bitstream" from 2026-09-29 to 2026-10-02. FFmpeg and libvpx appeared exactly
  once in this repository during that time - in that claim. The row was written
  while VP8 decode was still vendored libwebp code and survived both its
  removal and the rewrite from the RFC.

---

Back to [Formats](formats.md).
