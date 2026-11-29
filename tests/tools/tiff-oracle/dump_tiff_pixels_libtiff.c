/*
 * Reference pixel dumper: decode a TIFF with libtiff (stock, unmodified) and
 * write what it read, so that this library's TIFF codec can be checked
 * against the reference implementation of the format rather than against
 * itself.
 *
 * What libtiff is an oracle for, and what it is not:
 *
 *   It is authoritative for the whole of TIFF 6.0 as it is actually written
 *   and read in the world: the IFD structure, every field type, strips and
 *   tiles, every compression method, every photometric interpretation. It is
 *   the implementation the format's other implementations were written
 *   against.
 *
 *   It is NOT a second reading of the *specification*, and the difference
 *   matters here. TIFFReadRGBAImage applies libtiff's own policies where the
 *   document is silent or where files in the wild disagree with it - the
 *   ColorMap case this library's format page records is exactly that. A
 *   disagreement is therefore a question to triage and not automatically a
 *   defect on either side.
 *
 * TIFFReadRGBAImage returns the raster **bottom-up**: its first pixel is the
 * lower-left one, which is an interface decision inherited from OpenGL and not
 * anything the file said. TIFFReadRGBAImageOriented with ORIENTATION_TOPLEFT
 * is used instead, so that a caller comparing rows is comparing pictures. The
 * trap is worth naming because the wrong one of those two produces a
 * vertically mirrored image that reads exactly like a row-order defect in the
 * codec under test.
 *
 * The samples come back as ABGR packed into a uint32 in host order, which is
 * why they are taken apart with TIFFGetR/G/B/A rather than memcpy'd: the
 * packing is little-endian-looking on a little-endian machine and is not a
 * byte layout the format defines.
 *
 * **The raster is asked for in the file's own orientation**, which is what
 * makes this a comparison of decoders rather than of policies.
 *
 * libtiff applies the Orientation tag: ask it for ORIENTATION_TOPLEFT and a
 * file saying 6 comes back rotated. This library does not - it carries the
 * orientation as metadata and leaves applying it to the caller, exactly as it
 * does with a JPEG's or a PNG's Exif orientation. Neither is wrong. Passing
 * the file's own tag as the orientation wanted makes libtiff's transform the
 * identity, so both readers hand back the stored order and the comparison is
 * about pixels. That the orientation survives a round trip is asserted
 * separately, in test_tiff_decode.cpp.
 *
 * Overriding the tag with TIFFSetField was tried first and is not the same
 * thing: it changed which transform libtiff applied rather than removing
 * one, and the disagreement moved instead of going away.
 *
 * Build with: make oracle-build oracle-tools
 *   cc -o dump_tiff_pixels_libtiff dump_tiff_pixels_libtiff.c -ltiff
 *
 * Usage: dump_tiff_pixels_libtiff [--page N] [--info] [-o out] <file.tif>
 *        dump_tiff_pixels_libtiff --batch <outdir>   (paths on stdin)
 * Output: "TIFO" + u32 width LE + u32 height LE + RGBA8, on stdout unless -o.
 *
 * --batch exists because a container start costs more than a decode. One run
 * reads a path per line, writes each raster to <outdir>/<path with slashes
 * turned to underscores>.raw, and prints one tab-separated line per file
 * saying what libtiff made of it. Sixty-one files went from sixty-one
 * container starts to one.
 *
 *        dump_tiff_pixels_libtiff --tree <base-dir> <out-dir>   (paths on stdin)
 *
 * --tree is --batch over every directory rather than the first: each page of
 * the main chain, and each directory the page's SubIFDs tag (330) names,
 * reached with TIFFSetSubDirectory the way a pyramid-aware reader reaches it.
 * Page P is written to <name>.p<P>.raw and its K'th SubIFD to
 * <name>.p<P>.l<K>.raw, and the line says how many pages there were, how
 * many levels each had, and each directory's NewSubfileType, so the
 * structure is libtiff's reading and not the library's.
 *
 *        dump_tiff_pixels_libtiff --tags <base-dir>   (paths on stdin)
 *
 * --tags reads no pixels. For each page of the main chain it prints the
 * metadata tags libtiff hands back, one line per page:
 *   name \t page=P \t <tag>=<value> ...
 * the ASCII tags (269, 270, 271, 272, 285, 305, 306, 315, 316, 33432) as hex
 * of the bytes TIFFGetField returns up to the first NUL, InkNames (333) as
 * hex of one NUL-terminated name per ink, XMP (700) as hex, InkSet (332) and
 * NumberOfInks (334) as numbers, and the resolution (296, 282, 283) as libtiff
 * reports it; a tag libtiff does not have for the page is left out. Then
 *   name \t status=ok \t pages=N   or   name \t status=refused \t at=...
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tiffio.h>

static void put_u32_le(FILE * out, uint32_t v) {
  unsigned char b[4] = {(unsigned char)(v & 0xFFu),
      (unsigned char)((v >> 8) & 0xFFu), (unsigned char)((v >> 16) & 0xFFu),
      (unsigned char)((v >> 24) & 0xFFu)};
  fwrite(b, 1, 4, out);
}

/** libtiff talks to stderr by default; route its chatter somewhere the
 * caller's stream parser will not read it as an answer. */
