@page image_functions_index Function index
<a id="md_documentation_2functions-index"></a>
<a id="md_libs_2image_2documentation_2functions-index"></a>


The complete API reference is generated from the header files. Below is a categorized index of the main public APIs; see the headers and [API Options and Types](api-options.md) for details.

## Codec (load, save, decode, probe)

- **Registry:** `gimg_codec_create_stub`, `gimg_codec_create_stub_with_allocator`, `gimg_codec_register`, `gimg_codec_destroy`, `gimg_codec_count`, `gimg_codec_by_index`, `gimg_codec_by_name`, `gimg_codec_name`, `gimg_codec_capabilities` — see `ghoti.io/image/codec.h`.
- **Probe and dispatch:** `gimg_probe`, `gimg_doc_load`, `gimg_doc_save`, `gimg_item_decode`, `gimg_item_ensure_decoded` — see `ghoti.io/image/codec.h`. Options and types (e.g. **GIMG_Load_Options**, **GIMG_Save_Options**, **GIMG_Decode_Options**, **GIMG_Save_Report**) are documented in [API Options and Types](api-options.md).

## Document and item

- **Document:** `gimg_doc_create`, `gimg_doc_create_with_allocator`, `gimg_doc_destroy`, `gimg_doc_item_count`, `gimg_doc_item`, `gimg_doc_set_item_count`, `gimg_doc_meta_raw`, `gimg_doc_ensure_meta_raw`, `gimg_doc_copy`, `gimg_doc_copy_with_allocator`, `gimg_doc_from_raster`, `gimg_doc_from_raster_with_allocator` — see `ghoti.io/image/doc.h`.
- **Item:** `gimg_item_role`, `gimg_item_role_subject`, `gimg_item_set_role`, `gimg_item_raster`, `gimg_item_set_raster`, `gimg_item_copy`, `gimg_item_frame_delay`, `gimg_item_set_frame_delay`, `gimg_item_dispose_op`, `gimg_item_set_dispose_op`, `gimg_item_blend_op`, `gimg_item_set_blend_op` — see `ghoti.io/image/doc.h`.
- **Document screen properties:** `gimg_doc_background_color`, `gimg_doc_set_background_color`, `gimg_doc_clear_background_color`, `gimg_doc_pixel_aspect_ratio`, `gimg_doc_set_pixel_aspect_ratio`, `gimg_doc_clear_pixel_aspect_ratio` — what the file says belongs behind the image and what shape a pixel is. Both are read, written and cleared through the file; neither is *applied* to the pixels. The document's pixel aspect ratio is its first item's. See `ghoti.io/image/doc.h`.
- **Item pixel aspect ratio:** `gimg_item_pixel_aspect_ratio`, `gimg_item_has_own_pixel_aspect_ratio`, `gimg_item_set_pixel_aspect_ratio`, `gimg_item_clear_pixel_aspect_ratio`, `gimg_item_share_doc_pixel_aspect_ratio` — an item shares the document's ratio or states its own (a ratio, or none), as a TIFF page does; see `ghoti.io/image/doc.h`.
- **Document animation (how many times to play):** `gimg_doc_loop_count`, `gimg_doc_set_loop_count`, `gimg_doc_clear_loop_count` — GIF's NETSCAPE2.0 count, APNG's `acTL` `num_plays`, and WebP's ANIM loop count under one accessor; 0 means forever, and a file may declare nothing at all. See `ghoti.io/image/doc.h`.
- **Item:** `gimg_item_raster`, `gimg_item_set_raster`, `gimg_item_copy` — see `ghoti.io/image/doc.h`.
- **Item metadata:** `gimg_item_meta_raw`, `gimg_item_meta_common`, `gimg_item_has_own_meta`, `gimg_item_ensure_own_meta`, `gimg_item_share_doc_meta` — an item shares the document's metadata (which is its first item's) or has its own, which replaces the document's for that item; see [API options, "Per-item metadata"](api-options.md) and `ghoti.io/image/doc.h`.
- **Item animation (frame delay, dispose, blend):** `gimg_item_frame_delay`, `gimg_item_set_frame_delay`, `gimg_item_dispose_op`, `gimg_item_set_dispose_op`, `gimg_item_blend_op`, `gimg_item_set_blend_op` — see `ghoti.io/image/doc.h` and [API options, "Animation (item frame API)"](api-options.md).

## Core and diagnostics

