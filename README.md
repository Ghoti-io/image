# Ghoti.io Image

Open, change and save pictures from C: PNG, JPEG, GIF, WebP, TIFF, BMP and ICO.
Image works out the format from the bytes, gives you the pixels, and handles
animations, multi-page files, metadata and color profiles the same way for every
format.

It is written in C17, works from C++, and is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite). All of the formats are
implemented here, so there is no libpng or libjpeg to install.

**Contents:** [A first look](#a-first-look) · [Get it](#get-it) · [What's in the box](#whats-in-the-box) · [More examples](#more-examples) · [Good to know](#good-to-know) · [Learn more](#learn-more) · [Platforms](#platforms-and-status) · [Working on Image](#working-on-image)

## A first look

This program, `thumb.c`, reads `photo.jpg` and saves a smaller copy as
`thumb.png`. Image itself never opens a file, so the reading and writing is done
with [CUtil](https://github.com/Ghoti-io/cutil), which is installed along with
it.

```c
#include <ghoti.io/cutil/file.h>
#include <ghoti.io/image/image.h>
#include <stdio.h>

int main(void) {
  void * bytes = NULL;
  size_t size = 0;
  GCU_File_Result file =
      gcu_file_read("photo.jpg", 100 * 1024 * 1024, NULL, &bytes, &size);
  if (file != GCU_FILE_OK) {
    fprintf(stderr, "photo.jpg: %s\n", gcu_file_result_string(file));
    return 1;
  }

  GIMG_Stream * in = NULL;
  GIMG_Stream * out = NULL;
  GIMG_Doc * photo = NULL;
  GIMG_Doc * thumb = NULL;
  GIMG_Raster * pixels = NULL;
  GIMG_Raster * small = NULL;

  // Each step runs only if everything before it worked.
  GIMG_Result r = gimg_stream_create_memory(bytes, size, &in);
  if (r == GIMG_OK) {
    r = gimg_doc_load(in, NULL, NULL, &photo);
  }
  if (r == GIMG_OK) {
    r = gimg_item_decode(gimg_doc_item(photo, 0), NULL, &pixels);
  }
  if (r == GIMG_OK) {
    uint32_t width = gimg_raster_width(pixels);
    uint32_t height = gimg_raster_height(pixels);
    printf("%u x %u\n", width, height);
    r = gimg_ops_resize(
        pixels, (width + 3) / 4, (height + 3) / 4, NULL, &small);
  }
  if (r == GIMG_OK) {
    r = gimg_doc_from_raster(small, &thumb);
  }
  if (r == GIMG_OK) {
    r = gimg_stream_create_memory_output(&out);
  }
  if (r == GIMG_OK) {
    r = gimg_doc_save(thumb, out, "png", NULL, NULL);
  }

  // The finished file is in memory. Write it to disk.
  const void * png = NULL;
  size_t png_size = 0;
  if (r == GIMG_OK) {
    r = gimg_stream_output_buffer(out, &png, &png_size);
  }
  if (r != GIMG_OK) {
    fprintf(stderr, "%s\n", gimg_result_string(r));
  }
  else {
    file = gcu_file_write_atomic("thumb.png", png, png_size,
        GCU_FILE_SYNC_FULL, GCU_FILE_PERMS_DEFAULT, NULL);
    if (file != GCU_FILE_OK) {
      fprintf(stderr, "thumb.png: %s\n", gcu_file_result_string(file));
    }
  }

  gimg_doc_destroy(thumb);
  gimg_raster_destroy(small);
  gimg_raster_destroy(pixels);
  gimg_doc_destroy(photo);
  gimg_stream_destroy(out);
  gimg_stream_destroy(in);
  gcu_file_free(NULL, bytes);
  return r == GIMG_OK && file == GCU_FILE_OK ? 0 : 1;
}
```

It prints the size of the photo, such as `640 x 480`.

## Get it

Image comes with the Ghoti.io suite. Follow the
[suite's instructions](https://github.com/Ghoti-io/suite) to build and install
the libraries, then compile your program with:

```bash
cc -o thumb thumb.c $(pkg-config --cflags --libs ghoti.io-image-0)
```

The suite's "Use a library in your program" section covers the setup this
command needs.

## What's in the box

Four words cover most of the library. A **document** is a loaded file. It holds
one or more **items**: the frames of an animation, the pages of a TIFF, or just
the one picture. Decoding an item gives you a **raster**, which is the pixels.
A **stream** is where a file is read from or written to.

### Formats

All of these can be read and written.

| Format | Name to save as | Notes |
| --- | --- | --- |
| [PNG](documentation/formats/png.md) | `"png"` | Includes APNG animation |
| [JPEG](documentation/formats/jpeg.md) | `"jpeg"` | Baseline, progressive, lossless and 12-bit |
| [GIF](documentation/formats/gif.md) | `"gif"` | Animation. Saving needs 256 colors or fewer. |
| [WebP](documentation/formats/webp.md) | `"webp"` | Lossless and lossy, with animation. Saves lossless unless you ask. |
| [TIFF](documentation/formats/tiff.md) | `"tiff"` | Several pages. Reads many more variants than it writes. |
| [BMP](documentation/formats/bmp.md) | `"bmp"` | Every Windows and OS/2 version |
| [ICO and CUR](documentation/formats/ico.md) | `"ico"` | Icons and cursors, with several sizes in one file |

### Tasks

| I want to... | Header | Start with |
| --- | --- | --- |
| Load and save files | [`codec.h`](include/ghoti.io/image/codec.h) | `gimg_doc_load()`, `gimg_doc_save()` |
| Find out what format some bytes are | [`codec.h`](include/ghoti.io/image/codec.h) | `gimg_probe()` |
| Read from memory, a socket or anywhere else | [`stream.h`](include/ghoti.io/image/stream.h) | `gimg_stream_create_memory()`, `gimg_stream_create_callbacks()` |
| Walk frames or pages, or build an animation | [`doc.h`](include/ghoti.io/image/doc.h) | `gimg_doc_item_count()`, `gimg_item_frame_delay()` |
| Read or write the pixels | [`raster.h`](include/ghoti.io/image/raster.h) | `gimg_raster_pixels()`, `gimg_raster_stride_bytes()` |
| Resize, crop, rotate, flip or layer pictures | [`ops.h`](include/ghoti.io/image/ops.h) | `gimg_ops_resize()`, `gimg_ops_crop()`, `gimg_ops_composite()` |
| Change the pixel format or bit depth | [`ops.h`](include/ghoti.io/image/ops.h) | `gimg_ops_convert_pixel_format()`, `gimg_ops_convert_bit_depth()` |
| Reduce a picture to a few colors | [`ops.h`](include/ghoti.io/image/ops.h) | `gimg_ops_quantize()` |
| Convert to sRGB or another color space | [`ops.h`](include/ghoti.io/image/ops.h) | `gimg_ops_transform_color()` |
| Read or set the DPI, description and other metadata | [`meta.h`](include/ghoti.io/image/meta.h) | `gimg_doc_meta_common()`, `gimg_doc_meta_raw()` |

[`image.h`](include/ghoti.io/image/image.h) includes them all.

## More examples

### Make a picture from your own pixels

This one paints a gradient and saves it as `gradient.png`.

```c
#include <ghoti.io/image/image.h>
#include <stdio.h>

int main(void) {
  GIMG_Raster * raster = NULL;
  GIMG_Doc * doc = NULL;
  GIMG_Stream * out = NULL;

  // No buffer and a stride of 0: the raster makes its own.
  GIMG_Result r = gimg_raster_create(256, 64, &GIMG_PIXEL_RGBA8,
      GIMG_RASTER_OWNED, NULL, 0, &raster);
  if (r == GIMG_OK) {
    unsigned char * pixels = gimg_raster_pixels(raster);
    size_t stride = gimg_raster_stride_bytes(raster);
    for (size_t y = 0; y < 64; y++) {
      for (size_t x = 0; x < 256; x++) {
        unsigned char * p = pixels + y * stride + x * 4;
        p[0] = (unsigned char)x;        // Red
        p[1] = 80;                      // Green
        p[2] = (unsigned char)(255 - x);  // Blue
        p[3] = 255;                     // Alpha: opaque
      }
    }
    r = gimg_doc_from_raster(raster, &doc);
  }
  if (r == GIMG_OK) {
    r = gimg_stream_create_memory_output(&out);
  }
  if (r == GIMG_OK) {
    r = gimg_doc_save(doc, out, "png", NULL, NULL);
  }

  const void * bytes = NULL;
  size_t size = 0;
  if (r == GIMG_OK) {
    r = gimg_stream_output_buffer(out, &bytes, &size);
  }
  if (r == GIMG_OK) {
    FILE * file = fopen("gradient.png", "wb");
    if (!file || fwrite(bytes, 1, size, file) != size) {
      r = GIMG_ERR_IO;
    }
    if (file && fclose(file) != 0) {
      r = GIMG_ERR_IO;
    }
  }
  if (r != GIMG_OK) {
    fprintf(stderr, "%s\n", gimg_result_string(r));
  }

  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  gimg_raster_destroy(raster);
  return r == GIMG_OK ? 0 : 1;
}
```

### Choose the quality of a JPEG

Every options struct has to be set up by its own `..._default()` macro before
you change a field:

```c
GIMG_Save_Options options;
gimg_save_options_default(&options);
options.jpeg_quality = 92;
options.metadata_policy = GIMG_META_STRIP_GPS;  // Leave out where it was taken.
r = gimg_doc_save(doc, out, "jpeg", &options, NULL);
```

[`examples/apng_white_block.c`](examples/apng_white_block.c) builds an animation
frame by frame.

## Good to know

- **Loading does not decode.** `gimg_doc_load()` reads the headers and metadata.
  The pixels come from `gimg_item_decode()`, one item at a time.
- **Large photos need a higher limit.** By default a picture may have about 33
  million pixels (8192 x 4096) and a call may use 2 GiB of memory. Past either
  you get `GIMG_ERR_LIMIT`. Raise them with a `GIMG_Limits` in the load options.
- **Check the pixel format before you read pixels.** Color pictures usually
  decode to 8-bit RGBA and gray ones to a single channel, but 16-bit, CMYK and
  floating-point files keep what they had. `gimg_raster_format()` tells you.
- **Rows may have padding.** Step from row to row with
  `gimg_raster_stride_bytes()`, not the width.
- **Photos come out the right way up.** Decoding applies the rotation that a
  camera stores in the file.
- **Colors are never converted behind your back.** A color profile is kept and
  written back out. Call `gimg_ops_transform_color()` when you want sRGB.
- **A save keeps only what the format can hold.** JPEG has no transparency, so
  the alpha channel is dropped, and a BMP gets only the first frame. A
  `GIMG_Save_Report` tells you about lost metadata, frames and transparency;
  a picture whose pixels are all opaque loses none and gets no warning.
- **Know who owns a raster.** `gimg_item_decode()` and the operations that return
  a new raster give it to you to destroy. `gimg_item_set_raster()` hands yours to
  the document, and `gimg_doc_from_raster()` copies it. A memory stream uses your
  bytes in place, so keep them until the stream is gone.
- **Separate threads can work on separate documents.** Threads can also share one
  loaded document if they only read it.
  [`image.h`](include/ghoti.io/image/image.h) has the details.

## Learn more

- [API options and types](documentation/api-options.md): every load, decode and
  save option, limits, and how damaged files are handled
- [Resizing, cropping and other geometry](documentation/modules/geometry.md)
- [Palettes and color reduction](documentation/modules/palette.md)
- [Formats](documentation/formats/formats.md): what each format covers and where
  it differs from other libraries
- [The example programs](documentation/examples.md)

For the full reference, run `make docs` and open `docs/html/index.html`.

## Platforms and status

Image has not had its first release, so its API can still change. All seven
formats can be loaded and saved. Each format's page lists what it leaves out.

| Platform | State |
| --- | --- |
| Linux | The main platform, tested with every change |
| Windows | Built with MinGW and tested under Wine, not on Windows itself |
| macOS | Has build support, but no confirmed test results |

## Working on Image

Image needs [CUtil](https://github.com/Ghoti-io/cutil) (memory and safe size
arithmetic), [Compress](https://github.com/Ghoti-io/compress) (the compression
inside PNG, GIF and TIFF), [Color](https://github.com/Ghoti-io/color) (color
spaces and profiles) and [Math](https://github.com/Ghoti-io/math) (functions
that give the same bits on every machine). The suite installs them for you. The
tests also need [GoogleTest](https://github.com/google/googletest), Python 3 and
a container engine (Podman or Docker), because they compare results with other
image programs that run in containers. Run `make oracle-build` and
`make oracle-tools` once first.

From the directory that holds `suite/` and `libs/`, after a local install:

```bash
export PKG_CONFIG_PATH="$PWD/.local/share/pkgconfig"
make -C libs/image test PREFIX="$PWD/.local"
```

| Command | What it does |
| --- | --- |
| `make test` | Runs the tests, then checks the files they wrote with other programs |
| `make test-asan` | Runs them with memory and undefined-behavior checks |
| `make test-tsan` | Runs the threading tests with a data-race checker |
| `make examples` | Builds the example programs |
| `make fuzz` | Builds and runs the fuzzers |
| `make help` | Lists everything else |

[Development](documentation/development.md) covers the rest, and
[SECURITY.md](SECURITY.md) says how to report a vulnerability.

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