static void quiet(const char * module, const char * fmt, va_list ap) {
  (void)module;
  (void)fmt;
  (void)ap;
}

/** Everything one file's line in --batch mode reports. */
static int describe(TIFF * tif, uint32_t w, uint32_t h, char * out,
    size_t out_size) {
  uint16_t bps = 0, spp = 0, photo = 0xFFFFu, comp = 0, planar = 0;
  uint32_t tw = 0, tl = 0;
  uint16_t orient = ORIENTATION_TOPLEFT;
  TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &orient);
  uint16_t extra_count = 0, * extra = NULL;
  unsigned first_extra = 0u;
  if (TIFFGetField(tif, TIFFTAG_EXTRASAMPLES, &extra_count, &extra) &&
      extra_count > 0u && extra) {
    first_extra = extra[0] + 1u; // 0 means "no ExtraSamples field at all".
  }
  TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
  TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
  TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photo);
  TIFFGetFieldDefaulted(tif, TIFFTAG_COMPRESSION, &comp);
  TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &planar);
  TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
  TIFFGetField(tif, TIFFTAG_TILELENGTH, &tl);
  return snprintf(out, out_size,
      "width=%u\theight=%u\tbps=%u\tspp=%u\tphotometric=%u\t"
      "compression=%u\tplanar=%u\ttiled=%d\textra=%u\torientation=%u",
      w, h, bps, spp, photo, comp, planar, TIFFIsTiled(tif) ? 1 : 0,
      first_extra, (unsigned)orient);
}

/** Turn a corpus-relative path into one flat file name. */
static void flatten(const char * name, char * out, size_t out_size) {
  size_t i = 0;
  for (; name[i] && i + 1u < out_size; i++) {
    out[i] = (name[i] == '/' || name[i] == '\\') ? '_' : name[i];
  }
  out[i] = '\0';
}

/**
 * Read paths from stdin, one per line, relative to `base`.
 *
 * A file libtiff cannot open or cannot decode prints `status=refused` and is
 * not an error: the caller is comparing two readers and "it would not read
 * this" is an answer. Only a broken invocation returns non-zero, so a caller
 * can still tell "the oracle did not run" from "the oracle said no".
 */