- **Result and diagnostics:** `gimg_result_string`, **GIMG_Result**, **GIMG_Diagnostics**, **GIMG_Diagnostic** — see `ghoti.io/image/core.h`.
- **Diagnostics lifecycle:** `GIMG_DIAGNOSTICS_INIT`, `gimg_diagnostics_default`, `gimg_diagnostics_init`, `gimg_diagnostics_append`, `gimg_diagnostics_clear`, `gimg_diagnostics_destroy` — see `ghoti.io/image/core.h` and [API options, "Diagnostics API (lifecycle)"](api-options.md).

## Raster copy and comparison

- **Raster copy:** `gimg_raster_copy`, `gimg_raster_copy_with_allocator` — allocate a new raster with the same dimensions and format, copy pixel data (row-by-row, source stride respected) and color info; caller owns the result. See `ghoti.io/image/raster.h`.
- **Raster comparison:** `gimg_ops_raster_equal` — returns true if dimensions, format, and pixel data match (strides may differ); color info is not compared. See `ghoti.io/image/ops.h`.

## Geometry: cropping, resizing, compositing, turning

See [Geometry: cropping, resizing and compositing](modules/geometry.md) for what the resize filters mean and which to ask for.

- **Crop:** `gimg_ops_crop` — cut a rectangle out of a raster. The rectangle must lie wholly inside the source; one that leaves it is refused rather than clamped, because a silently smaller result hides an off-by-one in the caller. Works for any format whose pixel is a whole number of bytes, which is wider than the resampler reaches. See `ghoti.io/image/ops.h`.
- **Resize:** `gimg_ops_resize`, `gimg_resize_options_default` (or `GIMG_RESIZE_OPTIONS_INIT`) — one separable resampler with five kernels. `GIMG_FILTER_AUTO` is the zero value and a **pinned** alias for `CATMULL_ROM`; it never selects `NEAREST`, because nothing about a raster says whether its samples are colours or labels. `GIMG_FILTER_NEAREST` is the one that returns a value which was in the source. RGBA is filtered premultiplied. `GIMG_RESAMPLE_SPACE_LINEAR` averages light rather than encoded values: the curve comes from the raster's `GCOL_Color_Info` via libs/color, and an unstated transfer is the caller's assertion of sRGB.
- **Colour transform:** `gimg_ops_transform_color`, `gimg_color_transform_options_default`, `gimg_color_transform_options_srgb` — explicit CMM through libs/color. Load/save only carry profiles; this is the step that remaps samples (matrix/TRC or LUT/CMYK ICC) into a caller-chosen destination: RGBA, gray and CMYK at 8, 12 and 16 bits, RGBA and gray float (unbounded); the result keeps the source depth.
- **Composite:** `gimg_ops_composite` — draw one raster onto another at a signed offset, clipped; `GIMG_COMPOSITE_SOURCE` for any matching format, `GIMG_COMPOSITE_OVER` (Porter-Duff, straight alpha) for RGBA. A source entirely outside the destination draws nothing and returns `GIMG_OK`.
- **Mirrors and quarter turns:** `gimg_ops_flip_horizontal`, `gimg_ops_flip_vertical`, `gimg_ops_rotate_90_cw`, `gimg_ops_rotate_90_ccw`, `gimg_ops_rotate_180` — in place, any whole-byte format. Each forwards to `gimg_ops_apply_orientation`, which implements all eight of CIPA DC-008 Table 6; these are names, not a second implementation.

## Bit-depth conversion (8, 12, 16 bits per channel)

- **Sample-level** (see `ghoti.io/image/bitdepth.h`): `gimg_bitdepth_8_to_12`, `gimg_bitdepth_8_to_16`, `gimg_bitdepth_12_to_8`, `gimg_bitdepth_12_to_16`, `gimg_bitdepth_16_to_8`, `gimg_bitdepth_16_to_12` — bitshift/scale and clamp; 12-bit range 0..4095, 16-bit 0..65535. Codecs (e.g. JPEG) use these when raster depth differs from codec precision.
- **Raster-level:** `gimg_ops_convert_bit_depth` — convert a raster to another bit depth (8, 12, or 16) with the same channel model (GRAY or RGBA); uses the library bit-depth functions. `gimg_ops_convert_pixel_format` — same-format copy, or **naive** CMYK→RGBA (Pillow/libjpeg parity). Colorimetric CMYK→RGB is `gimg_ops_transform_color`. See `ghoti.io/image/ops.h`.

## Palettes and colour reduction

