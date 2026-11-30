/**
 * @file
 *
 * Every TIFF fixture, read by libtiff as well as by this library.
 *
 * The TIFF codec's other tests assert properties - that both byte orders
 * agree, that tiles and strips agree, that a gradient comes back as the
 * gradient that was written. Those are worth having and they are all
 * self-consistency: a decoder that read every file through the same wrong
 * idea would satisfy every one of them. This file is the outside opinion.
 *
 * libtiff is the reference implementation of TIFF and the one every other
 * reader was written against, which makes it the strongest oracle available
 * for this format and *not* a second reading of the specification. Where the
 * document is silent, or where files in the wild disagree with it, libtiff
 * has policies; `documentation/formats/tiff.md` records one this codec does
 * not share. A disagreement here is a question to triage and not a verdict on
 * either side, so the sweep names the files rather than only counting them.
 *
 * The comparison is in RGBA8 because that is what libtiff's RGBA interface
 * returns; a grayscale image this library hands back as GRAY8 is widened the
 * obvious way before comparing, which is what libtiff does internally too.
 *
 * **One conversion stands between the two, and it is a contract and not a
 * tolerance.** libtiff's RGBA raster carries *associated* alpha - its own
 * header names the table that does it, `UaToAa`, "Unassociated alpha to
 * associated alpha conversion LUT" - so a file storing unassociated samples
 * comes back premultiplied. This library's RGBA8 is unassociated, following
 * PNG. Comparing them means putting one into the other's space, and the
 * direction chosen is to premultiply ours, because that is the direction with
 * no division in it and so no case where the two disagree only about
 * rounding. It is applied to every pixel of every file identically, which is
 * what makes it a change of units rather than an exception sized to pass a
 * known failure. Alpha itself is compared unconverted, because nothing
 * transforms it.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "../../oracle_gate.h"

namespace {

/** One decoded image, as RGBA8 with the stride taken out. */
struct Image {
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint8_t> rgba;
  bool ok = false;
  /** Decoded to float - LogLuv - and so not comparable in RGBA8 at all:
   * libtiff's RGBA reader tone-maps it. test_tiff_logluv.cpp compares those
   * against libtiff's float decode instead. */
  bool float_samples = false;
};

std::string data_dir() { return std::string(GIMG_TEST_DATA_TIFF); }
std::string out_dir() { return std::string(GIMG_TEST_OUT_TIFF); }
/** The libtiff sample set, copied out of the pinned image by
 * `make oracle-tools`. Gitignored; the pin is the tarball digest. */
std::string corpus_dir() {
  return std::string(GIMG_TEST_DATA_TIFF) + "/../tiff-corpus";
}

bool looks_like_tiff_name(const std::string & n) {
  return (n.size() > 4u && n.compare(n.size() - 4u, 4u, ".tif") == 0) ||
      (n.size() > 5u && n.compare(n.size() - 5u, 5u, ".tiff") == 0);
}

/** Every .tif under `dir`, one level of subdirectory included - the sample
 * set keeps its bit-depth files in `depth/`. */
void collect(const std::string & dir, const std::string & prefix,
    std::vector<std::string> * out, bool recurse) {
  DIR * d = opendir(dir.c_str());
  if (!d) { return; }
  while (struct dirent * e = readdir(d)) {
    const std::string n = e->d_name;
    if (n == "." || n == "..") { continue; }
    if (looks_like_tiff_name(n)) {
      out->push_back(prefix + n);
    }
    else if (recurse) {
      collect(dir + "/" + n, prefix + n + "/", out, false);
    }
  }
  closedir(d);
}

std::vector<std::string> fixtures() {
  std::vector<std::string> names;
  collect(data_dir(), "", &names, false);
  std::sort(names.begin(), names.end());
  return names;
}

/** The depth series as ImageMagick reads it, by `make oracle-tools`. */
std::string depth_dir() {
  return std::string(GIMG_TEST_DATA_TIFF) + "/../tiff-depth";
}

/** The CCITT variants libtiff writes, also by `make oracle-tools`. */
std::string fax_dir() {
  return std::string(GIMG_TEST_DATA_TIFF) + "/../tiff-fax";
}

std::vector<std::string> corpus() {
  std::vector<std::string> names;
  collect(corpus_dir(), "", &names, true);
  std::sort(names.begin(), names.end());
  return names;
}

/**
 * Whether every row in which the two rasters differ is one libtiff filled
 * from its own earlier output and this library left untouched.
 *
 * See the call site for the measurement. Both halves are required: a row
 * that merely repeats an earlier one is ordinary picture content, and a row
 * of ours that is uniform is ordinary too. Together they are the signature
 * of a short block and of nothing else.
 */
bool only_stale_rows_differ(const Image & mine, const Image & theirs);

/** What this library makes of a file, widened to RGBA8. */
Image ours(const std::string & dir, const std::string & name) {
  Image img;
  std::ifstream f(dir + "/" + name, std::ios::binary);
  const std::vector<uint8_t> bytes(
      (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (bytes.empty()) { return img; }
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(bytes.data(), bytes.size(), &s) != GIMG_OK) {
    return img;
  }
  GIMG_Doc * doc = nullptr;
  if (gimg_doc_load(s, nullptr, nullptr, &doc) == GIMG_OK && doc) {
    GIMG_Raster * raster = nullptr;
    if (gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &raster) == GIMG_OK &&
        raster) {
      img.width = gimg_raster_width(raster);
      img.height = gimg_raster_height(raster);
      const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
      const size_t bpp = gimg_raster_bytes_per_pixel(fmt);
      if (fmt && fmt->channel_type == GIMG_CHANNEL_FLOAT) {
        img.ok = true;
        img.float_samples = true;
        gimg_raster_destroy(raster);
        gimg_doc_destroy(doc);
        gimg_stream_destroy(s);
        return img;
      }
      // CMYK8 and RGBA8 are both four bytes, so the model rather than the
      // width is what says which. libtiff's RGBA reader converts separated
      // images to RGB; this codec hands back CMYK, so the comparison does
      // the conversion - with libtiff's own formula, measured below.
      const bool cmyk = fmt && fmt->channel_model == GIMG_CHANNEL_CMYK;
      // Which of libtiff's three narrowings applies is decided here, from
      // the raster this codec produced, rather than passed in by whichever
      // sweep is calling. It used to be a parameter, and the write sweep
      // passed the wrong one: a 16-bit *grayscale* file went through the
      // rounded rescale where libtiff keeps the high byte, and twenty
      // written files disagreed for a reason that had nothing to do with the
      // writer.
      const bool narrow_by_high_byte =
          fmt && fmt->channel_model == GIMG_CHANNEL_GRAY;
      const size_t stride = gimg_raster_stride_bytes(raster);
      const uint8_t * p = (const uint8_t *)gimg_raster_pixels(raster);
      img.rgba.resize((size_t)img.width * img.height * 4u);
      for (uint32_t y = 0; y < img.height; y++) {
        for (uint32_t x = 0; x < img.width; x++) {
          const uint8_t * src = p + ((size_t)y * stride) + ((size_t)x * bpp);
          uint8_t * dst = img.rgba.data() +
              (((size_t)y * img.width + x) * 4u);
          // A 16-bit raster is narrowed to compare, and **libtiff narrows
          // sixteen bits three different ways depending on which of its
          // paths the file takes**. All three are measured, not assumed:
          //
          //   ColorMap entry   high byte   3139 of 3139 on flower-palette-08
          //   greyscale sample high byte   3000 of 3000 on flower-minisblack-16
          //   RGB sample       rounded     9000 of 9000 on flower-rgb-contig-16
          //
          // The codec follows libtiff only where the narrowing is forced -
          // a ColorMap narrowed on the way into an 8-bit raster - and keeps
          // full precision everywhere else, so a 16-bit file comes back as
          // GRAY16 or RGBA16 and the caller decides. This comparison is
          // therefore where the three rules have to be reproduced, and the
          // raster itself says which one applies.
          const uint16_t * wide = (const uint16_t *)(const void *)src;
          auto narrow = [narrow_by_high_byte](uint16_t v) {
            return narrow_by_high_byte
                ? (uint8_t)(v >> 8)
                : (uint8_t)(((uint32_t)v * 255u + 32767u) / 65535u);
          };
          if (cmyk) {
            // libtiff's tif_getimage.c: k = 255 - K, then each channel is
            // (k * (255 - ink)) / 255, truncating. Reproduced rather than
            // approximated, because an "about right" conversion here would
            // absorb a real inversion or channel-order defect.
            const unsigned kk = bpp == 4u
                ? 255u - src[3]
                : 255u - (unsigned)(wide[3] >> 8);
            for (size_t c = 0; c < 3u; c++) {
              const unsigned ink = bpp == 4u
                  ? src[c]
                  : (unsigned)(wide[c] >> 8);
              dst[c] = (uint8_t)((kk * (255u - ink)) / 255u);
            }
            dst[3] = 255u;
            continue;
          }
          switch (bpp) {
          case 1u:
            dst[0] = dst[1] = dst[2] = src[0];
            dst[3] = 255u;
            break;
          case 2u:
            dst[0] = dst[1] = dst[2] = narrow(wide[0]);
            dst[3] = 255u;
            break;
          case 8u:
            for (size_t k = 0; k < 4u; k++) {
              dst[k] = narrow(wide[k]);
            }
            break;
          default:
            std::memcpy(dst, src, 4u);
            break;
          }
        }
      }
      img.ok = true;
    }
    if (raster) { gimg_raster_destroy(raster); }
  }
  if (doc) { gimg_doc_destroy(doc); }
  gimg_stream_destroy(s);
  return img;
}

/** What libtiff said about one file: its fields, and whether it decoded. */
struct Reference {
  bool ok = false;
  unsigned photometric = 0xFFFFu;
  unsigned compression = 1u;
  unsigned bps = 0u;
  unsigned spp = 0u;
  unsigned planar = 1u;
  bool tiled = false;
  /** ExtraSamples' first value plus one, so 0 means the field is absent.
   * 2 is associated alpha, TIFF 6.0 section 18's word for premultiplied. */
  unsigned extra = 0u;
  unsigned orientation = 1u; ///< Tag 274, defaulted to 1.
};

std::string flatten(const std::string & name) {
  std::string out = name;
  for (char & c : out) {
    if (c == '/') { c = '_'; }
  }
  return out;
}

/**
 * Ask libtiff about every file in one container run.
 *
 * A container start costs more than a decode, and the sample set is
 * sixty-one files: asked one at a time this took twenty-six seconds, of which
 * almost all was engine startup. The tool's --batch mode reads the paths on
 * stdin and writes one raster per file, so the whole sweep is one run.
 */
