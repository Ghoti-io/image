@page image_modules Modules
<a id="md_documentation_2modules_2modules"></a>
<a id="md_libs_2image_2documentation_2modules_2modules"></a>


This section will contain detailed documentation for each module in the Ghoti.io Image library.

## Modules

- **Core** — Core types, invariants, error model (`image.h`, `core.h`).
- **Allocator** — Configurable allocator (`allocator.h`): `GIMG_Allocator` with malloc/free/realloc/calloc; used by raster, doc, stream, meta, codec, and ops. Pass NULL to use the default stdlib-backed allocator. The type is cutil's `GCU_Allocator`, so the same allocator serves every library in the suite.
- **Stream** — Stream abstraction for I/O (`stream.h`).
- **Container** — Documents and items (`doc.h`).
- **Raster** — Raster image type and pixel formats (`raster.h`).
- **Color** — Color info and conversion stubs (`color.h`).
- **Meta** — Metadata common and raw (`meta.h`).
- **Ops** — Transformations and image operations (`ops.h`): orientation, pixel format and bit depth conversion, alpha premultiplication, colour reduction, and geometry. Cropping, resizing and compositing - and what the resize filters mean, which of them to ask for, and why the default does not change with the scale - are [Geometry: cropping, resizing and compositing](geometry.md). Getting an image down to a colour table small enough for GIF, palette PNG or palette BMP is [Palettes and colour reduction](palette.md), which also explains why it is an operation rather than something a codec does for you.
- **Codec** — Codec registry and probing (`codec.h`).

## API options and types

Load, save, and decode options (e.g. **GIMG_Load_Options**, **GIMG_Save_Options**, **GIMG_Meta_Policy**, **GIMG_Limits**) are described in [API Options and Types](../api-options.md). Format-specific behavior (e.g. PNG metadata policies) is on the format's own page - [PNG and APNG](../formats/png.md), [JPEG](../formats/jpeg.md), [BMP](../formats/bmp.md) - indexed by [Format and specification references](../formats/formats.md).

## Quick Links

- @subpage module_geometry "Geometry: cropping, resizing and compositing"
- @subpage module_palette "Palettes and colour reduction"
- [Function Index](../functions-index.md) - Browse all library functions
- [Main Documentation](@ref index) - Return to main page