static int batch(const char * base, const char * out_dir) {
  char line[4096];
  while (fgets(line, (int)sizeof(line), stdin)) {
    size_t n = strlen(line);
    while (n > 0u && (line[n - 1u] == '\n' || line[n - 1u] == '\r')) {
      line[--n] = '\0';
    }
    if (n == 0u) {
      continue;
    }
    char full[8192];
    snprintf(full, sizeof(full), "%s/%s", base, line);
    TIFF * tif = TIFFOpen(full, "r");
    if (!tif) {
      printf("%s\tstatus=refused\n", line);
      continue;
    }
    uint32_t w = 0, h = 0;
    TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
    TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
    char info[512];
    describe(tif, w, h, info, sizeof(info));
    if (w == 0u || h == 0u || (uint64_t)w * h > (uint64_t)1 << 28) {
      printf("%s\tstatus=refused\t%s\n", line, info);
      TIFFClose(tif);
      continue;
    }
    uint16_t as_stored = ORIENTATION_TOPLEFT;
    TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &as_stored);
    uint32_t * raster = (uint32_t *)_TIFFmalloc((tmsize_t)w * h * 4);
    if (!raster ||
        !TIFFReadRGBAImageOriented(tif, w, h, raster, as_stored, 0)) {
      printf("%s\tstatus=refused\t%s\n", line, info);
      if (raster) {
        _TIFFfree(raster);
      }
      TIFFClose(tif);
      continue;
    }
    char flat[4096];
    flatten(line, flat, sizeof(flat));
    char raw_path[8192];
    snprintf(raw_path, sizeof(raw_path), "%s/%s.raw", out_dir, flat);
    FILE * out = fopen(raw_path, "wb");
    if (!out) {
      fprintf(stderr, "cannot write %s\n", raw_path);
      _TIFFfree(raster);
      TIFFClose(tif);
      return 1;
    }
    fwrite("TIFO", 1, 4, out);
    put_u32_le(out, w);
    put_u32_le(out, h);
    for (uint32_t i = 0; i < w * h; i++) {
      const uint32_t p = raster[i];
      const unsigned char rgba[4] = {(unsigned char)TIFFGetR(p),
          (unsigned char)TIFFGetG(p), (unsigned char)TIFFGetB(p),
          (unsigned char)TIFFGetA(p)};
      fwrite(rgba, 1, 4, out);
    }
    fclose(out);
    _TIFFfree(raster);
    TIFFClose(tif);
    printf("%s\tstatus=ok\t%s\n", line, info);
  }
  return 0;
}

/** Decode the current directory and write it to @p raw_path. */
static int dump_current(TIFF * tif, const char * raw_path) {
  uint32_t w = 0, h = 0;
  TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
  TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
  if (w == 0u || h == 0u || (uint64_t)w * h > (uint64_t)1 << 28) {
    return 0;
  }
  uint16_t as_stored = ORIENTATION_TOPLEFT;
  TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &as_stored);
  uint32_t * raster = (uint32_t *)_TIFFmalloc((tmsize_t)w * h * 4);
  if (!raster || !TIFFReadRGBAImageOriented(tif, w, h, raster, as_stored, 0)) {
    if (raster) {
      _TIFFfree(raster);
    }
    return 0;
  }
  FILE * out = fopen(raw_path, "wb");
  if (!out) {
    _TIFFfree(raster);
    return 0;
  }
  fwrite("TIFO", 1, 4, out);
  put_u32_le(out, w);
  put_u32_le(out, h);
  for (uint32_t i = 0; i < w * h; i++) {
    const uint32_t p = raster[i];
    const unsigned char rgba[4] = {(unsigned char)TIFFGetR(p),
        (unsigned char)TIFFGetG(p), (unsigned char)TIFFGetB(p),
        (unsigned char)TIFFGetA(p)};
    fwrite(rgba, 1, 4, out);
  }
  fclose(out);
  _TIFFfree(raster);
  return 1;
}

/** Append @p text to @p buf without running past @p size. */
static void append(char * buf, size_t size, const char * text) {
  const size_t used = strlen(buf);
  if (used + 1u < size) {
    snprintf(buf + used, size - used, "%s", text);
  }
}

/**
 * Every page and every SubIFD of each file named on stdin. One line per file:
 *   name \t status=ok \t pages=N \t levels=a,b,... \t subfile=p0:l0/l1,p1:...
 * or status=refused \t at=<where libtiff stopped>.
 */