- **How many colours:** `gimg_ops_count_colors` — distinct colours in a raster, giving up at a limit the caller sets, because a photograph has hundreds of thousands and the question is usually only "too many?". Every fully transparent pixel counts as one colour. See `ghoti.io/image/ops.h`.
- **Exact palette:** `gimg_ops_palette_from_raster` — the one table that reproduces an image of 256 colours or fewer; `GIMG_ERR_UNSUPPORTED` when there are more, which is the signal to quantize.
- **Choose a palette:** `gimg_ops_palette_build` — median cut over one raster or several. Several, because the frames of an animation must share a table or the animation shimmers.
- **Apply a palette:** `gimg_ops_palette_apply` — map a raster onto a table, optionally with Floyd-Steinberg dithering. Also takes a table the caller already has.
- **Both at once:** `gimg_ops_quantize` — reduce one raster to at most **GIMG_Quantize_Options**`.max_colors`. The result is a raster in the source's own pixel format, so the GIF, PNG and BMP writers accept it through the palette path they already had. An image already within budget comes back untouched.
- Types: **GIMG_Palette**, **GIMG_Quantize_Options**, **GIMG_Quantize_Method**, **GIMG_Dither**. Background and the measurements behind the choices: [Palettes and colour reduction](modules/palette.md).

## Copy and convenience helpers

- **Document copy:** `gimg_doc_copy` / `gimg_doc_copy_with_allocator` — duplicate document structure (item count, per-item frame delay/dispose/blend) and attached rasters (each copied via `gimg_raster_copy`); doc-level meta_common and meta_raw are deep-copied if present, and so is each item's own metadata. The copy is synthetic (no `loaded_by_codec`). Use to save a variant or duplicate a doc.
- **Doc from raster:** `gimg_doc_from_raster` / `gimg_doc_from_raster_with_allocator` — create a one-item document with a copy of the given raster attached to item 0. Use with `gimg_doc_save` to "save this one raster".
- **Ensure decoded:** `gimg_item_ensure_decoded` — if the item already has an attached raster, no-op; otherwise decode via the document's codec and attach the raster to the item (document owns it). Simplifies load → modify → save: load, ensure_decoded on needed items, modify rasters, save.
- **Item copy:** `gimg_item_copy` — copy one item into another (frame delay, dispose, blend, attached raster, and the item's own metadata, which a first item as the destination does not take: its metadata is its document's). Source and destination may be in the same or different documents. Use to duplicate a frame or copy an item into another doc.

- **Held to limits:** a `limits` field on **GIMG_Resize_Options**, **GIMG_Color_Transform_Options** and **GIMG_Quantize_Options** (the last also bounds `gimg_ops_palette_build`), and for the other operations that allocate a variant that takes `const GIMG_Limits *` last: `gimg_ops_apply_orientation_with_limits`, `gimg_ops_flip_horizontal_with_limits`, `gimg_ops_flip_vertical_with_limits`, `gimg_ops_rotate_90_cw_with_limits`, `gimg_ops_rotate_90_ccw_with_limits`, `gimg_ops_rotate_180_with_limits`, `gimg_ops_crop_with_limits`, `gimg_ops_convert_pixel_format_with_limits`, `gimg_ops_convert_bit_depth_with_limits`, `gimg_ops_count_colors_with_limits`, `gimg_ops_palette_from_raster_with_limits`, `gimg_ops_palette_apply_with_limits`. The constructors and copies take them first: `gimg_raster_create_with_limits`, `gimg_raster_copy_with_limits`, `gimg_doc_copy_with_limits`, `gimg_doc_from_raster_with_limits` (each also as `..._with_allocator_and_limits`) and `gimg_item_copy_with_limits`. A refusal is `GIMG_ERR_LIMIT`; with no limits the call is not capped. See `ghoti.io/image/ops.h` and `api-options.md`.

Ownership: caller owns rasters and documents returned from `gimg_raster_copy`, `gimg_doc_copy`, and `gimg_doc_from_raster`. `gimg_item_ensure_decoded` attaches the decoded raster to the item, so the document owns it.

## Metadata and stream

- **Metadata:** `gimg_meta_common_*`, `gimg_meta_common_copy`, `gimg_meta_common_copy_with_allocator`, `gimg_meta_raw_*`, `gimg_meta_raw_remove`, `gimg_meta_raw_copy`, `gimg_meta_raw_copy_with_allocator`; **GIMG_Meta_Policy**, **GIMG_Orientation** — see `ghoti.io/image/meta.h`.
- **Stream and limits:** `gimg_stream_*`, `gimg_limits_default` (or `GIMG_LIMITS_INIT`); **GIMG_Limits** — see `ghoti.io/image/stream.h`.
- **Initialising options:** every options and limits struct is made by its `GIMG_..._INIT` macro or `gimg_..._default()` (`gimg_load_options_default`, `gimg_decode_options_default`, `gimg_save_options_default`, `gimg_save_report_default`, `gimg_quantize_options_default` and the three above); a struct made any other way is refused with `GIMG_ERR_INVALID`. See [API options, "Initialising options and limits"](api-options.md).