/** libtiff's dumper in one of its batch modes over the files `names` of
 * `dir`, which a list names on standard input relative to `dir`. Those files are
 * declared as what the reference reads, since no argument names them: in a
 * replayed run (tests/oracle_answers.h) the answer is only libtiff's if the
 * bytes are the ones it was recorded for - which, for the files this library
 * wrote, is the whole question. */
oracle_gate::Call libtiff_call(const char * mode, const std::string & dir,
    const std::vector<std::string> & names, const std::string & list,
    const std::string & answers) {
  oracle_gate::Call call;
  call.reference = "libtiff";
  call.scratch = {out_dir()};
  call.argv = {oracle_gate::repo_root() +
          "/tests/tools/tiff-oracle/build/dump_tiff_pixels_libtiff",
      mode, dir, out_dir()};
  for (const std::string & n : names) {
    call.inputs.push_back(dir + "/" + n);
  }
  call.stdin_path = list;
  call.stdout_path = answers;
  return call;
}

std::map<std::string, Reference> ask_libtiff(const std::string & dir,
    const std::vector<std::string> & names) {
  std::map<std::string, Reference> out;
  const std::string root = oracle_gate::repo_root();
  if (root.empty()) { return out; }
  std::error_code ec;
  std::filesystem::create_directories(out_dir(), ec);
  if (ec) {
    return out;
  }

  const std::string list = out_dir() + "/batch.list";
  {
    std::ofstream f(list, std::ios::binary);
    for (const std::string & n : names) { f << n << "\n"; }
  }
  const std::string answers = out_dir() + "/batch.answers";
  if (oracle_gate::run(libtiff_call("--batch", dir, names, list, answers)) != 0) {
    return out;
  }

  std::ifstream f(answers);
  std::string line;
  while (std::getline(f, line)) {
    // name \t status=... \t key=value \t ...
    std::vector<std::string> parts;
    size_t at = 0;
    while (at <= line.size()) {
      const size_t tab = line.find('\t', at);
      parts.push_back(line.substr(at, tab == std::string::npos
                  ? std::string::npos
                  : tab - at));
      if (tab == std::string::npos) { break; }
      at = tab + 1u;
    }
    if (parts.size() < 2u) { continue; }
    Reference ref;
    for (size_t i = 1; i < parts.size(); i++) {
      const size_t eq = parts[i].find('=');
      if (eq == std::string::npos) { continue; }
      const std::string key = parts[i].substr(0, eq);
      const std::string val = parts[i].substr(eq + 1u);
      if (key == "status") { ref.ok = (val == "ok"); }
      else if (key == "photometric") { ref.photometric = (unsigned)std::stoul(val); }
      else if (key == "compression") { ref.compression = (unsigned)std::stoul(val); }
      else if (key == "bps") { ref.bps = (unsigned)std::stoul(val); }
      else if (key == "spp") { ref.spp = (unsigned)std::stoul(val); }
      else if (key == "planar") { ref.planar = (unsigned)std::stoul(val); }
      else if (key == "tiled") { ref.tiled = (val != "0"); }
      else if (key == "extra") { ref.extra = (unsigned)std::stoul(val); }
      else if (key == "orientation") {
        ref.orientation = (unsigned)std::stoul(val);
      }
    }
    out[parts[0]] = ref;
  }
  return out;
}