static int tree(const char * base, const char * out_dir) {
  char line[4096];
  while (fgets(line, (int)sizeof(line), stdin)) {
    size_t n = strlen(line);
    while (n > 0u && (line[n - 1u] == '\n' || line[n - 1u] == '\r')) {
      line[--n] = '\0';
    }
    if (n == 0u) {
      continue;
    }
    char full[8192];
    snprintf(full, sizeof(full), "%s/%s", base, line);
    char flat[4096];
    flatten(line, flat, sizeof(flat));
    TIFF * tif = TIFFOpen(full, "r");
    if (!tif) {
      printf("%s\tstatus=refused\tat=open\n", line);
      continue;
    }
    char levels[4096] = "";
    char subfile[4096] = "";
    int page = 0;
    int ok = 1;
    char where[64] = "";
    for (;;) {
      char raw_path[8192];
      snprintf(raw_path, sizeof(raw_path), "%s/%s.p%d.raw", out_dir, flat, page);
      uint32_t kind = 0;
      TIFFGetFieldDefaulted(tif, TIFFTAG_SUBFILETYPE, &kind);
      char piece[64];
      snprintf(piece, sizeof(piece), "%sp%d:%u", page ? "," : "", page,
          (unsigned)kind);
      append(subfile, sizeof(subfile), piece);
      if (!dump_current(tif, raw_path)) {
        snprintf(where, sizeof(where), "page%d", page);
        ok = 0;
        break;
      }
      // The SubIFDs entry, copied: the array belongs to the directory and is
      // gone once another one is read.
      uint16_t count = 0;
      uint64_t * offsets = NULL;
      uint64_t copy[256];
      if (TIFFGetField(tif, TIFFTAG_SUBIFD, &count, &offsets) && offsets) {
        if (count > 256u) {
          snprintf(where, sizeof(where), "page%d-subifds", page);
          ok = 0;
          break;
        }
        memcpy(copy, offsets, count * sizeof(uint64_t));
      }
      else {
        count = 0;
      }
      snprintf(piece, sizeof(piece), "%s%u", page ? "," : "", (unsigned)count);
      append(levels, sizeof(levels), piece);
      for (uint16_t k = 0; k < count && ok; k++) {
        if (!TIFFSetSubDirectory(tif, copy[k])) {
          snprintf(where, sizeof(where), "page%d-level%u", page, (unsigned)k);
          ok = 0;
          break;
        }
        kind = 0;
        TIFFGetFieldDefaulted(tif, TIFFTAG_SUBFILETYPE, &kind);
        snprintf(piece, sizeof(piece), "%s%u", k ? "/" : ":", (unsigned)kind);
        append(subfile, sizeof(subfile), piece);
        snprintf(raw_path, sizeof(raw_path), "%s/%s.p%d.l%u.raw", out_dir,
            flat, page, (unsigned)k);
        if (!dump_current(tif, raw_path)) {
          snprintf(where, sizeof(where), "page%d-level%u", page, (unsigned)k);
          ok = 0;
        }
      }
      if (!ok) {
        break;
      }
      // Back to the page, so that the next directory read is the one after
      // it in the main chain rather than the one after its last level.
      if (count > 0u && !TIFFSetDirectory(tif, (tdir_t)page)) {
        snprintf(where, sizeof(where), "page%d-return", page);
        ok = 0;
        break;
      }
      if (!TIFFReadDirectory(tif)) {
        break;
      }
      page++;
    }
    TIFFClose(tif);
    if (ok) {
      printf("%s\tstatus=ok\tpages=%d\tlevels=%s\tsubfile=%s\n", line,
          page + 1, levels, subfile);
    }
    else {
      printf("%s\tstatus=refused\tat=%s\n", line, where);
    }
  }
  return 0;
}

static void put_hex(const unsigned char * p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    printf("%02x", (unsigned)p[i]);
  }
}

