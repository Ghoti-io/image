@page image_examples Examples
<a id="md_documentation_2examples"></a>
<a id="md_libs_2image_2documentation_2examples"></a>


Example programs are built with the **examples** Makefile target and appear under the build directory (e.g. `build/linux/release/apps/examples/`).

`make test`, `make test-run` and `make test-quiet` also run each example in `tests/out/examples/` and check what it printed and wrote: `example` must print the library's version, and the APNG `apng_white_block` writes is read back by `tests/data/verify_examples.py` (with zlib alone, its own reading of the PNG and APNG specifications) and every composited frame compared with the animation described below.

## Programmatic APNG creation (synthetic document)

The **apng_white_block** example shows how to generate an animated PNG from in-memory rasters without loading an existing file:

1. **Create a document** with `gimg_doc_create()` and set the number of frames with `gimg_doc_set_item_count()`.
2. **For each frame:** create a raster (`gimg_raster_create()`), fill pixels, then attach it to the corresponding item with `gimg_item_set_raster()`. Set frame delay and dispose/blend for APNG with `gimg_item_set_frame_delay()`, `gimg_item_set_dispose_op()`, and `gimg_item_set_blend_op()`. Each returns a `GIMG_Result`, which the example checks: a raster the item did not take is still the caller's to destroy.
3. **Save** with `gimg_doc_save(doc, stream, "png", ...)`. The PNG codec obtains pixel data from each item’s attached raster (synthetic document path) and writes acTL, fcTL, IDAT, and fdAT chunks.

This pattern applies to any format that supports write: documents can be created programmatically and saved once rasters are attached to items.