/** The raster libtiff left for one file, if it left one. */
Image reference_pixels(const std::string & name) {
  Image img;
  std::ifstream f(out_dir() + "/" + flatten(name) + ".raw", std::ios::binary);
  const std::vector<uint8_t> blob(
      (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (blob.size() < 12u || std::memcmp(blob.data(), "TIFO", 4) != 0) {
    return img;
  }
  auto u32 = [&](size_t at) {
    return (uint32_t)blob[at] | ((uint32_t)blob[at + 1] << 8) |
        ((uint32_t)blob[at + 2] << 16) | ((uint32_t)blob[at + 3] << 24);
  };
  img.width = u32(4);
  img.height = u32(8);
  const size_t want = (size_t)img.width * img.height * 4u;
  if (blob.size() < 12u + want) { return img; }
  img.rgba.assign(blob.begin() + 12, blob.begin() + 12 + (long)want);
  img.ok = true;
  return img;
}

} // namespace

ORACLE_SENTINEL(TiffOracle, libtiff)
ORACLE_SENTINEL(TiffOracle, imagemagick)

namespace {

/** libtiff's one-line description of a file, for the lists printed below. */
std::string describe(const Reference & r) {
  if (r.photometric == 0xFFFFu && r.bps == 0u) {
    return "libtiff would not open it";
  }
  return "photometric " + std::to_string(r.photometric) + ", " +
      std::to_string(r.bps) + " bits x " + std::to_string(r.spp) +
      ", compression " + std::to_string(r.compression) +
      (r.planar == 2u ? ", planar" : "") + (r.tiled ? ", tiled" : "");
}

bool only_stale_rows_differ(const Image & mine, const Image & theirs) {
  if (mine.width == 0u || mine.height == 0u) {
    return false;
  }
  const size_t row = (size_t)mine.width * 4u;
  bool any = false;
  for (uint32_t y = 0; y < mine.height; y++) {
    const uint8_t * a = mine.rgba.data() + ((size_t)y * row);
    const uint8_t * b = theirs.rgba.data() + ((size_t)y * row);
    if (std::memcmp(a, b, row) == 0) {
      continue;
    }
    any = true;
    // Ours must be one colour across the row: a block that decoded nothing
    // leaves the raster as it was created.
    for (size_t i = 4; i < row; i += 4u) {
      if (std::memcmp(a, a + i, 4u) != 0) {
        return false;
      }
    }
    // Theirs must be an exact copy of a row it produced earlier.
    bool copied = false;
    for (uint32_t k = 0; k < y && !copied; k++) {
      copied =
          std::memcmp(b, theirs.rgba.data() + ((size_t)k * row), row) == 0;
    }
    if (!copied) {
      return false;
    }
  }
  return any;
}

struct Tally {
  long agreed = 0;
  long differed = 0;
  long both_refused = 0;
  long only_we_read = 0;
  long only_they_read = 0;
  std::vector<std::string> disagreements;
  std::vector<std::string> we_alone;
  std::vector<std::string> they_alone;
  std::vector<std::string> neither;
  long rounding_samples = 0;
  long rounding_files = 0;
  long oriented = 0;
  long ojpeg_ycbcr = 0;
  long stale_rows = 0;
  std::vector<std::string> float_elsewhere;
};

/** Compare one directory's files, sample for sample, in libtiff's space. */
void sweep(const std::string & dir, const std::vector<std::string> & names,
    Tally * t) {
  const std::map<std::string, Reference> refs = ask_libtiff(dir, names);
  for (const std::string & name : names) {
    const auto found = refs.find(name);
    const Reference ref = (found == refs.end()) ? Reference() : found->second;
    const Image a = ours(dir, name);
    const Image b = ref.ok ? reference_pixels(name) : Image();
    if (!a.ok && !b.ok) {
      t->both_refused++;
      t->neither.push_back(name + " (" + describe(ref) + ")");
      continue;
    }
    if (a.ok && !b.ok) {
      t->only_we_read++;
      t->we_alone.push_back(name + " (" + describe(ref) + ")");
      continue;
    }
    if (!a.ok && b.ok) {
      t->only_they_read++;
      t->they_alone.push_back(name + " (" + describe(ref) + ")");
      continue;
    }
    if (a.float_samples) {
      t->float_elsewhere.push_back(name);
      continue;
    }
    // **A file with an Orientation other than 1 is counted, not compared.**
    //
    // This library applies the tag at decode - gimg_item_decode does it for
    // every codec, the same way it applies a JPEG's or a PNG's Exif
    // orientation - so the raster it hands back is the display image.
    // libtiff's RGBA reader does not do the same thing: asked for
    // ORIENTATION_TOPLEFT on a file declaring 6, it *flips* rather than
    // transposing. Measured on tiff_4x4_metadata.tif, whose first pixel
    // comes back as the source's top-right rather than its bottom-left.
    //
    // Comparing them would be comparing two transforms, one of which is
    // wrong, rather than two decoders. That the orientation is read, applied
    // and written back is asserted in test_tiff_decode.cpp, where it can be
    // checked against the specification instead of against libtiff.
    if (ref.orientation != 1u) {
      t->oriented++;
      continue;
    }
    // **An old-style JPEG in YCbCr is counted, not compared**, because
    // libtiff converts its colour by a rule it does not apply to the modern
    // spelling of the same data.
    //
    // Measured, with a minimal pair: rewriting ReferenceBlackWhite from the
    // full-range default to CCIR 601's studio range changes libtiff's answer
    // for a compression-6 file and *does not change it at all* for a
    // compression-7 one. So libtiff routes old-style JPEG through
    // tif_getimage's generic YCbCr path, which applies section 21's
    // conversion with that tag, and routes new-style JPEG through libjpeg,
    // which applies JFIF's. This codec applies JFIF's for both, because for
    // both the payload is a JPEG datastream written by a JPEG encoder - and
    // it agrees with libtiff exactly on every compression-7 file, YCbCr
    // included.
    //
    // What stands in place of a comparison here is three fixtures:
    // tiff_jpeg_gray.tif, tiff_ojpeg_gray.tif and
    // tiff_ojpeg_gray_interchange.tif are the same grayscale JPEG cut three
    // ways, where there is no colour model to disagree about, and libtiff
    // agrees with all three sample for sample. Everything this file does to
    // an old-style JPEG - assembling a frame header, finding the tables,
    // correcting a 1992 scan header - is checked there.
    if (ref.compression == 6u && ref.photometric == 6u) {
      t->ojpeg_ycbcr++;
      continue;
    }
    // **A file whose last block is short, where libtiff hands back its
    // previous buffer.**
    //
    // libtiff decodes a strip into a reused scanline buffer, and when a
    // codec reports the strip short it leaves the rows it did not reach as
    // they were - which is the *previous* strip's pixels, not an error and
    // not a blank. Measured on text.tif, the sample set's only ThunderScan
    // file: its last strip declares 39 rows and encodes 36, and libtiff's
    // rows 357 and 358 come back byte-identical to its own rows 293 and 294.
    //
    // So the condition is stated as what that looks like rather than as a
    // file name: every row where the two readers differ is, on libtiff's
    // side, an exact copy of an earlier row of libtiff's own raster, and on
    // ours a row that decoded to nothing. Reproducing a stale buffer is not
    // something a decoder should be asked to do, and if libtiff stops doing
    // it this stops firing and the comparison resumes.
    //
    // What stands in place of it is tiff_thunderscan.tif, the same
    // compression on a file that is not truncated, which libtiff and this
    // codec agree about sample for sample.
    if (a.width == b.width && a.height == b.height &&
        only_stale_rows_differ(a, b)) {
      t->stale_rows++;
      continue;
    }
    if (a.width != b.width || a.height != b.height) {
      t->differed++;
      t->disagreements.push_back(name + ": geometry, ours " +
          std::to_string(a.width) + "x" + std::to_string(a.height) +
          ", libtiff " + std::to_string(b.width) + "x" +
          std::to_string(b.height));
      continue;
    }
    size_t first_bad = (size_t)-1;
    long bad_samples = 0;
    long clamped_samples = 0;
    const bool palette = ref.photometric == 3u;
    for (size_t i = 0; i < a.rgba.size(); i += 4u) {
      const unsigned alpha = a.rgba[i + 3u];
      for (size_t k = 0; k < 4u; k++) {
        // Alpha passes straight through; colour is premultiplied into
        // libtiff's space first. See the note at the top of this file.
        const unsigned mine = (k == 3u)
            ? alpha
            : ((unsigned)a.rgba[i + k] * alpha + 127u) / 255u;
        const unsigned theirs = b.rgba[i + k];
        if (mine == theirs) { continue; }
        // The one place the comparison cannot see, and it is stated as a
        // condition on the data rather than as a width.
        //
        // libtiff's raster is premultiplied and this library's is not, so
        // ours() multiplies back to compare - and that round trip is lossy
        // in exactly one case: a file storing a colour brighter than its own
        // alpha allows. Unassociating it saturates at full scale, and the
        // excess cannot be multiplied back. A sample is excused only when
        // ours is *exactly* saturated and libtiff's is at or above the
        // alpha, which is the signature of that clamp and of nothing else.
        // Measured on strike.tif: 232 samples of 204,800, every one of that
        // shape, and the 233rd - a zero-alpha pixel - was a defect this
        // found, now fixed by keeping what the file stored.
        if (k != 3u && a.rgba[i + k] == 255u && theirs >= alpha) {
          clamped_samples++;
          continue;
        }
        // The other end of the same conversion. At zero alpha there is
        // nothing to divide by, so this codec hands back what the file
        // stored and libtiff hands back the same bytes untouched - and the
        // comparison's own multiply is what destroys them, not either
        // decoder. Restricted to a file that declares associated alpha,
        // because for an unassociated one libtiff really does multiply and
        // a zero there really should be zero.
        if (k != 3u && alpha == 0u && ref.extra == 2u &&
            a.rgba[i + k] == theirs) {
          clamped_samples++;
          continue;
        }
        // No tolerance, deliberately. There was one here for a palette
        // rounding difference, and measuring it turned it into a defect
        // instead: libtiff narrows a ColorMap with `v >> 8` and this codec
        // was rescaling, so the two disagreed by one on about half the
        // entries of a real map. The codec matches now and the comparison is
        // exact everywhere, which is the only setting in which a real
        // one-sample defect cannot hide.
        (void)palette;
        bad_samples++;
        if (first_bad == (size_t)-1) { first_bad = i + k; }
      }
    }
    t->rounding_samples += clamped_samples;
    if (clamped_samples > 0) { t->rounding_files++; }
    if (bad_samples == 0) {
      t->agreed++;
    }
    else {
      t->differed++;
      t->disagreements.push_back(name + ": " + std::to_string(bad_samples) +
          " of " + std::to_string(a.rgba.size()) +
          " samples, first at pixel " + std::to_string(first_bad / 4u) +
          " channel " + std::to_string(first_bad % 4u) + ", ours " +
          std::to_string((int)a.rgba[first_bad]) + " (alpha " +
          std::to_string((int)a.rgba[(first_bad & ~(size_t)3u) + 3u]) +
          ") libtiff " + std::to_string((int)b.rgba[first_bad]));
    }
  }
}

void report(const char * label, const Tally & t) {
  std::printf("  %s: %ld agreed, %ld differed, %ld both refused, %ld only we "
              "read, %ld only libtiff read\n",
      label, t.agreed, t.differed, t.both_refused, t.only_we_read,
      t.only_they_read);
  // What libtiff reads and this codec does not is the to-do list, so it is
  // printed rather than counted. The reverse would be a finding: a file this
  // library reads and the reference implementation will not is either not a
  // TIFF or a place where we are being too generous.
  for (const std::string & n : t.they_alone) {
    std::printf("    libtiff reads and we do not: %s\n", n.c_str());
  }
  for (const std::string & n : t.we_alone) {
    std::printf("    we read and libtiff does not: %s\n", n.c_str());
  }
  for (const std::string & n : t.neither) {
    std::printf("    neither reads: %s\n", n.c_str());
  }
  for (const std::string & n : t.float_elsewhere) {
    std::printf("    float, compared in test_tiff_logluv.cpp: %s\n",
        n.c_str());
  }
  if (t.oriented > 0) {
    std::printf("    %ld files declare an Orientation and are not compared: "
                "this library applies it and libtiff does not transpose\n",
        t.oriented);
  }
  if (t.stale_rows > 0) {
    std::printf("    %ld files have a short last block, where libtiff hands "
                "back its previous strip's rows rather than an error\n",
        t.stale_rows);
  }
  if (t.ojpeg_ycbcr > 0) {
    std::printf("    %ld old-style JPEG files are YCbCr and are not "
                "compared: libtiff applies ReferenceBlackWhite to "
                "compression 6 and not to compression 7\n",
        t.ojpeg_ycbcr);
  }
  if (t.rounding_files > 0) {
    std::printf("    %ld samples in %ld files are the associated-alpha "
                "clamp, which the comparison cannot see past\n",
        t.rounding_samples, t.rounding_files);
  }
}

} // namespace

TEST(TiffOracle, EveryFixtureLibtiffReadsIsReadTheSameWay) {
  if (!oracle_gate::reachable("libtiff")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  const std::vector<std::string> names = fixtures();
  ASSERT_FALSE(names.empty()) << "no fixtures under " << data_dir();
  std::printf("  %s\n", oracle_gate::provenance("libtiff").c_str());

  Tally t;
  sweep(data_dir(), names, &t);
  report("fixtures", t);

  // The alarm on the sweep itself. A comparison that reached no file agrees
  // with everything, and the count is the only thing that separates "libtiff
  // read twelve files and said the same as us" from "libtiff read none".
  EXPECT_GT(t.agreed + t.differed, 8)
      << "only " << (t.agreed + t.differed)
      << " files were compared at all, so this sweep is not seeing the corpus";
  for (const std::string & line : t.disagreements) {
    ADD_FAILURE() << line;
  }
}

/**
 * The same comparison over files this library did not write.
 *
 * tests/data/tiff/ is a generator's output, and a generator writes what its
 * author had already understood: every fixture there covers a case somebody
 * thought of. The libtiff sample set is 76 files written by other encoders
 * against a format none of us wrote, which is the only kind of corpus that
 * can surprise a decoder.
 *
 * **It is not required to be fully read**, and that is the point of running
 * it now rather than when the codec is finished. What it must do is never
 * *disagree*: a file this codec reads at all it must read the same way
 * libtiff does. The count it cannot read is printed every run and is the work
 * queue.
 */
TEST(TiffOracle, NothingInTheLibtiffSampleSetIsReadDifferently) {
  if (!oracle_gate::reachable("libtiff")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  const std::vector<std::string> names = corpus();
  ASSERT_FALSE(names.empty())
      << "the libtiff sample set is not in " << corpus_dir()
      << ".\nRun `make oracle-tools`, which copies it out of the pinned "
         "image. It is gitignored on purpose: the pin is the tarball digest "
         "in tools/oracle/VERSIONS, not these bytes.";

  Tally t;
  sweep(corpus_dir(), names, &t);
  report("libtiffpic", t);
  std::printf("  %s\n", oracle_gate::provenance("libtiffpic").c_str());

  // The see-alarm. libtiff's own RGBA reader refuses the 6-, 10-, 12-, 14-,
  // 24- and 32-bit files in this set, so the number of images either reader
  // can open is well under sixty-one; what this asserts is that the sweep is
  // looking at the corpus at all, and it rises as the codec grows.
  EXPECT_GT(t.agreed + t.differed + t.only_they_read, 30)
      << "the sample set has 61 images and this run saw "
      << (t.agreed + t.differed + t.only_they_read);
  for (const std::string & line : t.disagreements) {
    ADD_FAILURE() << line;
  }
}

/** One decoded image widened to RGBA16, the shape ImageMagick was asked for,
 * loaded with GIMG_Load_Options.tiff_narrowing @p narrowing. */
std::vector<uint16_t> ours_rgba16(const std::string & dir,
    const std::string & name, uint32_t * out_w, uint32_t * out_h,
    uint8_t narrowing = GIMG_TIFF_NARROW_ROUND) {
  std::vector<uint16_t> out;
  *out_w = *out_h = 0;
  std::ifstream f(dir + "/" + name, std::ios::binary);
  const std::vector<uint8_t> bytes(
      (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (bytes.empty()) { return out; }
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(bytes.data(), bytes.size(), &s) != GIMG_OK) {
    return out;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Raster * raster = nullptr;
  GIMG_Load_Options lo = GIMG_LOAD_OPTIONS_INIT;
  lo.tiff_narrowing = narrowing;
  if (gimg_doc_load(s, &lo, nullptr, &doc) == GIMG_OK && doc &&
      gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &raster) == GIMG_OK &&
      raster) {
    const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
    const uint32_t w = gimg_raster_width(raster);
    const uint32_t h = gimg_raster_height(raster);
    const size_t stride = gimg_raster_stride_bytes(raster);
    const size_t ch = fmt->channel_count;
    const unsigned bits = gimg_pixel_format_channel_bits(fmt, 0);
    const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(raster);
    out.resize((size_t)w * h * 4u);
    for (uint32_t y = 0; y < h; y++) {
      for (uint32_t x = 0; x < w; x++) {
        uint16_t v[4] = {0, 0, 0, 65535u};
        for (size_t k = 0; k < ch && k < 4u; k++) {
          const size_t at = (y * stride) + (x * ch * (bits / 8u));
          // An eight-bit raster is widened by 257, which is the exact
          // full-range map from eight bits to sixteen and is what makes one
          // comparison serve every depth.
          v[k] = bits == 16u
              ? ((const uint16_t *)(const void *)(p + at))[k]
              : (uint16_t)(p[at + k] * 257u);
        }
        if (ch == 1u) { v[1] = v[2] = v[0]; }
        std::memcpy(&out[(((size_t)y * w) + x) * 4u], v, sizeof(v));
      }
    }
    *out_w = w;
    *out_h = h;
  }
  if (raster) { gimg_raster_destroy(raster); }
  if (doc) { gimg_doc_destroy(doc); }
  gimg_stream_destroy(s);
  return out;
}

/**
 * Every bit depth, against the only reference that reads them.
 *
 * libtiff's RGBA reader refuses 6, 10, 12, 14, 24 and 32 bits outright, so
 * the sweep that corroborates this codec everywhere else is blind to exactly
 * the depths where a sample straddles byte boundaries and the arithmetic is
 * hardest to get right. ImageMagick reads them through libtiff's *scanline*
 * API, which does not refuse them, and is asked here for 16-bit RGBA so that
 * one comparison serves every depth.
 *
 * Palette and separated files are left out of this one: they are covered by
 * the libtiff sweep at the depths libtiff reads, and comparing them here
 * would be comparing two colour-map narrowings and a CMYK-to-RGB conversion
 * rather than two sample readers.
 *
 * Three things were settled by running it, and none of them by argument:
 * ImageMagick's widening rounds and its narrowing truncates; a depth that
 * does not divide eight exactly belongs in a 16-bit raster; and at six bits
 * an eight-bit raster disagreed on 3,071 samples of 3,139.
 *
 * The narrowing is the one place the library and ImageMagick part by
 * default: above sixteen bits the library takes the code nearest the
 * fraction the sample states, and ImageMagick the code below it. So both
 * readings are pinned. With GIMG_TIFF_NARROW_TRUNCATE every file must agree
 * exactly. With the default, a file of sixteen bits or fewer must still agree
 * exactly, and a deeper one may differ only by one code where ImageMagick's
 * is the one past the fraction - and the deeper files together must differ
 * somewhere, or the two readings were not told apart.
 */
TEST(TiffOracle, EveryBitDepthImageMagickReadsIsReadTheSameWay) {
  if (!oracle_gate::reachable("imagemagick")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  std::vector<std::string> names;
  collect(depth_dir(), "", &names, false);
  std::vector<std::string> dumps;
  {
    DIR * d = opendir(depth_dir().c_str());
    if (d) {
      while (struct dirent * e = readdir(d)) {
        const std::string n = e->d_name;
        if (n.size() > 5u && n.compare(n.size() - 5u, 5u, ".rgba") == 0) {
          dumps.push_back(n);
        }
      }
      closedir(d);
    }
  }
  std::sort(dumps.begin(), dumps.end());
  ASSERT_FALSE(dumps.empty())
      << "the depth series has not been dumped into " << depth_dir()
      << ".\nRun `make oracle-tools`, which reads it with the pinned "
         "ImageMagick.";
  std::printf("  %s\n", oracle_gate::provenance("imagemagick").c_str());

  long agreed = 0, differed = 0, deep = 0;
  size_t deep_parted = 0; // Samples where the two readings part, deep files.
  for (const std::string & dump : dumps) {
    const std::string name = dump.substr(0, dump.size() - 5u);
    std::ifstream f(depth_dir() + "/" + dump, std::ios::binary);
    const std::vector<uint8_t> raw(
        (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    // The depth is in the name: flower-minisblack-24.tif.
    const size_t dash = name.rfind('-');
    const int depth = dash == std::string::npos
        ? 0
        : std::atoi(name.substr(dash + 1u).c_str());
    ASSERT_GT(depth, 0) << name << ": no depth in the name";
    for (const uint8_t narrowing :
        {(uint8_t)GIMG_TIFF_NARROW_TRUNCATE, (uint8_t)GIMG_TIFF_NARROW_ROUND}) {
      SCOPED_TRACE(narrowing == GIMG_TIFF_NARROW_ROUND ? "rounded"
                                                       : "truncated");
      uint32_t w = 0, h = 0;
      const std::vector<uint16_t> mine =
          ours_rgba16(corpus_dir() + "/depth", name, &w, &h, narrowing);
      ASSERT_FALSE(mine.empty()) << name << " did not decode";
      ASSERT_EQ(raw.size(), mine.size() * 2u)
          << name << ": ImageMagick's dump is " << raw.size()
          << " bytes and ours is " << (mine.size() * 2u);
      const bool rounded_deep =
          narrowing == GIMG_TIFF_NARROW_ROUND && depth > 16;
      size_t bad = 0, above = 0, first = (size_t)-1;
      for (size_t i = 0; i < mine.size(); i++) {
        const uint16_t theirs =
            (uint16_t)(raw[i * 2u] | ((uint16_t)raw[(i * 2u) + 1u] << 8));
        // The nearest code, where ImageMagick takes the one below the
        // fraction (above it for WhiteIsZero, complemented afterwards).
        if (rounded_deep &&
            (mine[i] == theirs + 1u || (uint32_t)mine[i] + 1u == theirs)) {
          above++;
          continue;
        }
        if (theirs != mine[i]) {
          if (first == (size_t)-1) { first = i; }
          bad++;
        }
      }
      if (rounded_deep) {
        // A file may read the same both ways (the series' 24-bit files do,
        // measured); the deeper files together must not.
        deep++;
        deep_parted += above;
      }
      if (bad == 0u) {
        agreed++;
        continue;
      }
      differed++;
      ADD_FAILURE() << name << ": " << bad << " of " << mine.size()
                    << " samples, first at pixel " << (first / 4u)
                    << " channel " << (first % 4u) << ", ours " << mine[first];
    }
  }
  std::printf("  depth series: %ld agreed, %ld differed, both readings; "
              "%ld deeper than sixteen bits\n",
      agreed, differed, deep);
  EXPECT_GT(agreed + differed, 30)
      << "only " << (agreed + differed) << " depth readings were compared";
  EXPECT_GT(deep, 0) << "no file deeper than sixteen bits was compared";
  std::printf("  the two readings part on %zu samples of the deeper files\n",
      deep_parted);
  EXPECT_GT(deep_parted, 0u)
      << "the rounded reading agreed with ImageMagick's truncation on every "
         "deeper file, so the two readings were not told apart";
}

/**
 * Every way libtiff can encode CCITT, read the same way.
 *
 * The sample set's only two fax files are both Group 3, both
 * one-dimensional and both FillOrder 2. Group 4, two-dimensional coding,
 * byte-aligned rows, the other fill order and a strip boundary in the middle
 * of a page are therefore all *absent* from it - and a corpus that cannot
 * vary an axis says nothing about it however green it is. So libtiff is
 * asked to write the same adversarial bilevel raster fourteen ways, and all
 * fourteen must come back the same.
 *
 * The raster is in tests/tools/tiff-oracle/make_fax_tiffs_libtiff.c and is
 * chosen against the coding rather than against the picture: runs past 2560
 * that need two makeup codes, single-pixel alternation, edges that move one,
 * two and three pixels a row, and blocks that end above where the row below
 * ends.
 *
 * Every other compression this codec reads also has hand-built fixtures in
 * tests/data/tiff/, written by the generator there, and CCITT deliberately
 * does not. Writing one would mean a third copy of the 208-code T.4 table -
 * there is one in the codec and a five-code fragment in the BMP generator -
 * and a Python encoder written by the same hand as the decoder can only
 * confirm that hand. libtiff is a different hand, and an encoder is what a
 * decoder needs to be checked against. What tests/data/tiff/ keeps is the
 * one CCITT case that needs no encoder: a block that decodes to nothing.
 */
TEST(TiffOracle, EveryWayLibtiffEncodesCcittIsReadTheSameWay) {
  if (!oracle_gate::reachable("libtiff")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  std::vector<std::string> names;
  collect(fax_dir(), "", &names, false);
  std::sort(names.begin(), names.end());
  ASSERT_FALSE(names.empty())
      << "the CCITT variants are not in " << fax_dir()
      << ".\nRun `make oracle-tools`, which writes them with the pinned "
         "libtiff. They are gitignored on purpose: the pin is the image.";

  Tally t;
  sweep(fax_dir(), names, &t);
  report("ccitt variants", t);

  // The see-alarm, and a tight one: these files exist for this sweep, so
  // every single one of them must have been compared.
  EXPECT_EQ(t.agreed + t.differed, (long)names.size())
      << "only " << (t.agreed + t.differed) << " of " << names.size()
      << " CCITT variants were compared";
  for (const std::string & line : t.disagreements) {
    ADD_FAILURE() << line;
  }
}

/**
 * The same fourteen files, checked without asking libtiff anything.
 *
 * The sweep above compares each variant against libtiff's own reading of it,
 * which is the strong check and the one that needs the container. This is
 * the cheap half of the same question: every variant is the same picture, so
 * every variant must decode to what the uncompressed one decodes to. It
 * catches a decoder that is wrong the same way libtiff is - and it is the
 * only one of the two that can, since there a comparison against libtiff
 * agrees.
 */
TEST(TiffFax, EveryVariantDecodesToTheUncompressedOne) {
  std::vector<std::string> names;
  collect(fax_dir(), "", &names, false);
  std::sort(names.begin(), names.end());
  // Not a skip. These files are produced by the same `make oracle-tools`
  // that every other sweep here depends on, and the sentinel at the top of
  // this binary has already failed the run if the image is unreachable; a
  // second, quieter way for CCITT coverage to vanish is not wanted.
  ASSERT_FALSE(names.empty())
      << "the CCITT variants are not in " << fax_dir()
      << ".\nRun `make oracle-tools`, which writes them with the pinned "
         "libtiff.";
  const Image want = ours(fax_dir(), "fax_reference.tif");
  ASSERT_TRUE(want.ok) << "the uncompressed reference did not decode";
  ASSERT_GT(want.width, 0u);

  long checked = 0;
  for (const std::string & n : names) {
    if (n == "fax_reference.tif") { continue; }
    const Image got = ours(fax_dir(), n);
    ASSERT_TRUE(got.ok) << n << " did not decode";
    ASSERT_EQ(got.width, want.width) << n;
    ASSERT_EQ(got.height, want.height) << n;
    size_t first = SIZE_MAX;
    for (size_t i = 0; i < want.rgba.size(); i++) {
      if (got.rgba[i] != want.rgba[i]) { first = i; break; }
    }
    EXPECT_EQ(first, SIZE_MAX)
        << n << " differs from the uncompressed reference, first at pixel ("
        << ((first / 4u) % want.width) << ", " << ((first / 4u) / want.width)
        << ") channel " << (first % 4u);
    checked++;
  }
  EXPECT_GT(checked, 10) << "only " << checked << " variants were checked";
}

/**
 * Everything this codec writes, libtiff reads and agrees with.
 *
 * The round-trip sweep already checks that a TIFF this library writes is one
 * it can read back, and that is the weaker half: a writer and a reader that
 * share a misunderstanding agree with each other perfectly. This is the other
 * half. Every fixture is written out under every pair of compression and
 * predictor the writer accepts - stored, PackBits, LZW and Deflate, each with
 * tiff_predictor 0 and 1 (no predictor, and the same file), and LZW and
 * Deflate with Predictor 2 - and big-endian, big-endian with the predictor,
 * and forced BigTIFF; libtiff is asked to read each one and compared sample
 * for sample against the raster that went in. The two pairs the writer
 * refuses, Predictor 2 under none and under PackBits, are asked for too and
 * must be refused with one error in the report; a writer that wrote one
 * anyway has the file compared like the rest, so what libtiff makes of it is
 * in the failure.
 */
TEST(TiffOracle, EverythingWeWriteLibtiffReadsAndAgreesWith) {
  if (!oracle_gate::reachable("libtiff")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  struct Mode {
    const char * name;
    uint8_t compression;
    uint8_t predictor;
    uint8_t big_endian;
    uint8_t bigtiff;
    bool refused;  ///< Predictor 2 where readers apply none.
  };
  const Mode modes[] = {
      {"stored", 0u, 0u, 0u, 0u, false},
      {"stored-predictor-1", 0u, 1u, 0u, 0u, false},
      {"stored-predictor-2", 0u, 2u, 0u, 0u, true},
      {"packbits", 1u, 0u, 0u, 0u, false},
      {"packbits-predictor-1", 1u, 1u, 0u, 0u, false},
      {"packbits-predictor-2", 1u, 2u, 0u, 0u, true},
      {"lzw", 2u, 0u, 0u, 0u, false},
      {"lzw-predictor-1", 2u, 1u, 0u, 0u, false},
      {"lzw-predictor", 2u, 2u, 0u, 0u, false},
      {"deflate", 3u, 0u, 0u, 0u, false},
      {"deflate-predictor-1", 3u, 1u, 0u, 0u, false},
      {"deflate-predictor", 3u, 2u, 0u, 0u, false},
      {"big-endian", 0u, 0u, 1u, 0u, false},
      {"big-endian-lzw-predictor", 2u, 2u, 1u, 0u, false},
      {"bigtiff", 0u, 0u, 0u, GIMG_TIFF_BIG_FORCE, false},
  };
  // Every pair of compression (0..3) and predictor (0..2) is a mode here,
  // so a pair added to the writer's set, or a mode dropped from this table,
  // shows up as this rather than as a file nobody asked libtiff about.
  for (uint8_t c = 0; c <= 3u; c++) {
    for (uint8_t p = 0; p <= 2u; p++) {
      bool seen = false;
      for (const Mode & m : modes) {
        seen = seen || (m.compression == c && m.predictor == p &&
                           !m.big_endian && !m.bigtiff);
      }
      EXPECT_TRUE(seen) << "no mode writes compression " << (int)c
                        << " with predictor " << (int)p;
    }
  }

  const std::string written_dir = out_dir() + "/written";
  {
    std::error_code ec;
    std::filesystem::remove_all(written_dir, ec);
    ASSERT_TRUE(std::filesystem::create_directories(written_dir, ec)) << written_dir;
  }

  // Write everything first, then ask libtiff about the lot in one run.
  std::vector<std::string> names;
  std::map<std::string, std::vector<uint8_t>> expected;
  std::map<std::string, std::pair<uint32_t, uint32_t>> shape;
  long refused = 0, refused_as_asked = 0;
  std::vector<std::string> wrong_refusals;
  for (const std::string & fixture : fixtures()) {
    const Image source = ours(data_dir(), fixture);
    if (!source.ok) { continue; }
    std::vector<uint8_t> bytes;
    {
      std::ifstream f(data_dir() + "/" + fixture, std::ios::binary);
      bytes.assign((std::istreambuf_iterator<char>(f)),
          std::istreambuf_iterator<char>());
    }
    GIMG_Stream * in = nullptr;
    ASSERT_EQ(gimg_stream_create_memory(bytes.data(), bytes.size(), &in),
        GIMG_OK);
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);

    for (const Mode & m : modes) {
      GIMG_Stream * out = nullptr;
      ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
      GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
      opts.tiff_compression = m.compression;
      opts.tiff_predictor = m.predictor;
      opts.tiff_big_endian = m.big_endian;
      opts.tiff_bigtiff = m.bigtiff;
      GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
      GIMG_Diagnostics diag = GIMG_DIAGNOSTICS_INIT;
      rep.diagnostics = &diag;
      const GIMG_Result sr = gimg_doc_save(doc, out, "tiff", &opts, &rep);
      if (m.refused) {
        // Refused for the predictor, before any page is looked at, so for
        // every fixture alike: one error, and nothing written.
        const void * buf = nullptr;
        size_t size = 0;
        ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &buf, &size));
        if (sr == GIMG_ERR_UNSUPPORTED && size == 0u && diag.count == 1u &&
            diag.items[0].severity == GIMG_DIAG_ERROR) {
          refused_as_asked++;
        }
        else {
          wrong_refusals.push_back(fixture + "." + m.name + ": " +
              (sr == GIMG_OK ? "written" : gimg_result_string(sr)) + ", " +
              std::to_string(size) + " bytes, " + std::to_string(diag.count) +
              " diagnostics, where the pair is refused with one error");
        }
      }
      gimg_diagnostics_destroy(&diag);
      if (sr == GIMG_OK) {
        const void * buf = nullptr;
        size_t size = 0;
        ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &buf, &size));
        const std::string name = fixture + "." + m.name + ".tif";
        std::ofstream f(written_dir + "/" + name, std::ios::binary);
        f.write((const char *)buf, (long)size);
        f.close();
        names.push_back(name);
        expected[name] = source.rgba;
        shape[name] = {source.width, source.height};
      }
      else if (!m.refused) {
        // A raster this writer has no TIFF shape for - a palette format, or
        // a depth other than 8 and 16 - is refused rather than written
        // wrong, and the count is printed so a writer that quietly stopped
        // writing anything would show up as a number rather than as silence.
        refused++;
      }
      gimg_stream_destroy(out);
    }
    gimg_doc_destroy(doc);
    gimg_stream_destroy(in);
  }
  ASSERT_FALSE(names.empty()) << "nothing was written, so nothing was checked";

  const std::map<std::string, Reference> refs =
      ask_libtiff(written_dir, names);
  long agreed = 0, differed = 0, unreadable = 0;
  std::vector<std::string> problems;
  for (const std::string & name : names) {
    const auto found = refs.find(name);
    if (found == refs.end() || !found->second.ok) {
      unreadable++;
      problems.push_back(name + ": libtiff would not read what we wrote");
      continue;
    }
    const Image got = reference_pixels(name);
    const std::vector<uint8_t> & want = expected[name];
    if (!got.ok || got.width != shape[name].first ||
        got.height != shape[name].second) {
      differed++;
      problems.push_back(name + ": geometry changed on the way out");
      continue;
    }
    long bad = 0;
    size_t first_bad = (size_t)-1;
    for (size_t i = 0; i < want.size() && i < got.rgba.size(); i += 4u) {
      const unsigned alpha = want[i + 3u];
      for (size_t k = 0; k < 4u; k++) {
        // libtiff's raster is premultiplied; ours is not. Same conversion as
        // the read sweep, and for the same reason.
        const unsigned mine = (k == 3u)
            ? alpha
            : ((unsigned)want[i + k] * alpha + 127u) / 255u;
        if (mine != got.rgba[i + k]) {
          bad++;
          if (first_bad == (size_t)-1) { first_bad = i + k; }
        }
      }
    }
    if (bad == 0) {
      agreed++;
    }
    else {
      differed++;
      problems.push_back(name + ": " + std::to_string(bad) + " samples, " +
          "first at pixel " + std::to_string(first_bad / 4u) + " channel " +
          std::to_string(first_bad % 4u));
    }
  }

  std::printf("  wrote %zu files in %zu modes: %ld agreed with libtiff, "
              "%ld differed, %ld unreadable, %ld saves refused for the "
              "raster, %ld refused for the predictor as they must be\n",
      names.size(), sizeof(modes) / sizeof(modes[0]), agreed, differed,
      unreadable, refused, refused_as_asked);
  EXPECT_GT(agreed, 30) << "too few files were written and read back for "
                           "this to be a sweep";
  EXPECT_GT(refused_as_asked, 0) << "no refused pair was asked for";
  for (const std::string & line : wrong_refusals) {
    ADD_FAILURE() << line;
  }
  for (const std::string & line : problems) {
    ADD_FAILURE() << line;
  }
}

namespace {

/** libtiff's walk of one file: every page and every SubIFD, see --tree. */
struct Tree {
  bool ok = false;
  std::string at;      ///< Where libtiff stopped, when it did.
  std::string levels;  ///< Levels per page, comma-separated.
  std::string subfile; ///< NewSubfileType of every directory.
  int pages = 0;
};

std::map<std::string, Tree> ask_libtiff_tree(const std::string & dir,
    const std::vector<std::string> & names) {
  std::map<std::string, Tree> out;
  const std::string root = oracle_gate::repo_root();
  if (root.empty()) { return out; }
  const std::string list = out_dir() + "/tree.list";
  {
    std::ofstream f(list, std::ios::binary);
    for (const std::string & n : names) { f << n << "\n"; }
  }
  const std::string answers = out_dir() + "/tree.answers";
  if (oracle_gate::run(libtiff_call("--tree", dir, names, list, answers)) != 0) {
    return out;
  }
  std::ifstream f(answers);
  std::string line;
  while (std::getline(f, line)) {
    std::vector<std::string> parts;
    size_t at = 0;
    while (at <= line.size()) {
      const size_t tab = line.find('\t', at);
      parts.push_back(line.substr(at,
          tab == std::string::npos ? std::string::npos : tab - at));
      if (tab == std::string::npos) { break; }
      at = tab + 1u;
    }
    if (parts.size() < 2u) { continue; }
    Tree t;
    for (size_t i = 1; i < parts.size(); i++) {
      const size_t eq = parts[i].find('=');
      if (eq == std::string::npos) { continue; }
      const std::string key = parts[i].substr(0, eq);
      const std::string val = parts[i].substr(eq + 1u);
      if (key == "status") { t.ok = (val == "ok"); }
      else if (key == "at") { t.at = val; }
      else if (key == "pages") { t.pages = std::stoi(val); }
      else if (key == "levels") { t.levels = val; }
      else if (key == "subfile") { t.subfile = val; }
    }
    out[parts[0]] = t;
  }
  return out;
}

/** An opaque RGBA8 or GRAY8 raster whose every pixel says where it is. */
GIMG_Raster * pyramid_raster(uint32_t w, uint32_t h, size_t item, bool gray) {
  GIMG_Raster * r = nullptr;
  if (gimg_raster_create(w, h, gray ? &GIMG_PIXEL_GRAY8 : &GIMG_PIXEL_RGBA8,
          GIMG_RASTER_OWNED, nullptr, 0, &r) != GIMG_OK) {
    return nullptr;
  }
  uint8_t * px = static_cast<uint8_t *>(gimg_raster_pixels(r));
  const size_t stride = gimg_raster_stride_bytes(r);
  for (uint32_t y = 0; y < h; y++) {
    for (uint32_t x = 0; x < w; x++) {
      if (gray) {
        px[y * stride + x] = (uint8_t)(item * 50u + y * 7u + x * 3u);
      }
      else {
        uint8_t * p = px + y * stride + x * 4u;
        p[0] = (uint8_t)(item * 60u + x * 9u);
        p[1] = (uint8_t)(y * 11u + item);
        p[2] = (uint8_t)(x * y + item * 13u);
        p[3] = 255u; // Opaque: libtiff's raster is premultiplied.
      }
    }
  }
  return r;
}

} // namespace

/**
 * A pyramid this codec writes, libtiff walks the same way: the same pages in
 * the main chain, the same levels in each page's SubIFDs, NewSubfileType 1 on
 * every level and 0 on every page, and the pixels of every directory.
 *
 * The round-trip test checks the writer against this library's reader; this
 * checks it against the reference reader of the format, through
 * TIFFSetSubDirectory, which is how a pyramid-aware libtiff caller reaches a
 * level.
 */
TEST(TiffOracle, PyramidsWeWriteLibtiffWalksAsPagesAndSubIfds) {
  if (!oracle_gate::reachable("libtiff")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  struct Mode {
    const char * name;
    uint8_t compression, predictor, big_endian, bigtiff;
  };
  const Mode modes[] = {
      {"stored", 0u, 0u, 0u, 0u},
      {"packbits", 1u, 0u, 0u, 0u},
      {"lzw-predictor", 2u, 2u, 0u, 0u},
      {"deflate-predictor", 3u, 2u, 0u, 0u},
      {"big-endian-lzw", 2u, 0u, 1u, 0u},
      {"bigtiff", 0u, 0u, 0u, GIMG_TIFF_BIG_FORCE},
      {"bigtiff-big-endian-deflate", 3u, 0u, 1u, GIMG_TIFF_BIG_FORCE},
  };
  struct Item {
    uint32_t w, h;
    bool level;
    size_t subject;
  };
  struct Shape {
    const char * name;
    bool gray;
    std::vector<Item> items;
    std::string levels;  ///< What libtiff must report.
    std::string subfile;
    /** Source item of each directory in libtiff's order (page, its levels). */
    std::vector<size_t> order;
  };
  const Shape shapes[] = {
      {"one-page", false, {{24, 16, false, 0}, {12, 8, true, 0}, {6, 4, true, 0}},
          "2", "p0:0:1/1", {0, 1, 2}},
      {"pages", true,
          {{20, 20, false, 0}, {10, 10, true, 0}, {15, 9, false, 0},
              {17, 5, false, 0}, {8, 3, true, 3}, {4, 2, true, 3}},
          "1,0,2", "p0:0:1,p1:0,p2:0:1/1", {0, 1, 2, 3, 4, 5}},
      {"level-after-another-page", false,
          {{16, 16, false, 0}, {9, 9, false, 0}, {8, 8, true, 0}},
          "1,0", "p0:0:1,p1:0", {0, 2, 1}},
  };

  const std::string written_dir = out_dir() + "/pyramids";
  {
    std::error_code ec;
    std::filesystem::remove_all(written_dir, ec);
    ASSERT_TRUE(std::filesystem::create_directories(written_dir, ec)) << written_dir;
  }
  std::vector<std::string> names;
  std::map<std::string, const Shape *> shape_of;
  std::map<std::string, std::vector<Image>> expected;
  for (const Shape & sh : shapes) {
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_create(&doc), GIMG_OK);
    ASSERT_EQ(gimg_doc_set_item_count(doc, sh.items.size()), GIMG_OK);
    std::vector<Image> want;
    for (size_t i = 0; i < sh.items.size(); i++) {
      GIMG_Raster * r = pyramid_raster(sh.items[i].w, sh.items[i].h, i, sh.gray);
      ASSERT_NE(r, nullptr);
      Image img;
      img.width = sh.items[i].w;
      img.height = sh.items[i].h;
      img.ok = true;
      const uint8_t * px = static_cast<const uint8_t *>(gimg_raster_pixels(r));
      const size_t stride = gimg_raster_stride_bytes(r);
      for (uint32_t y = 0; y < img.height; y++) {
        for (uint32_t x = 0; x < img.width; x++) {
          if (sh.gray) {
            const uint8_t g = px[y * stride + x];
            img.rgba.insert(img.rgba.end(), {g, g, g, 255u});
          }
          else {
            const uint8_t * p = px + y * stride + x * 4u;
            img.rgba.insert(img.rgba.end(), {p[0], p[1], p[2], p[3]});
          }
        }
      }
      want.push_back(img);
      ASSERT_EQ(GIMG_OK, gimg_item_set_raster(gimg_doc_item(doc, i), r));
      if (sh.items[i].level) {
        ASSERT_EQ(GIMG_OK, gimg_item_set_role(
            gimg_doc_item(doc, i), GIMG_ITEM_LEVEL, sh.items[i].subject));
      }
    }
    for (const Mode & m : modes) {
      GIMG_Save_Options opts = GIMG_SAVE_OPTIONS_INIT;
      opts.tiff_compression = m.compression;
      opts.tiff_predictor = m.predictor;
      opts.tiff_big_endian = m.big_endian;
      opts.tiff_bigtiff = m.bigtiff;
      opts.tiff_rows_per_strip = 3;
      GIMG_Stream * out = nullptr;
      ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
      ASSERT_EQ(gimg_doc_save(doc, out, "tiff", &opts, nullptr), GIMG_OK);
      const void * buf = nullptr;
      size_t size = 0;
      ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &buf, &size));
      const std::string name =
          std::string(sh.name) + "." + m.name + ".tif";
      std::ofstream f(written_dir + "/" + name, std::ios::binary);
      f.write((const char *)buf, (long)size);
      f.close();
      gimg_stream_destroy(out);
      names.push_back(name);
      shape_of[name] = &sh;
      expected[name] = want;
    }
    gimg_doc_destroy(doc);
  }

  const std::map<std::string, Tree> trees =
      ask_libtiff_tree(written_dir, names);
  long agreed = 0;
  for (const std::string & name : names) {
    SCOPED_TRACE(name);
    const auto found = trees.find(name);
    ASSERT_NE(found, trees.end()) << "libtiff said nothing about it";
    const Tree & t = found->second;
    ASSERT_TRUE(t.ok) << "libtiff stopped at " << t.at;
    const Shape & sh = *shape_of[name];
    EXPECT_EQ(t.levels, sh.levels);
    EXPECT_EQ(t.subfile, sh.subfile);
    // Directory k of libtiff's walk, as the file the dumper wrote for it.
    std::vector<std::string> raws;
    int page = -1;
    size_t level = 0;
    std::vector<int> counts;
    {
      size_t at = 0;
      while (at <= sh.levels.size()) {
        const size_t comma = sh.levels.find(',', at);
        counts.push_back(std::stoi(sh.levels.substr(at,
            comma == std::string::npos ? std::string::npos : comma - at)));
        if (comma == std::string::npos) { break; }
        at = comma + 1u;
      }
    }
    for (int c : counts) {
      page++;
      raws.push_back(name + ".p" + std::to_string(page));
      for (level = 0; level < (size_t)c; level++) {
        raws.push_back(
            name + ".p" + std::to_string(page) + ".l" + std::to_string(level));
      }
    }
    ASSERT_EQ(raws.size(), sh.order.size());
    bool all = true;
    for (size_t k = 0; k < raws.size(); k++) {
      const Image got = reference_pixels(raws[k]);
      const Image & want = expected[name][sh.order[k]];
      ASSERT_TRUE(got.ok) << raws[k];
      EXPECT_EQ(got.width, want.width) << raws[k];
      EXPECT_EQ(got.height, want.height) << raws[k];
      EXPECT_TRUE(got.rgba == want.rgba) << raws[k] << ": pixels differ";
      all = all && got.width == want.width && got.height == want.height &&
          got.rgba == want.rgba;
    }
    if (all && t.levels == sh.levels && t.subfile == sh.subfile) {
      agreed++;
    }
  }
  std::printf("  wrote %zu pyramids: libtiff walked %ld the same way\n",
      names.size(), agreed);
  EXPECT_EQ(agreed, (long)names.size());
}

namespace {

std::vector<uint8_t> slurp_file(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>(
      (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/** @p file (classic TIFF) with its first directory copied to the end, each
 * tag of @p set given that one SHORT value (added when absent), and the
 * header pointed at the copy, whose chain ends there. Everything the
 * directory points at stays where it was, so the strips are the same bytes:
 * one file's Predictor or Compression changed and nothing else. */
std::vector<uint8_t> retagged(const std::vector<uint8_t> & file,
    const std::map<uint16_t, uint16_t> & set) {
  const bool be = file.size() >= 8u && file[0] == 'M';
  auto u16 = [&](size_t at) {
    return be ? (unsigned)((file[at] << 8) | file[at + 1u])
              : (unsigned)((file[at + 1u] << 8) | file[at]);
  };
  auto u32 = [&](size_t at) {
    return be ? ((size_t)u16(at) << 16) | u16(at + 2u)
              : ((size_t)u16(at + 2u) << 16) | u16(at);
  };
  if (file.size() < 8u || u16(2) != 42u) { return {}; }
  const size_t ifd = u32(4);
  const size_t n = u16(ifd);
  std::map<uint16_t, std::vector<uint8_t>> ents;
  for (size_t i = 0; i < n; i++) {
    const size_t at = ifd + 2u + (12u * i);
    ents[(uint16_t)u16(at)].assign(file.begin() + (std::ptrdiff_t)at,
        file.begin() + (std::ptrdiff_t)(at + 12u));
  }
  for (const auto & kv : set) {
    // Tag, type SHORT, count 1 (a LONG), the value left-justified.
    const uint16_t t = kv.first, v = kv.second;
    ents[t] = be ? std::vector<uint8_t>{(uint8_t)(t >> 8), (uint8_t)t, 0u, 3u,
                       0u, 0u, 0u, 1u, (uint8_t)(v >> 8), (uint8_t)v, 0u, 0u}
                 : std::vector<uint8_t>{(uint8_t)t, (uint8_t)(t >> 8), 3u, 0u,
                       1u, 0u, 0u, 0u, (uint8_t)v, (uint8_t)(v >> 8), 0u, 0u};
  }
  std::vector<uint8_t> out = file;
  if (out.size() & 1u) { out.push_back(0); }
  const size_t at = out.size();
  const size_t count = ents.size();
  out.push_back(be ? (uint8_t)(count >> 8) : (uint8_t)count);
  out.push_back(be ? (uint8_t)count : (uint8_t)(count >> 8));
  for (const auto & kv : ents) {  // A map is in tag order, as section 2 asks.
    out.insert(out.end(), kv.second.begin(), kv.second.end());
  }
  out.insert(out.end(), 4u, 0u);
  for (unsigned k = 0; k < 4u; k++) {
    out[4u + k] = (uint8_t)(at >> (be ? 8u * (3u - k) : 8u * k));
  }
  return out;
}

/** This library's reading of a file, as raster bytes, so that float pages
 * compare too, and whether its load warned about tag 317. */
struct Raw {
  bool ok = false;
  GIMG_Result result = GIMG_ERR_INTERNAL;
  size_t predictor_warnings = 0;
  size_t other_diagnostics = 0;
  std::vector<uint8_t> bytes;
};

Raw ours_raw(const std::vector<uint8_t> & file) {
  Raw out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    return out;
  }
  GIMG_Diagnostics ld = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  out.result = gimg_doc_load(s, nullptr, &ld, &doc);
  for (size_t i = 0; i < ld.count; i++) {
    if (ld.items[i].chunk_or_tag_id == 317u &&
        ld.items[i].severity == GIMG_DIAG_WARNING) {
      out.predictor_warnings++;
    }
    else {
      out.other_diagnostics++;
    }
  }
  GIMG_Raster * r = nullptr;
  if (out.result == GIMG_OK) {
    out.result = gimg_item_decode(gimg_doc_item(doc, 0), nullptr, &r);
  }
  if (out.result == GIMG_OK && r) {
    const size_t row = (size_t)gimg_raster_width(r) *
        gimg_raster_bytes_per_pixel(gimg_raster_format(r));
    const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(r);
    for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
      const uint8_t * at = p + ((size_t)y * gimg_raster_stride_bytes(r));
      out.bytes.insert(out.bytes.end(), at, at + row);
    }
    out.ok = true;
  }
  gimg_raster_destroy(r);
  gimg_diagnostics_destroy(&ld);
  if (doc) { gimg_doc_destroy(doc); }
  gimg_stream_destroy(s);
  return out;
}

} // namespace

/**
 * What a Predictor means, under every compression this codec reads, is what
 * libtiff reads it to mean.
 *
 * TIFF 6.0 section 14 says only that the field is "Currently ... used only
 * with LZW". So the reading is measured: one file of each compression - the
 * three CCITT codings libtiff wrote, both JPEGs, ThunderScan, PackBits, the
 * SGILog pair, LZW, Deflate under both its numbers, and none - is given
 * Predictor 2 and Predictor 3 by rewriting its directory, the strips left as
 * they are, and libtiff's RGBA of each is compared with its RGBA of the same
 * file at Predictor 1. libtiff ignores the tag (the pictures are the same),
 * undoes it (they differ), or refuses the file; this library must do the same
 * thing, and where it ignores the tag it reports nothing: there the field has
 * no effect, so the file is a valid one (until 2026-11-30 one load warning
 * said so, as damage).
 * Where both undo it, the two pictures must agree.
 *
 * The set libtiff applies it under is also asserted: LZW and Deflate. Should
 * a later libtiff apply it elsewhere, this names the compression rather than
 * leaving the codec's set (gimg_tiff_predictor_applies) silently behind.
 */
TEST(TiffOracle, APredictorMeansWhatLibtiffReadsItToMeanUnderEveryCompression) {
  if (!oracle_gate::reachable("libtiff")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  struct Source {
    const char * key;
    std::string path;
    uint16_t compression;  ///< Set on the copy too when not the file's own.
    bool applies;          ///< What libtiff was measured to do.
  };
  const std::string logluv = data_dir() + "/../tiff-logluv";
  const Source sources[] = {
      {"c1-gray8", data_dir() + "/tiff_16x8_none.tif", 0, false},
      {"c1-rgb8", corpus_dir() + "/pc260001.tif", 0, false},
      {"c2-mh", fax_dir() + "/fax_rle_msb.tif", 0, false},
      {"c3-g3", fax_dir() + "/fax_g3_2d_msb.tif", 0, false},
      {"c4-g4", fax_dir() + "/fax_g4_msb.tif", 0, false},
      {"c5-lzw-gray8", data_dir() + "/tiff_16x8_lzw.tif", 0, true},
      {"c5-lzw-rgb8", corpus_dir() + "/quad-lzw.tif", 0, true},
      {"c6-ojpeg", data_dir() + "/tiff_ojpeg_gray.tif", 0, false},
      {"c6-ojpeg-ycbcr", corpus_dir() + "/smallliz.tif", 0, false},
      {"c7-jpeg", data_dir() + "/tiff_jpeg_gray.tif", 0, false},
      {"c7-jpeg-ycbcr", corpus_dir() + "/quad-jpeg.tif", 0, false},
      {"c8-deflate-gray8", data_dir() + "/tiff_16x8_deflate.tif", 0, true},
      {"c8-deflate-gray16", corpus_dir() + "/ladoga.tif", 0, true},
      {"c32946-deflate-gray8", data_dir() + "/tiff_16x8_deflate.tif", 32946, true},
      {"c32773-packbits-gray8", data_dir() + "/tiff_16x8_packbits.tif", 0, false},
      {"c32773-packbits-palette", corpus_dir() + "/jello.tif", 0, false},
      {"c32809-thunderscan", data_dir() + "/tiff_thunderscan.tif", 0, false},
      {"c34676-sgilog-l16", logluv + "/logluv_l16_le_strips.tif", 0, false},
      {"c34676-sgilog-luv32", logluv + "/logluv_luv32_le_strips.tif", 0, false},
      {"c34677-sgilog24", logluv + "/logluv_luv24_le_strips.tif", 0, false},
  };
  const std::string dir = out_dir() + "/predictor";
  {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    ASSERT_TRUE(std::filesystem::create_directories(dir, ec)) << dir;
  }
  std::vector<std::string> names;
  std::map<std::string, std::vector<uint8_t>> files;
  for (const Source & src : sources) {
    const std::vector<uint8_t> bytes = slurp_file(src.path);
    ASSERT_FALSE(bytes.empty()) << src.path;
    for (uint16_t pred : {1u, 2u, 3u}) {
      std::map<uint16_t, uint16_t> set = {{317u, pred}};
      if (src.compression) { set[259u] = src.compression; }
      const std::vector<uint8_t> f = retagged(bytes, set);
      ASSERT_FALSE(f.empty()) << src.path;
      const std::string name =
          std::string(src.key) + ".p" + std::to_string(pred) + ".tif";
      std::ofstream o(dir + "/" + name, std::ios::binary);
      o.write((const char *)f.data(), (long)f.size());
      o.close();
      names.push_back(name);
      files[name] = f;
    }
  }
  const std::map<std::string, Reference> refs = ask_libtiff(dir, names);
  long compared = 0;
  for (const Source & src : sources) {
    SCOPED_TRACE(src.key);
    const std::string p1 = std::string(src.key) + ".p1.tif";
    ASSERT_TRUE(refs.count(p1) && refs.at(p1).ok)
        << "libtiff does not read the Predictor 1 copy, so it says nothing "
           "about the predictor";
    const Image theirs1 = reference_pixels(p1);
    ASSERT_TRUE(theirs1.ok);
    const Raw mine1 = ours_raw(files[p1]);
    ASSERT_TRUE(mine1.ok) << gimg_result_string(mine1.result);
    EXPECT_EQ(mine1.predictor_warnings, 0u);
    for (uint16_t pred : {2u, 3u}) {
      SCOPED_TRACE("Predictor " + std::to_string(pred));
      const std::string pn =
          std::string(src.key) + ".p" + std::to_string(pred) + ".tif";
      ASSERT_TRUE(refs.count(pn)) << "libtiff gave no answer";
      const bool they_read = refs.at(pn).ok;
      const Image theirs = reference_pixels(pn);
      const bool they_ignored =
          they_read && theirs.ok && theirs.rgba == theirs1.rgba;
      const Raw mine = ours_raw(files[pn]);
      const bool i_ignored = mine.ok && mine.bytes == mine1.bytes;
      // libtiff, as measured: the predictor is undone (2) or refused (3, on
      // integer samples) under LZW and Deflate, and ignored everywhere else.
      if (src.applies) {
        EXPECT_FALSE(they_ignored) << "libtiff ignored it";
        EXPECT_EQ(they_read, pred == 2u) << "libtiff's refusal";
      }
      else {
        EXPECT_TRUE(they_ignored) << "libtiff did not ignore it";
      }
      // This library: the same thing, and never a warning about the tag:
      // where it ignores it the field has no effect.
      EXPECT_EQ(mine.ok, they_read) << gimg_result_string(mine.result);
      EXPECT_EQ(i_ignored, they_ignored);
      EXPECT_EQ(mine.predictor_warnings, 0u);
      if (mine.ok) {
        // Nothing else to say about the file than at Predictor 1.
        EXPECT_EQ(mine.other_diagnostics, mine1.other_diagnostics);
      }
      else {
        // A refusal, which names itself in an error of its own: Technical
        // Note 3's floating-point predictor on integer samples contradicts
        // the SampleFormat, which is damage (UNSUPPORTED until 2026-11-30).
        EXPECT_EQ(mine.result, GIMG_ERR_CORRUPT);
      }
      if (they_read && !they_ignored && mine.ok) {
        // Both undid it: the same picture. ours() narrows as libtiff does.
        const Image mine_rgba = ours(dir, pn);
        ASSERT_TRUE(mine_rgba.ok);
        EXPECT_TRUE(mine_rgba.rgba == theirs.rgba) << "the undone pictures differ";
      }
      compared++;
    }
  }
  std::printf("  %ld predictor copies compared over %zu compressions' files\n",
      compared, sizeof(sources) / sizeof(sources[0]));
  EXPECT_EQ(compared, (long)(2u * (sizeof(sources) / sizeof(sources[0]))));
}

namespace {

/** A classic little-endian TIFF of one directory: @p ents (tag, type 3 or 4,
 * values) and @p blocks, whose offsets and byte counts go under
 * @p offsets_tag and @p counts_tag. */
std::vector<uint8_t> tiff_of(
    std::vector<std::pair<uint16_t, std::vector<uint32_t>>> ents,
    const std::vector<std::vector<uint8_t>> & blocks, uint16_t offsets_tag,
    uint16_t counts_tag) {
  std::vector<uint8_t> data;
  std::vector<uint32_t> offs, counts;
  for (const std::vector<uint8_t> & b : blocks) {
    offs.push_back(8u + (uint32_t)data.size());
    counts.push_back((uint32_t)b.size());
    data.insert(data.end(), b.begin(), b.end());
    if (data.size() & 1u) { data.push_back(0); }
  }
  ents.push_back({offsets_tag, offs});
  ents.push_back({counts_tag, counts});
  std::sort(ents.begin(), ents.end());
  // SHORT for the tags that take one here, LONG for the rest.
  auto is_short = [](uint16_t t) {
    return t == 258 || t == 259 || t == 262 || t == 277 || t == 284 ||
        t == 530;
  };
  auto le = [](std::vector<uint8_t> & b, uint32_t v, int n) {
    for (int i = 0; i < n; i++) { b.push_back((uint8_t)(v >> (8 * i))); }
  };
  std::vector<uint8_t> pool;
  std::vector<uint32_t> where(ents.size(), 0u);
  const uint32_t pool_at = 8u + (uint32_t)data.size();
  for (size_t i = 0; i < ents.size(); i++) {
    const int n = is_short(ents[i].first) ? 2 : 4;
    if (ents[i].second.size() * (size_t)n > 4u) {
      where[i] = pool_at + (uint32_t)pool.size();
      for (uint32_t v : ents[i].second) { le(pool, v, n); }
    }
  }
  std::vector<uint8_t> f = {'I', 'I', 42, 0};
  le(f, pool_at + (uint32_t)pool.size(), 4);
  f.insert(f.end(), data.begin(), data.end());
  f.insert(f.end(), pool.begin(), pool.end());
  le(f, (uint32_t)ents.size(), 2);
  for (size_t i = 0; i < ents.size(); i++) {
    const bool sh = is_short(ents[i].first);
    le(f, ents[i].first, 2);
    le(f, sh ? 3u : 4u, 2);
    le(f, (uint32_t)ents[i].second.size(), 4);
    if (where[i]) {
      le(f, where[i], 4);
    } else {
      std::vector<uint8_t> v;
      for (uint32_t x : ents[i].second) { le(v, x, sh ? 2 : 4); }
      v.resize(4, 0);
      f.insert(f.end(), v.begin(), v.end());
    }
  }
  le(f, 0, 4);
  return f;
}

/** What this library's default load says, as (tag, severity) pairs. */
std::vector<std::pair<uint32_t, int>> load_said(const std::vector<uint8_t> & file) {
  std::vector<std::pair<uint32_t, int>> out;
  GIMG_Stream * s = nullptr;
  if (gimg_stream_create_memory(file.data(), file.size(), &s) != GIMG_OK) {
    return out;
  }
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Doc * doc = nullptr;
  (void)gimg_doc_load(s, nullptr, &d, &doc);
  for (size_t i = 0; i < d.count; i++) {
    out.push_back({d.items[i].chunk_or_tag_id, (int)d.items[i].severity});
  }
  gimg_diagnostics_destroy(&d);
  if (doc) { gimg_doc_destroy(doc); }
  gimg_stream_destroy(s);
  return out;
}

} // namespace

/**
 * Tile sizes TIFF 6.0 section 15 does not allow (multiples of 16), and
 * YCbCr subsampled taller than wide, which section 21 does not allow: this
 * library reads each as stored, with one load warning, and a strict load
 * refuses it (test_tiff_photometric_spec.cpp). Here the reading is held to
 * libtiff's, measured as a black box: libtiff 4.7.0 reads every tile size
 * ("Nonstandard tile width ..., convert file" is only its warning) and 1x2
 * YCbCr exactly as this library does, and refuses 1x4 and 2x4 outright,
 * which is no other reading. The sizes the sections allow are the controls,
 * and read in silence. Should a later libtiff read 1x4 or 2x4, this says so
 * rather than leaving the pictures uncompared.
 */
TEST(TiffOracle, TileSizesSectionFifteenDoesNotAllowReadAsLibtiffReadsThem) {
  if (!oracle_gate::reachable("libtiff")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  struct File {
    std::string name;
    std::vector<uint8_t> bytes;
    uint32_t warned_tag;   ///< 0 for a file the sections allow.
    bool libtiff_reads;    ///< As measured.
  };
  std::vector<File> files;
  const uint32_t w = 20, h = 20;
  const std::pair<uint32_t, uint32_t> tiles[] = {{16, 16}, {32, 16}, {16, 32},
      {8, 8}, {16, 8}, {8, 16}, {24, 24}, {20, 20}, {12, 20}, {4, 4}, {1, 1}};
  for (const auto & t : tiles) {
    std::vector<std::vector<uint8_t>> blocks;
    for (uint32_t ty = 0; ty < h; ty += t.second) {
      for (uint32_t tx = 0; tx < w; tx += t.first) {
        std::vector<uint8_t> b(t.first * t.second, 0u);
        for (uint32_t y = 0; y < t.second && ty + y < h; y++) {
          for (uint32_t x = 0; x < t.first && tx + x < w; x++) {
            b[y * t.first + x] = (uint8_t)((7u * (tx + x) + 13u * (ty + y)) % 251u);
          }
        }
        blocks.push_back(b);
      }
    }
    const bool allowed = t.first % 16u == 0u && t.second % 16u == 0u;
    files.push_back({"b2-tile-" + std::to_string(t.first) + "x" +
            std::to_string(t.second) + ".tif",
        tiff_of({{256, {w}}, {257, {h}}, {258, {8}}, {259, {1}}, {262, {1}},
                    {277, {1}}, {284, {1}}, {322, {t.first}}, {323, {t.second}}},
            blocks, 324, 325),
        allowed ? 0u : (t.first % 16u ? 322u : 323u), true});
  }
  // A subsampling of 3, which section 21 does not define, is read with the
  // section's data units and a warning (tag 530); libtiff refuses every one
  // when it opens the file, as measured (2026-11-30), so it is no other
  // reading. Those pictures are 12 square, whole units at 3 and at 4.
  const std::pair<uint32_t, uint32_t> subs[] = {{1, 1}, {2, 1}, {2, 2},
      {4, 2}, {1, 2}, {1, 4}, {2, 4}, {3, 1}, {3, 3}, {3, 2}, {4, 3}};
  // Two pictures a subsampling: every luma sample a different value with
  // neutral chroma, so each pixel names the sample it was given; and neutral
  // luma with each unit's Cb its own, so each pixel names its unit.
  for (const auto & sub : subs) {
    for (const bool luma : {true, false}) {
      const uint32_t hs = sub.first, vs = sub.second;
      const bool three = hs == 3u || vs == 3u;
      const uint32_t n = three ? 12u : 8u;
      std::vector<uint8_t> strip;
      uint32_t k = 1;
      for (uint32_t u = 0; u < (n / hs) * (n / vs); u++) {
        for (uint32_t i = 0; i < hs * vs; i++) {
          strip.push_back(luma ? (uint8_t)k : 128u);
          k = k % 254u + 1u;
        }
        strip.push_back(luma ? 128u : (uint8_t)(u * 7u % 254u + 1u));
        strip.push_back(128u);
      }
      files.push_back({"b2-ycc-" + std::to_string(hs) + "x" +
              std::to_string(vs) + (luma ? "-luma" : "-chroma") + ".tif",
          tiff_of({{256, {n}}, {257, {n}}, {258, {8, 8, 8}}, {259, {1}},
                      {262, {6}}, {277, {3}}, {278, {n}}, {284, {1}},
                      {530, {hs, vs}}},
              {strip}, 273, 279),
          vs > hs || three ? 530u : 0u,
          !three && (vs <= hs || hs * vs == 2u)});
    }
  }
  const std::string dir = out_dir() + "/batchb2";
  {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    ASSERT_TRUE(std::filesystem::create_directories(dir, ec)) << dir;
  }
  std::vector<std::string> names;
  for (const File & f : files) {
    std::ofstream o(dir + "/" + f.name, std::ios::binary);
    o.write((const char *)f.bytes.data(), (long)f.bytes.size());
    names.push_back(f.name);
  }
  const std::map<std::string, Reference> refs = ask_libtiff(dir, names);
  size_t compared = 0, refused = 0;
  for (const File & f : files) {
    SCOPED_TRACE(f.name);
    ASSERT_TRUE(refs.count(f.name)) << "libtiff gave no answer";
    EXPECT_EQ(refs.at(f.name).ok, f.libtiff_reads) << "libtiff, as measured";
    const Image mine = ours(dir, f.name);
    ASSERT_TRUE(mine.ok) << "this library reads every one";
    const std::vector<std::pair<uint32_t, int>> said = load_said(f.bytes);
    if (f.warned_tag) {
      ASSERT_EQ(said.size(), 1u);
      EXPECT_EQ(said[0].first, f.warned_tag);
      EXPECT_EQ(said[0].second, (int)GIMG_DIAG_WARNING);
    } else {
      EXPECT_TRUE(said.empty());
    }
    if (!refs.at(f.name).ok) {
      refused++;
      continue;
    }
    const Image theirs = reference_pixels(f.name);
    ASSERT_TRUE(theirs.ok);
    EXPECT_TRUE(mine.rgba == theirs.rgba) << "the pictures differ";
    compared++;
  }
  std::printf("  %zu files compared with libtiff, %zu it refuses\n", compared,
      refused);
  EXPECT_EQ(compared + refused, files.size());
  EXPECT_EQ(refused, 12u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