/** One page's metadata tags, as libtiff hands them back (see --tags). */
static void page_tags(TIFF * tif) {
  static const uint32_t ascii[] = {TIFFTAG_DOCUMENTNAME,
      TIFFTAG_IMAGEDESCRIPTION, TIFFTAG_MAKE, TIFFTAG_MODEL, TIFFTAG_PAGENAME,
      TIFFTAG_SOFTWARE, TIFFTAG_DATETIME, TIFFTAG_ARTIST,
      TIFFTAG_HOSTCOMPUTER, TIFFTAG_COPYRIGHT};
  for (size_t i = 0; i < sizeof(ascii) / sizeof(ascii[0]); i++) {
    char * text = NULL;
    if (TIFFGetField(tif, ascii[i], &text) && text) {
      printf("\t%u=", (unsigned)ascii[i]);
      put_hex((const unsigned char *)text, strlen(text));
    }
  }
  uint16_t ink_set = 0;
  if (TIFFGetField(tif, TIFFTAG_INKSET, &ink_set)) {
    printf("\t332=%u", (unsigned)ink_set);
  }
  char * names = NULL;
  if (TIFFGetField(tif, TIFFTAG_INKNAMES, &names) && names) {
    // One name per ink: SamplesPerPixel less the extra samples, which is
    // the count libtiff itself checks the list against.
    uint16_t spp = 1, extra = 0;
    uint16_t * kinds = NULL;
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetFieldDefaulted(tif, TIFFTAG_EXTRASAMPLES, &extra, &kinds);
    const char * p = names;
    printf("\t333=");
    for (int k = 0; k < (int)spp - (int)extra; k++) {
      const size_t n = strlen(p) + 1u;
      put_hex((const unsigned char *)p, n);
      p += n;
    }
  }
  uint16_t inks = 0;
  if (TIFFGetField(tif, TIFFTAG_NUMBEROFINKS, &inks)) {
    printf("\t334=%u", (unsigned)inks);
  }
  uint32_t xmp_size = 0;
  void * xmp = NULL;
  if (TIFFGetField(tif, TIFFTAG_XMLPACKET, &xmp_size, &xmp) && xmp) {
    printf("\t700=");
    put_hex((const unsigned char *)xmp, xmp_size);
  }
  uint16_t unit = 0;
  if (TIFFGetField(tif, TIFFTAG_RESOLUTIONUNIT, &unit)) {
    printf("\t296=%u", (unsigned)unit);
  }
  float res = 0.0f;
  if (TIFFGetField(tif, TIFFTAG_XRESOLUTION, &res)) {
    printf("\t282=%.4f", (double)res);
  }
  if (TIFFGetField(tif, TIFFTAG_YRESOLUTION, &res)) {
    printf("\t283=%.4f", (double)res);
  }
}

static int tags(const char * base) {
  char line[4096];
  while (fgets(line, (int)sizeof(line), stdin)) {
    size_t n = strlen(line);
    while (n > 0u && (line[n - 1u] == '\n' || line[n - 1u] == '\r')) {
      line[--n] = '\0';
    }
    if (n == 0u) {
      continue;
    }
    char full[8192];
    snprintf(full, sizeof(full), "%s/%s", base, line);
    TIFF * tif = TIFFOpen(full, "r");
    if (!tif) {
      printf("%s\tstatus=refused\tat=open\n", line);
      continue;
    }
    int page = 0;
    for (;;) {
      printf("%s\tpage=%d", line, page);
      page_tags(tif);
      printf("\n");
      if (!TIFFReadDirectory(tif)) {
        break;
      }
      page++;
    }
    TIFFClose(tif);
    printf("%s\tstatus=ok\tpages=%d\n", line, page + 1);
  }
  return 0;
}

int main(int argc, char ** argv) {
  const char * path = NULL;
  const char * out_path = NULL;
  int want_page = 0;
  int info_only = 0;
  int verbose = 0;

  if (argc >= 4 && !strcmp(argv[1], "--batch")) {
    TIFFSetWarningHandler(quiet);
    TIFFSetErrorHandler(quiet);
    return batch(argv[2], argv[3]);
  }
  if (argc >= 3 && !strcmp(argv[1], "--tags")) {
    TIFFSetWarningHandler(quiet);
    TIFFSetErrorHandler(quiet);
    return tags(argv[2]);
  }
  if (argc >= 4 && !strcmp(argv[1], "--tree")) {
    TIFFSetWarningHandler(quiet);
    TIFFSetErrorHandler(quiet);
    return tree(argv[2], argv[3]);
  }
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--page") && i + 1 < argc) {
      want_page = atoi(argv[++i]);
    }
    else if (!strcmp(argv[i], "-o") && i + 1 < argc) {
      out_path = argv[++i];
    }
    else if (!strcmp(argv[i], "--info")) {
      info_only = 1;
    }
    else if (!strcmp(argv[i], "--verbose")) {
      verbose = 1;
    }
    else {
      path = argv[i];
    }
  }
  if (!path) {
    fprintf(stderr,
        "usage: %s [--page N] [--info] [--verbose] [-o out] <file.tif>\n"
        "       %s --batch <base-dir> <out-dir>   (paths on stdin)\n"
        "       %s --tree <base-dir> <out-dir>    (paths on stdin)\n"
        "       %s --tags <base-dir>              (paths on stdin)\n",
        argv[0], argv[0], argv[0], argv[0]);
    return 2;
  }
  if (!verbose) {
    TIFFSetWarningHandler(quiet);
    TIFFSetErrorHandler(quiet);
  }

  TIFF * tif = TIFFOpen(path, "r");
  if (!tif) {
    fprintf(stderr, "%s: libtiff would not open it\n", path);
    return 1;
  }
  for (int i = 0; i < want_page; i++) {
    if (!TIFFReadDirectory(tif)) {
      fprintf(stderr, "%s: no page %d\n", path, want_page);
      TIFFClose(tif);
      return 1;
    }
  }

  uint32_t w = 0, h = 0;
  TIFFGetField(tif, TIFFTAG_IMAGEWIDTH, &w);
  TIFFGetField(tif, TIFFTAG_IMAGELENGTH, &h);
  if (info_only) {
    uint16_t bps = 0, spp = 0, photo = 0, comp = 0, planar = 0;
    uint32_t tw = 0, tl = 0, rps = 0;
    TIFFGetFieldDefaulted(tif, TIFFTAG_BITSPERSAMPLE, &bps);
    TIFFGetFieldDefaulted(tif, TIFFTAG_SAMPLESPERPIXEL, &spp);
    TIFFGetField(tif, TIFFTAG_PHOTOMETRIC, &photo);
    TIFFGetFieldDefaulted(tif, TIFFTAG_COMPRESSION, &comp);
    TIFFGetFieldDefaulted(tif, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetField(tif, TIFFTAG_TILEWIDTH, &tw);
    TIFFGetField(tif, TIFFTAG_TILELENGTH, &tl);
    TIFFGetFieldDefaulted(tif, TIFFTAG_ROWSPERSTRIP, &rps);
    printf("width=%u height=%u bps=%u spp=%u photometric=%u compression=%u "
           "planar=%u tiled=%d tilewidth=%u tilelength=%u rowsperstrip=%u "
           "pages=%d\n",
        w, h, bps, spp, photo, comp, planar, TIFFIsTiled(tif) ? 1 : 0, tw, tl,
        rps, TIFFNumberOfDirectories(tif));
    TIFFClose(tif);
    return 0;
  }

  if (w == 0u || h == 0u || (uint64_t)w * h > (uint64_t)1 << 28) {
    fprintf(stderr, "%s: %ux%u is not a size this dumper will allocate\n",
        path, w, h);
    TIFFClose(tif);
    return 1;
  }
  uint32_t * raster = (uint32_t *)_TIFFmalloc((tmsize_t)w * h * 4);
  if (!raster) {
    fprintf(stderr, "%s: out of memory for %ux%u\n", path, w, h);
    TIFFClose(tif);
    return 1;
  }
  // The file's own orientation: see the note at the top. The final 0 is
  // "stop on the first error" rather than "return what was read so far",
  // because a partial raster silently compared against a whole one is a
  // disagreement nobody can explain.
  uint16_t as_stored = ORIENTATION_TOPLEFT;
  TIFFGetFieldDefaulted(tif, TIFFTAG_ORIENTATION, &as_stored);
  if (!TIFFReadRGBAImageOriented(tif, w, h, raster, as_stored, 0)) {
    fprintf(stderr, "%s: libtiff would not decode it\n", path);
    _TIFFfree(raster);
    TIFFClose(tif);
    return 1;
  }

  FILE * out = stdout;
  if (out_path) {
    out = fopen(out_path, "wb");
    if (!out) {
      fprintf(stderr, "%s: cannot write\n", out_path);
      _TIFFfree(raster);
      TIFFClose(tif);
      return 1;
    }
  }
  fwrite("TIFO", 1, 4, out);
  put_u32_le(out, w);
  put_u32_le(out, h);
  for (uint32_t i = 0; i < w * h; i++) {
    const uint32_t p = raster[i];
    const unsigned char rgba[4] = {(unsigned char)TIFFGetR(p),
        (unsigned char)TIFFGetG(p), (unsigned char)TIFFGetB(p),
        (unsigned char)TIFFGetA(p)};
    fwrite(rgba, 1, 4, out);
  }
  if (out != stdout) {
    fclose(out);
  }
  _TIFFfree(raster);
  TIFFClose(tif);
  return 0;
}
