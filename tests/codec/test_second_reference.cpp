/**
 * @file
 *
 * Every format this library decodes, read by a second decoder whose code is
 * independent of the first reference that format is compared with.
 *
 * The first references are in the image tools/oracle/containers/IMAGES calls
 * ghoti-image-oracle-refs, and counted by implementation rather than by name
 * they are one per format: libjpeg-turbo for JPEG (Pillow and the dumpers both
 * reach it), libtiff for TIFF (ImageMagick reads TIFF through it), libwebp for
 * WebP (Pillow, ImageMagick and GdkPixbuf all wrap it), giflib for GIF. A
 * misreading this library shares with that one implementation is invisible to
 * every comparison against it. PNG decode had no reference at run time at all.
 *
 * The second references are two programs in their own image,
 * ghoti-image-oracle-second, built from tools/oracle/containers/second-refs:
 *
 *   goimage   Go's image/jpeg and image/png and golang.org/x/image/tiff
 *   imagers   the image-rs decoders: image's own BMP and ICO readers, the gif
 *             and png crates (frames composited by image), image-webp,
 *             jpeg-decoder, and the tiff crate
 *
 * None of them links libjpeg, libpng, zlib, libtiff, giflib or libwebp. They
 * are black boxes: what they decode a file to is compared, and nothing of how
 * is read.
 *
 * **A disagreement is not a verdict.** Each one the sweeps find is listed in
 * tests/data/second-reference-allow.tsv with the side the specification says
 * is right - this library, the reference, or neither because the
 * specification leaves it open - and the reason. A sweep fails on any
 * disagreement that file does not list, on a listed one that grows past its
 * bound, and on a listed one that no longer happens, so the list cannot keep
 * excusing something that has gone away. The reference's refusals (its gaps)
 * and the files it reads that this library refuses (its extras) are listed
 * the same way, keyed on the reference's own error text where it has one, so
 * an entry cannot absorb a refusal for a different reason.
 *
 * **What "the same" means is a contract, not a tolerance.** Lossless formats
 * agree to the sample. A pixel whose alpha is zero on both sides agrees
 * whatever its colour, because under straight alpha a fully transparent pixel
 * has no colour to compare. A reference that hands back
 * premultiplied samples is compared with this library's straight samples
 * premultiplied, as test_tiff_oracle.cpp does for libtiff, with one step of
 * rounding allowed for the division neither side states. JPEG's DCT
 * processes are compared with a bound derived below from what T.81 leaves to
 * the decoder, and never with a bound measured from the files. A bound per
 * sample lets every sample sit at it, so those sweeps also cap how many
 * samples of a file may (jpeg_crowding(), derived from IEEE 1180's accuracy
 * for an inverse DCT); a file over the cap is a disagreement like any other.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#ifndef _WIN32
#include <fnmatch.h>  // only to hold pattern_matches() to it, in a test below
#endif
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <sys/stat.h>
#include <vector>

#include "../oracle_gate.h"

ORACLE_SENTINEL(SecondReference, goimage)
ORACLE_SENTINEL(SecondReference, imagers)

namespace {

/** The repository, from the data root `make test` compiles in. */
std::string repo() {
  return std::string(GIMG_TEST_DATA_ROOT) + "/../..";
}

std::string out_root() {
  return std::string(GIMG_TEST_DATA_ROOT) + "/../out/second-ref";
}

bool has_suffix(const std::string & s, const char * suf) {
  const size_t n = std::strlen(suf);
  if (s.size() < n) { return false; }
  for (size_t i = 0; i < n; i++) {
    char c = s[s.size() - n + i];
    if (c >= 'A' && c <= 'Z') { c = (char)(c - 'A' + 'a'); }
    if (c != suf[i]) { return false; }
  }
  return true;
}

bool is_dir(const std::string & p) {
  struct stat st;
  return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

/** Every file under `dir` (relative to the repository) with one of `exts`,
 * recursing when asked, named relative to the repository. */
void collect(const std::string & rel, const std::vector<const char *> & exts,
    bool recurse, std::vector<std::string> * out) {
  DIR * d = opendir((repo() + "/" + rel).c_str());
  if (!d) { return; }
  std::vector<std::string> names;
  while (struct dirent * e = readdir(d)) {
    const std::string n = e->d_name;
    if (n == "." || n == ".." || n == ".git") { continue; }
    names.push_back(n);
  }
  closedir(d);
  std::sort(names.begin(), names.end());
  for (const std::string & n : names) {
    const std::string r = rel + "/" + n;
    if (is_dir(repo() + "/" + r)) {
      if (recurse) { collect(r, exts, true, out); }
      continue;
    }
    for (const char * x : exts) {
      if (has_suffix(n, x)) {
        out->push_back(r);
        break;
      }
    }
  }
}

/** One frame, four samples a pixel, at the depth it was decoded at. */
struct Frame {
  uint32_t width = 0;
  uint32_t height = 0;
  /** "rgba" (straight), "rgba-premul", "cmyk" (0 is no ink) or "cmyk-raw"
   * and "gray16-raw" (as the reference handed them over; see below). */
  std::string model;
  int bits = 8; ///< 8 or 16: the range of every value in `v`.
  /** This library's raster was grayscale: set from its format, never from
   * the samples, so that a changed sample does not change the bound. */
  bool gray = false;
  /** A JPEG frame whose Adobe APP14 transform is 2: its C, M and Y went
   * through the YCC conversion, which the bound has to allow for. */
  bool ycck = false;
  /** A JPEG lossless frame (SOF3, 7, 11, 15): no transform, so no bound. */
  bool lossless = false;
  std::vector<uint16_t> v;
};

/** What one side made of one file. */
struct Reading {
  bool ok = false;
  std::string what;   ///< The decoder's own description, or the refusal.
  std::vector<Frame> frames;
  /** The Exif/TIFF orientation this library applied to every frame (1-8;
   * 0 for none stated), because gimg_item_decode() returns the picture as it
   * is to be shown. The references hand back the stored rows, so the sweep
   * turns theirs the same way before comparing: a change of frame, applied
   * to every pixel by the table in CIPA DC-008 4.6.4 A, not a tolerance. */
  int orientation = 0;
};

/** Read one file whole. */
std::vector<uint8_t> slurp(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>(
      (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/** A raster of this library's as a Frame, or a reason it is not one. */
bool to_frame(const GIMG_Raster * raster, Frame * out, std::string * why) {
  const GIMG_Pixel_Format * fmt = gimg_raster_format(raster);
  if (!fmt) { *why = "no format"; return false; }
  if (fmt->channel_type != GIMG_CHANNEL_UNORM) {
    *why = "samples are not unsigned normalized integers";
    return false;
  }
  if (fmt->layout != GIMG_LAYOUT_INTERLEAVED) {
    *why = "planar layout";
    return false;
  }
  const unsigned bits = fmt->bits_per_channel[0];
  const unsigned n = fmt->channel_count;
  for (unsigned c = 1; c < n && c < 8u; c++) {
    if (fmt->bits_per_channel[c] != bits) {
      *why = "channels of different depths";
      return false;
    }
  }
  if (bits != 8u && bits != 12u && bits != 16u) {
    *why = "a depth of " + std::to_string(bits) + " bits";
    return false;
  }
  const bool gray = fmt->channel_model == GIMG_CHANNEL_GRAY && (n == 1u || n == 2u);
  const bool rgb = fmt->channel_model == GIMG_CHANNEL_RGB && n == 3u;
  const bool rgba = fmt->channel_model == GIMG_CHANNEL_RGBA && n == 4u;
  const bool cmyk = fmt->channel_model == GIMG_CHANNEL_CMYK && n == 4u;
  if (!gray && !rgb && !rgba && !cmyk) {
    *why = "channel model " + std::to_string((int)fmt->channel_model) +
        " with " + std::to_string(n) + " channels";
    return false;
  }
  out->width = gimg_raster_width(raster);
  out->height = gimg_raster_height(raster);
  out->bits = bits == 8u ? 8 : 16;
  out->gray = gray;
  out->model = cmyk ? "cmyk"
      : (rgba && fmt->alpha_form == GIMG_ALPHA_PREMULTIPLIED) ? "rgba-premul"
      : "rgba";
  // "cmyk" here means 0 is no ink, which is how image.CMYK holds it. This
  // library's raster says which it holds (GCOL_Color_Info.cmyk_polarity);
  // a JPEG's is the Adobe one, 0 is full ink, and is turned over. A raster
  // that does not say is not compared, rather than guessed at.
  bool invert = false;
  if (cmyk) {
    const GCOL_Color_Info * ci = gimg_raster_color_info_const(raster);
    const GCOL_CMYK_Polarity pol = ci ? ci->cmyk_polarity : GCOL_CMYK_POLARITY_UNKNOWN;
    if (pol == GCOL_CMYK_POLARITY_UNKNOWN) {
      *why = "CMYK of unstated polarity";
      return false;
    }
    invert = pol == GCOL_CMYK_POLARITY_INK;
  }
  const uint16_t full = bits == 8u ? 255u : 65535u;
  const size_t stride = gimg_raster_stride_bytes(raster);
  const size_t bpp = gimg_raster_bytes_per_pixel(fmt);
  const uint8_t * p = (const uint8_t *)gimg_raster_pixels_const(raster);
  out->v.assign((size_t)out->width * out->height * 4u, 0);
  for (uint32_t y = 0; y < out->height; y++) {
    for (uint32_t x = 0; x < out->width; x++) {
      const uint8_t * s = p + (size_t)y * stride + (size_t)x * bpp;
      uint16_t in[4] = {0, 0, 0, 0};
      for (unsigned c = 0; c < n; c++) {
        if (bits == 8u) {
          in[c] = s[c];
        } else {
          uint16_t w;
          std::memcpy(&w, s + 2u * c, 2);
          // A 12-bit sample is 0..4095 (raster.h); restated at 16 bits the
          // way every 16-bit reader would hold it.
          in[c] = bits == 12u
              ? (uint16_t)(((uint32_t)w * 65535u + 2047u) / 4095u)
              : w;
        }
      }
      uint16_t * d = &out->v[((size_t)y * out->width + x) * 4u];
      if (gray) {
        d[0] = d[1] = d[2] = in[0];
        d[3] = n == 2u ? in[1] : full;
      } else if (rgb) {
        d[0] = in[0]; d[1] = in[1]; d[2] = in[2]; d[3] = full;
      } else {
        d[0] = in[0]; d[1] = in[1]; d[2] = in[2]; d[3] = in[3];
      }
      if (invert) {
        for (unsigned c = 0; c < 4u; c++) { d[c] = (uint16_t)(full - d[c]); }
      }
    }
  }
  return true;
}

/** Turn a stored frame the way Exif/TIFF orientation `o` says it is shown
 * (CIPA DC-008 4.6.4 A, the table TIFF 6.0's Orientation also gives). */
Frame orient(const Frame & f, int o) {
  if (o < 2 || o > 8) { return f; }
  const bool swap = o >= 5;
  Frame out = f;
  out.width = swap ? f.height : f.width;
  out.height = swap ? f.width : f.height;
  const uint32_t w = f.width, h = f.height;
  for (uint32_t y = 0; y < out.height; y++) {
    for (uint32_t x = 0; x < out.width; x++) {
      uint32_t sx = x, sy = y;
      switch (o) {
      case 2: sx = w - 1u - x; sy = y; break;
      case 3: sx = w - 1u - x; sy = h - 1u - y; break;
      case 4: sx = x; sy = h - 1u - y; break;
      case 5: sx = y; sy = x; break;
      case 6: sx = y; sy = h - 1u - x; break;
      case 7: sx = w - 1u - y; sy = h - 1u - x; break;
      case 8: sx = w - 1u - y; sy = x; break;
      }
      for (unsigned c = 0; c < 4u; c++) {
        out.v[((size_t)y * out.width + x) * 4u + c] =
            f.v[((size_t)sy * w + sx) * 4u + c];
      }
    }
  }
  return out;
}

/** The Adobe APP14 transform flag of a JPEG (T.872 6.5.3), or -1 when the
 * file has no such segment before its first scan. */
int adobe_transform(const std::vector<uint8_t> & b) {
  size_t i = 2;
  while (i + 4u <= b.size()) {
    if (b[i] != 0xFFu) { return -1; }
    const uint8_t m = b[i + 1u];
    if (m == 0xFFu) { i++; continue; }
    if (m == 0xDAu || m == 0xD9u) { return -1; }
    const size_t len = ((size_t)b[i + 2u] << 8) | b[i + 3u];
    if (m == 0xEEu && len >= 14u && i + 2u + len <= b.size() &&
        std::memcmp(&b[i + 4u], "Adobe", 5) == 0) {
      return b[i + 4u + 11u];
    }
    i += 2u + len;
  }
  return -1;
}

/** The first frame header of a JPEG (T.81 B.2.2): its SOF marker and its
 * sample precision P, or 0 for both when there is none before the first scan. */
struct Sof {
  int marker = 0;
  int precision = 0;
};

Sof jpeg_sof(const std::vector<uint8_t> & b) {
  size_t i = 2;
  while (i + 5u <= b.size()) {
    if (b[i] != 0xFFu) { return Sof(); }
    const uint8_t m = b[i + 1u];
    if (m == 0xFFu) { i++; continue; }
    if (m == 0xDAu || m == 0xD9u) { return Sof(); }
    const size_t len = ((size_t)b[i + 2u] << 8) | b[i + 3u];
    if (m >= 0xC0u && m <= 0xCFu && m != 0xC4u && m != 0xC8u && m != 0xCCu) {
      Sof sof;
      sof.marker = m;
      sof.precision = b[i + 4u];
      return sof;
    }
    i += 2u + len;
  }
  return Sof();
}

/** Which items of a document a sweep compares. */
enum class Items {
  First,  ///< item 0 only: the reference reads one picture
  All,    ///< every item, one per reference frame (animations)
};

/** Everything this library makes of one file. */
Reading ours(const std::string & path, const GIMG_Decode_Options * opts,
    Items which) {
  Reading r;
  const std::vector<uint8_t> bytes = slurp(path);
  GIMG_Stream * s = nullptr;
  if (bytes.empty() ||
      gimg_stream_create_memory(bytes.data(), bytes.size(), &s) != GIMG_OK) {
    r.what = "could not read the file";
    return r;
  }
  GIMG_Doc * doc = nullptr;
  GIMG_Result res = gimg_doc_load(s, nullptr, nullptr, &doc);
  if (res != GIMG_OK || !doc) {
    r.what = std::string("load: ") + gimg_result_string(res);
    if (doc) { gimg_doc_destroy(doc); }
    gimg_stream_destroy(s);
    return r;
  }
  const size_t count = which == Items::First
      ? std::min<size_t>(1u, gimg_doc_item_count(doc))
      : gimg_doc_item_count(doc);
  r.ok = true;
  for (size_t i = 0; i < count && r.ok; i++) {
    GIMG_Raster * raster = nullptr;
    res = gimg_item_decode(gimg_doc_item(doc, i), opts, &raster);
    if (res != GIMG_OK || !raster) {
      r.ok = false;
      r.what = "decode item " + std::to_string(i) + ": " +
          gimg_result_string(res);
    } else {
      Frame f;
      std::string why;
      if (!to_frame(raster, &f, &why)) {
        r.ok = false;
        r.what = "item " + std::to_string(i) + " is not compared: " + why;
      } else {
        r.frames.push_back(std::move(f));
      }
    }
    if (raster) { gimg_raster_destroy(raster); }
  }
  if (r.ok) {
    r.what = std::to_string(gimg_doc_item_count(doc)) + " items";
    const GIMG_Meta_Common * meta = gimg_doc_meta_common(doc);
    const GIMG_Orientation o = meta ? gimg_meta_common_orientation(meta)
                                    : GIMG_ORIENTATION_UNKNOWN;
    r.orientation = (int)o;
    if (o != GIMG_ORIENTATION_UNKNOWN && o != GIMG_ORIENTATION_NORMAL) {
      r.what += ", orientation " + std::to_string((int)o) + " applied";
    }
  }
  gimg_doc_destroy(doc);
  gimg_stream_destroy(s);
  return r;
}

std::vector<std::string> split_tabs(const std::string & line) {
  std::vector<std::string> parts;
  size_t at = 0;
  for (;;) {
    const size_t tab = line.find('\t', at);
    parts.push_back(line.substr(at, tab == std::string::npos
                ? std::string::npos : tab - at));
    if (tab == std::string::npos) { break; }
    at = tab + 1u;
  }
  return parts;
}

/**
 * Ask one reference about every file, in one container run.
 *
 * The protocol is in tools/oracle/containers/second-refs/go/main.go. The last
 * line names how many paths the tool read, and anything short of the number
 * sent is a failure of the run rather than a smaller corpus: a reference
 * whose output was cut off would otherwise read as one that agreed about
 * fewer files.
 */
bool ask(const char * reference, const char * tool, const char * format,
    const std::string & tag, const std::vector<std::string> & files,
    std::vector<Reading> * out, std::string * why) {
  const std::string root = oracle_gate::repo_root();
  if (root.empty()) { *why = "no repository root"; return false; }
  const std::string dir = out_root() + "/" + tag;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  if (!std::filesystem::create_directories(dir, ec) || ec) {
    *why = "could not make " + dir;
    return false;
  }
  const std::string list = dir + ".list";
  {
    std::ofstream f(list, std::ios::binary);
    for (const std::string & n : files) { f << repo() << "/" << n << "\n"; }
  }
  const std::string answers = dir + ".answers";
  const std::string errors = dir + ".stderr";
  oracle_gate::Call call;
  call.reference = reference;
  call.scratch = {dir};
  call.argv = {std::string("/usr/local/bin/") + tool, format, dir};
  call.stdin_path = list;
  call.stdout_path = answers;
  call.stderr_path = errors;
  std::string unasked;
  const int status = oracle_gate::run(call, &unasked);
  if (status != 0) {
    const std::vector<uint8_t> err = slurp(errors);
    *why = std::string(reference) + " did not run (status " +
        std::to_string(status) + "): " +
        (status == -1 ? unasked : std::string(err.begin(), err.end()));
    return false;
  }
  out->assign(files.size(), Reading());
  std::ifstream f(answers);
  std::string line;
  long end = -1;
  while (std::getline(f, line)) {
    const std::vector<std::string> p = split_tabs(line);
    if (p.size() == 2u && p[0] == "end") {
      end = std::stol(p[1]);
      continue;
    }
    if (p.size() < 4u) {
      *why = "a line the protocol does not have: " + line;
      return false;
    }
    const size_t i = (size_t)std::stoul(p[1]);
    if (i >= files.size()) {
      *why = "an answer for a file that was not asked about: " + line;
      return false;
    }
    Reading & r = (*out)[i];
    if (p[0] == "file" && p[2] == "refused") {
      r.ok = false;
      r.what = p[3];
    } else if (p[0] == "file" && p[2] == "ok" && p.size() >= 5u) {
      r.ok = true;
      r.what = p[4];
    } else if (p[0] == "frame" && p.size() == 7u) {
      Frame fr;
      const size_t k = (size_t)std::stoul(p[2]);
      fr.width = (uint32_t)std::stoul(p[3]);
      fr.height = (uint32_t)std::stoul(p[4]);
      fr.model = p[5];
      fr.bits = std::stoi(p[6]);
      const std::vector<uint8_t> px = slurp(dir + "/" + p[1] + "." + p[2] + ".px");
      const size_t n = (size_t)fr.width * fr.height;
      // jpeg-decoder's samples come as it gave them: one, three or four a
      // pixel, and two bytes a sample above eight bits.
      const size_t per = fr.model == "gray-raw" ? 1u
          : fr.model == "rgb-raw" ? 3u : 4u;
      const size_t samples = n * per;
      const size_t want = samples * (fr.bits == 16 ? 2u : 1u);
      if (px.size() != want || k != r.frames.size()) {
        *why = "frame " + p[2] + " of " + files[i] + " is " +
            std::to_string(px.size()) + " bytes, not " + std::to_string(want);
        return false;
      }
      std::vector<uint16_t> in(samples);
      for (size_t j = 0; j < samples; j++) {
        // Two-byte samples are little-endian from both programs, jpeg-
        // decoder's included: measured, since read big-endian its samples
        // disagree with this library's on every file of more than eight bits
        // and read little-endian they agree. Its values are the frame's own
        // precision (0..2^P-1), which run_sweep() compares at that precision.
        in[j] = fr.bits != 16 ? px[j]
            : (uint16_t)(px[2u * j] | (px[2u * j + 1u] << 8));
      }
      if (per == 4u) {
        fr.v = std::move(in);
        if (fr.model == "cmyk-raw") {
          // jpeg-decoder's CMYK32 already holds 0 for no ink, as image.CMYK
          // does and as this library's are turned to: measured, since
          // complemented it disagrees with this library's on every CMYK and
          // YCCK file in the corpus by the whole range, and as it comes it
          // agrees with Go's.
          fr.model = "cmyk";
        }
      } else {
        const uint16_t full = fr.bits == 16 ? 65535u : 255u;
        fr.v.resize(n * 4u);
        for (size_t j = 0; j < n; j++) {
          for (unsigned c = 0; c < 3u; c++) {
            fr.v[4u * j + c] = in[per == 1u ? j : 3u * j + c];
          }
          fr.v[4u * j + 3u] = full;
        }
        if (fr.model != "rgba" && fr.model != "rgba-premul") { fr.model = "rgba"; }
      }
      r.frames.push_back(std::move(fr));
    } else {
      *why = "a line the protocol does not have: " + line;
      return false;
    }
  }
  if (end != (long)files.size()) {
    *why = std::string(reference) + " answered for " + std::to_string(end) +
        " of " + std::to_string(files.size()) + " files";
    return false;
  }
  return true;
}

/** How far apart two readings of one frame are. */
struct Diff {
  bool comparable = true;
  std::string why;          ///< When not comparable.
  int depth = 8;            ///< The depth the samples were compared at.
  unsigned max = 0;         ///< Largest difference, in units of `depth`.
  size_t over = 0;          ///< Samples further apart than the bound.
  size_t samples = 0;
  size_t saturated = 0;     ///< Excused as a saturated associated colour.
  size_t inexact = 0;       ///< Within the bound but not equal.
  uint32_t x = 0, y = 0;    ///< The first pixel past the bound.
  unsigned channel = 0;
  uint16_t mine[4] = {0, 0, 0, 0};    ///< That pixel, as compared.
  uint16_t theirs[4] = {0, 0, 0, 0};
  size_t frame = 0;                   ///< Which frame, of an animation.
  uint32_t max_x = 0, max_y = 0;      ///< Where the largest difference is.
  uint16_t max_mine[4] = {0, 0, 0, 0};
  uint16_t max_theirs[4] = {0, 0, 0, 0};
  /** Per channel: samples exactly at a non-zero bound, the most a sample may
   * be off and still agree. */
  size_t at_bound[4] = {0, 0, 0, 0};
  /** Pixels whose first three channels are all off by at least one in the
   * same direction: ours above theirs in every one ([1]), or below ([0]). */
  size_t common[2] = {0, 0};
  size_t pixels = 0;        ///< Pixels compared (not both transparent).
};

/** The bound on one channel's difference, in units of the compared depth. */
using Bound = unsigned (*)(const Frame & mine, const Frame & theirs,
    unsigned channel);

unsigned exact(const Frame &, const Frame &, unsigned) { return 0u; }

/**
 * How crowded against its bound one frame's comparison is: the worst of the
 * frame's families (see jpeg_crowding()), as a count beside the most that
 * family may hold.
 */
struct Crowding {
  bool over = false;        ///< Some family holds more than its ceiling.
  size_t count = 0;         ///< The worst family's count.
  size_t ceiling = 0;       ///< The most it may hold.
  size_t of = 0;            ///< Out of how many (samples or pixels).
  std::string family;       ///< Which: "gray", "ink N", "color".
  double share = 0.0;       ///< count / ceiling, the margin printed.
};

uint16_t narrow16(uint16_t v) {
  return (uint16_t)(((uint32_t)v * 255u + 32767u) / 65535u);
}

uint16_t premultiply(uint16_t c, uint16_t a, uint16_t full) {
  return (uint16_t)(((uint32_t)c * a + full / 2u) / full);
}

Diff compare(const Frame & mine, const Frame & theirs, Bound bound) {
  Diff d;
  if (mine.width != theirs.width || mine.height != theirs.height) {
    d.comparable = false;
    d.why = std::to_string(mine.width) + "x" + std::to_string(mine.height) +
        " against " + std::to_string(theirs.width) + "x" +
        std::to_string(theirs.height);
    return d;
  }
  const bool cmyk_a = mine.model.rfind("cmyk", 0) == 0;
  const bool cmyk_b = theirs.model.rfind("cmyk", 0) == 0;
  if (cmyk_b && !cmyk_a) {
    d.comparable = false;
    d.why = mine.model + " against " + theirs.model;
    return d;
  }
  // A reference that hands back RGB for a CMYK file has converted it, and no
  // conversion is the format's: TIFF 6.0 Section 16 describes ink amounts and
  // no colour, and neither TIFF nor JPEG names a profile-free CMYK to RGB.
  // Ours is put through the one conversion that assumes nothing about the
  // inks, R = (1 - C)(1 - K) and so on, with one step allowed for its
  // rounding; a reference that converts any other way is a listed
  // difference, not a hidden one.
  const bool via_rgb = cmyk_a && !cmyk_b;
  d.depth = std::min(mine.bits, theirs.bits);
  const bool premul = theirs.model == "rgba-premul" && mine.model == "rgba";
  const uint16_t full = d.depth == 8 ? 255u : 65535u;
  const size_t n = (size_t)mine.width * mine.height;
  for (size_t i = 0; i < n; i++) {
    uint16_t a[4], b[4];
    for (unsigned c = 0; c < 4u; c++) {
      a[c] = (mine.bits == 16 && d.depth == 8) ? narrow16(mine.v[4u * i + c])
                                               : mine.v[4u * i + c];
      b[c] = (theirs.bits == 16 && d.depth == 8) ? narrow16(theirs.v[4u * i + c])
                                                 : theirs.v[4u * i + c];
    }
    if (via_rgb) {
      const uint32_t k = full - a[3];
      for (unsigned c = 0; c < 3u; c++) {
        a[c] = (uint16_t)(((uint32_t)(full - a[c]) * k + full / 2u) / full);
      }
      a[3] = full;
    }
    if (!cmyk_a && a[3] == 0u && b[3] == 0u) {
      d.samples += 4u;
      continue;
    }
    d.pixels++;
    int sign_all[2] = {1, 1};
    uint16_t straight[4];
    std::memcpy(straight, a, sizeof a);
    if (premul) {
      for (unsigned c = 0; c < 3u; c++) { a[c] = premultiply(a[c], a[3], full); }
    }
    for (unsigned c = 0; c < 4u; c++) {
      const unsigned delta = a[c] > b[c] ? a[c] - b[c] : b[c] - a[c];
      d.samples++;
      unsigned allowed = bound(mine, theirs, c);
      if ((premul || via_rgb) && c < 3u) { allowed += 1u; }
      // A file storing a colour brighter than its own (associated) alpha
      // allows: dividing the alpha back out saturates at full scale, which is
      // what tiff.md says this library does, and the excess cannot be
      // multiplied back. Excused only in exactly that shape - ours saturated,
      // theirs at or above the alpha - as test_tiff_oracle.cpp excuses it
      // against libtiff, and counted.
      if (premul && c < 3u && straight[c] == full && b[c] >= a[3]) {
        d.saturated++;
        sign_all[0] = sign_all[1] = 0;  // excused: not off in either direction
        continue;
      }
      if (delta > d.max) {
        d.max = delta;
        d.max_x = (uint32_t)(i % mine.width);
        d.max_y = (uint32_t)(i / mine.width);
        std::memcpy(d.max_mine, a, sizeof a);
        std::memcpy(d.max_theirs, b, sizeof b);
      }
      if (delta != 0u) { d.inexact++; }
      if (allowed != 0u && delta == allowed) { d.at_bound[c]++; }
      if (c < 3u) {
        if (a[c] <= b[c]) { sign_all[1] = 0; }
        if (a[c] >= b[c]) { sign_all[0] = 0; }
      }
      if (delta > allowed) {
        if (d.over == 0u) {
          d.x = (uint32_t)(i % mine.width);
          d.y = (uint32_t)(i / mine.width);
          d.channel = c;
          std::memcpy(d.mine, a, sizeof a);
          std::memcpy(d.theirs, b, sizeof b);
        }
        d.over++;
      }
    }
    d.common[0] += (size_t)sign_all[0];
    d.common[1] += (size_t)sign_all[1];
  }
  return d;
}

/** One line of tests/data/second-reference-allow.tsv. */
struct Allowed {
  std::string reference, format, files, outcome, detail, cls, reason;
  size_t count = 0;
  size_t seen = 0;
  int line = 0;
};

std::vector<Allowed> allow_list(std::string * why) {
  std::vector<Allowed> out;
  std::ifstream f(std::string(GIMG_TEST_DATA_ROOT) + "/second-reference-allow.tsv");
  if (!f) {
    *why = "tests/data/second-reference-allow.tsv is missing";
    return out;
  }
  std::string line;
  int no = 0;
  while (std::getline(f, line)) {
    no++;
    if (line.empty() || line[0] == '#') { continue; }
    const std::vector<std::string> p = split_tabs(line);
    if (p.size() != 8u) {
      *why = "second-reference-allow.tsv:" + std::to_string(no) +
          ": not eight tab-separated fields";
      out.clear();
      return out;
    }
    Allowed a;
    a.reference = p[0];
    a.format = p[1];
    a.files = p[2];
    a.outcome = p[3];
    a.count = (size_t)std::stoul(p[4]);
    a.detail = p[5];
    a.cls = p[6];
    a.reason = p[7];
    a.line = no;
    static const std::set<std::string> outcomes = {"differs", "at-bound",
        "ref-refuses", "ours-refuses", "frames", "not-comparable"};
    static const std::set<std::string> classes = {"ours", "reference", "open",
        "gap", "extra", "policy"};
    if (!outcomes.count(a.outcome) || !classes.count(a.cls) || a.count == 0u ||
        a.reason.empty()) {
      *why = "second-reference-allow.tsv:" + std::to_string(no) +
          ": an outcome, class, count or reason it does not take";
      out.clear();
      return out;
    }
    out.push_back(a);
  }
  return out;
}

/** What one sweep compares, and against what. */
struct Sweep {
  const char * reference;   ///< The IMAGES name.
  const char * tool;        ///< The program in the image.
  const char * format;      ///< Its format argument, and the allow-list's.
  std::vector<std::pair<std::string, bool>> dirs; ///< (directory, recurse)
  std::vector<const char *> exts;
  Items items;
  GIMG_Decode_Options options;
  Bound bound;
  /** How many samples may sit at the bound, or nullptr where the bound is
   * zero and there is nothing to sit at. */
  Crowding (*crowding)(const Frame & mine, const Frame & theirs,
      const Diff & d) = nullptr;
  /** Match one reference frame to one of ours other than by position. */
  bool match_by_size = false;
  size_t floor = 0;         ///< Fewest files that must agree.
};

/** One disagreement, as the allow-list names it. */
struct Finding {
  std::string file, outcome, detail;
  unsigned max = 0;
  size_t saturated = 0;
  size_t inexact = 0;       ///< Samples not equal, of `samples`.
  size_t samples = 0;
  /** The most crowded frame against its bound, where the sweep has a
   * crowding rule and nothing was past the bound. */
  Crowding crowd;
};

/**
 * Compare one reading of ours with the reference's, frame by frame.
 * Returns the outcome; "agree" when there is nothing to list.
 */
Finding judge(const std::string & file, const Reading & mine,
    const Reading & theirs, const Sweep & sw, Diff * first_diff) {
  Finding fd;
  fd.file = file;
  if (!mine.ok && !theirs.ok) { fd.outcome = "both-refuse"; return fd; }
  if (!theirs.ok) {
    fd.outcome = "ref-refuses";
    fd.detail = theirs.what;
    return fd;
  }
  if (!mine.ok) {
    fd.outcome = mine.what.find("not compared") != std::string::npos
        ? "not-comparable" : "ours-refuses";
    fd.detail = mine.what;
    return fd;
  }
  if (sw.match_by_size) {
    // image-rs's ICO reader hands back one entry, its choice; it is compared
    // with this library's entries of the same size, and agrees when one of
    // them agrees.
    if (theirs.frames.size() != 1u) {
      fd.outcome = "frames";
      fd.detail = std::to_string(theirs.frames.size()) + " frames";
      return fd;
    }
    bool any_size = false;
    Diff best;
    bool have = false;
    for (const Frame & f : mine.frames) {
      if (f.width != theirs.frames[0].width || f.height != theirs.frames[0].height) {
        continue;
      }
      any_size = true;
      Diff d = compare(f, theirs.frames[0], sw.bound);
      if (!have || d.over < best.over) { best = d; have = true; }
    }
    if (!any_size) {
      fd.outcome = "frames";
      fd.detail = "no entry is " + std::to_string(theirs.frames[0].width) + "x" +
          std::to_string(theirs.frames[0].height);
      return fd;
    }
    if (!best.comparable) {
      fd.outcome = "not-comparable";
      fd.detail = best.why;
      return fd;
    }
    fd.saturated = best.saturated;
    fd.inexact = best.inexact;
    fd.samples = best.samples;
    if (best.over) {
      fd.outcome = "differs";
      fd.max = best.max;
      if (first_diff) { *first_diff = best; }
      return fd;
    }
    fd.outcome = "agree";
    return fd;
  }
  if (mine.frames.size() != theirs.frames.size()) {
    fd.outcome = "frames";
    fd.detail = std::to_string(mine.frames.size()) + " against " +
        std::to_string(theirs.frames.size());
    return fd;
  }
  for (size_t k = 0; k < mine.frames.size(); k++) {
    Diff d = compare(mine.frames[k], theirs.frames[k], sw.bound);
    if (d.comparable && sw.crowding) {
      const Crowding c = sw.crowding(mine.frames[k], theirs.frames[k], d);
      if (k == 0u || c.share > fd.crowd.share) { fd.crowd = c; }
      fd.crowd.over = fd.crowd.over || c.over;
    }
    if (!d.comparable) {
      fd.outcome = "not-comparable";
      fd.detail = "frame " + std::to_string(k) + ": " + d.why;
      return fd;
    }
    fd.saturated += d.saturated;
    fd.inexact += d.inexact;
    fd.samples += d.samples;
    if (d.over) {
      // The table describes the frame with the largest difference.
      d.frame = k;
      if ((fd.outcome != "differs" || d.max > fd.max) && first_diff) {
        *first_diff = d;
      }
      fd.outcome = "differs";
      fd.max = std::max(fd.max, d.max);
    }
  }
  if (fd.outcome.empty() && fd.crowd.over) {
    // Every sample within the bound, and more of them at it than two
    // decoders that each meet it can put there.
    fd.outcome = "at-bound";
    fd.max = (unsigned)fd.crowd.count;
    fd.detail = fd.crowd.family + ": " + std::to_string(fd.crowd.count) +
        " of " + std::to_string(fd.crowd.of) + " at the bound, ceiling " +
        std::to_string(fd.crowd.ceiling);
  }
  if (fd.outcome.empty()) { fd.outcome = "agree"; }
  return fd;
}

/**
 * Whether @p name matches the allow-list pattern @p pat, as fnmatch(3) with no
 * flags answers it: `*` any run of characters ('/' included), `?` any one,
 * `[...]` one of a set (ranges, and `!` or `^` first to negate), and `\\` to
 * take the next character literally (a pattern ending in one matches nothing). Written out rather than called because
 * the sweep has to read the same list on every target the tests run on, and
 * Windows has no fnmatch.
 */
bool pattern_matches(const std::string & pat, const std::string & name) {
  size_t p = 0;
  size_t n = 0;
  size_t star_p = std::string::npos;
  size_t star_n = 0;
  while (n < name.size()) {
    bool step = false;
    if (p < pat.size()) {
      const char c = pat[p];
      if (c == '*') {
        star_p = ++p;
        star_n = n;
        continue;
      }
      if (c == '?') {
        step = true;
        ++p;
      } else if (c == '[') {
        size_t q = p + 1;
        bool negate = false;
        if (q < pat.size() && (pat[q] == '!' || pat[q] == '^')) {
          negate = true;
          ++q;
        }
        bool hit = false;
        bool first = true;
        while (q < pat.size() && (first || pat[q] != ']')) {
          first = false;
          char lo = pat[q];
          if (lo == '\\' && q + 1 < pat.size()) { lo = pat[++q]; }
          char hi = lo;
          if (q + 2 < pat.size() && pat[q + 1] == '-' && pat[q + 2] != ']') {
            hi = pat[q + 2];
            if (hi == '\\' && q + 3 < pat.size()) { hi = pat[q + 3]; ++q; }
            q += 2;
          }
          if (name[n] >= lo && name[n] <= hi) { hit = true; }
          ++q;
        }
        if (q < pat.size() && hit != negate) {
          step = true;
          p = q + 1;
        } else if (q >= pat.size() && name[n] == '[') {
          step = true;  // no closing bracket: '[' is an ordinary character
          ++p;
        }
      } else {
        char lit = c;
        size_t width = 1;
        if (c == '\\') {
          if (p + 1 == pat.size()) { return false; }  // a trailing '\\' matches nothing
          lit = pat[p + 1];
          width = 2;
        }
        if (lit == name[n]) {
          step = true;
          p += width;
        }
      }
    }
    if (step) {
      ++n;
      continue;
    }
    if (star_p == std::string::npos) {
      return false;
    }
    p = star_p;
    n = ++star_n;
  }
  while (p < pat.size() && pat[p] == '*') { ++p; }
  return p == pat.size();
}

bool listed(Allowed & a, const Sweep & sw, const Finding & fd) {
  if (a.reference != sw.reference || a.format != sw.format ||
      a.outcome != fd.outcome) {
    return false;
  }
  if (!pattern_matches(a.files, fd.file)) { return false; }
  if (fd.outcome == "differs" || fd.outcome == "at-bound") {
    // The detail is the largest difference the entry allows, or for at-bound
    // the largest count of samples at the bound: "max=N".
    if (a.detail.rfind("max=", 0) != 0) { return false; }
    return fd.max <= (unsigned)std::stoul(a.detail.substr(4));
  }
  // Otherwise the detail is text the outcome's own message must contain - the
  // reference's error, or this library's result - so that an entry for one
  // reason of refusal does not excuse another. "-" takes any.
  return a.detail == "-" || fd.detail.find(a.detail) != std::string::npos;
}

/** Where a sweep writes its table, one line a file. */
std::string report_path(const Sweep & sw) {
  return out_root() + "/" + sw.reference + "-" + sw.format + ".tsv";
}

/**
 * The control: one agreeing file, one of its samples moved, judged again.
 *
 * Moved by one more than the bound, the file must be reported; moved by the
 * bound exactly (where the bound is not zero), at a sample where the two sides
 * agreed exactly, it must not. A comparison that cannot fail would pass every
 * sweep above, and so would one whose bound were wider than stated; this is
 * what tells the two apart on every run, with the real readings rather than a
 * synthetic pair.
 */
bool plant(const Sweep & sw, const std::string & file, const Reading & mine,
    const Reading & theirs) {
  SCOPED_TRACE("planted change in " + file);
  for (size_t k = 0; k < mine.frames.size(); k++) {
    const Frame & a = mine.frames[k];
    const Frame * b = nullptr;
    if (sw.match_by_size) {
      if (theirs.frames.empty() || theirs.frames[0].width != a.width ||
          theirs.frames[0].height != a.height ||
          compare(a, theirs.frames[0], sw.bound).over != 0u) {
        continue;
      }
      b = &theirs.frames[0];
    } else {
      b = &theirs.frames[k];
    }
    const int depth = std::min(a.bits, b->bits);
    const unsigned unit = (a.bits == 16 && depth == 8) ? 257u : 1u;
    const uint16_t full = a.bits == 8 ? 255u : 65535u;
    // A sample whose pixel is opaque on both sides, so that the zero-alpha
    // rule cannot excuse it, and channel 0, where no premultiplication runs
    // when the alpha is full.
    const bool cmyk = a.model.rfind("cmyk", 0) == 0;
    const uint16_t fullb = b->bits == 8 ? 255u : 65535u;
    auto opaque = [&](size_t at) {
      return cmyk || (a.v[at + 3u] == full && b->v[at + 3u] == fullb);
    };
    for (size_t i = 0; i + 3u < a.v.size(); i += 4u) {
      if (!opaque(i)) { continue; }
      const unsigned bnd = sw.bound(a, *b, 0u);
      const unsigned step = (bnd + 1u) * unit;
      Frame moved = a;
      moved.v[i] = (uint16_t)(a.v[i] + step <= full ? a.v[i] + step : a.v[i] - step);
      EXPECT_GT(compare(moved, *b, sw.bound).over, 0u)
          << "a sample moved by " << bnd + 1u << " past a bound of " << bnd
          << " was not reported, so this sweep cannot see a difference";
      Reading changed = mine;
      changed.frames[k] = moved;
      EXPECT_EQ(judge(file, changed, theirs, sw, nullptr).outcome, "differs")
          << "the planted change reached compare() but not the verdict";
      if (bnd != 0u) {
        // The bound itself, at a sample the two read identically: no more
        // samples may be past the bound than before.
        bool found = false;
        for (size_t j = 0; j + 3u < a.v.size() && !found; j += 4u) {
          if (!opaque(j)) { continue; }
          const uint16_t av = unit == 257u ? narrow16(a.v[j]) : a.v[j];
          const uint16_t bv = (b->bits == 16 && depth == 8) ? narrow16(b->v[j])
                                                             : b->v[j];
          if (av != bv) { continue; }
          found = true;
          const unsigned at = bnd * unit;
          Frame same = a;
          same.v[j] = (uint16_t)(a.v[j] + at <= full ? a.v[j] + at : a.v[j] - at);
          EXPECT_EQ(compare(same, *b, sw.bound).over, compare(a, *b, sw.bound).over)
              << "a sample moved by exactly the bound (" << bnd
              << ") was reported, so the bound is narrower than stated";
        }
        EXPECT_TRUE(found) << "no sample the two sides read identically";
      }
      return true;
    }
  }
  // No sample opaque on both sides (an alpha test file, say): the next
  // agreeing file is tried, and run_sweep() fails if none had one.
  return false;
}

/**
 * The crowding controls, over the files that agreed, for a sweep with a
 * crowding rule:
 *
 * - every one of them, with every sample of ours moved by one the same way
 *   (up, or down where the frame is mostly bright, so that little of it
 *   saturates), must no longer agree: an offset of one in every sample is
 *   what the bound alone lets through wherever no sample was already one
 *   off in that direction;
 * - the largest of them, with one 8 x 8 block of ours moved to the bound
 *   exactly in every sample of the block, must still agree: a cluster at the
 *   bound is what two decoders' inverse DCTs produce, and the ceiling is not
 *   to be narrower than that.
 *
 * The first is run on every agreeing file rather than on one, because which
 * files the ceiling catches it on, and which the bound already did, is the
 * claim; both counts are printed.
 */
struct Agreed {
  std::string file;
  Reading mine, theirs;
};

void crowding_controls(const Sweep & sw, const std::vector<Agreed> & agreed) {
  size_t by_ceiling = 0, by_bound = 0, tried = 0;
  std::string escaped;
  const Agreed * largest = nullptr;
  size_t largest_pixels = 0;
  for (const Agreed & ag : agreed) {
    bool dct = !ag.mine.frames.empty();
    for (const Frame & f : ag.mine.frames) { dct = dct && !f.lossless; }
    if (!dct) { continue; }
    tried++;
    Reading moved = ag.mine;
    for (Frame & f : moved.frames) {
      const uint32_t full = f.bits == 8 ? 255u : 65535u;
      const unsigned channels = f.model == "cmyk" ? 4u : 3u;
      uint64_t sum = 0;
      for (size_t i = 0; i < f.v.size(); i += 4u) {
        for (unsigned c = 0; c < channels; c++) { sum += f.v[i + c]; }
      }
      const uint64_t n = (uint64_t)(f.v.size() / 4u) * channels;
      const uint32_t top = f.bits == 8 ? 255u : 4095u;  // a 9-16 bit frame
      // compares at its own precision; 12 bits is the widest DCT frame.
      const bool up = n == 0u || sum < n * (uint64_t)top / 2u;
      for (size_t i = 0; i < f.v.size(); i += 4u) {
        for (unsigned c = 0; c < channels; c++) {
          uint16_t & v = f.v[i + c];
          if (up && v < full) { v = (uint16_t)(v + 1u); }
          if (!up && v > 0u) { v = (uint16_t)(v - 1u); }
        }
      }
    }
    const Finding fd = judge(ag.file, moved, ag.theirs, sw, nullptr);
    if (fd.outcome == "at-bound") {
      by_ceiling++;
    } else if (fd.outcome == "differs") {
      by_bound++;
    } else {
      escaped += "\n  " + ag.file + ": " + fd.outcome + " (" +
          fd.crowd.family + " " + std::to_string(fd.crowd.count) + " of " +
          std::to_string(fd.crowd.of) + ", ceiling " +
          std::to_string(fd.crowd.ceiling) + ")";
    }
    const size_t px = ag.mine.frames[0].v.size() / 4u;
    if (px > largest_pixels) {
      largest_pixels = px;
      largest = &ag;
    }
  }
  std::printf("%s %s: an offset of one in every sample of %zu agreeing DCT "
      "files: %zu past the bound somewhere, %zu caught only by the ceiling\n",
      sw.reference, sw.format, tried, by_bound, by_ceiling);
  EXPECT_GT(tried, 0u) << "no agreeing DCT file, so the crowding control did not run";
  EXPECT_TRUE(escaped.empty())
      << "an offset of one in every sample still agrees with " << sw.reference
      << " on these files, so the ceiling cannot see it there:" << escaped;
  // Without the ceiling every file the bound did not catch would have agreed:
  // that is the hole the ceiling closes, and it has to be open somewhere in
  // the corpus for this control to be testing the ceiling at all.
  EXPECT_GT(by_ceiling, 0u)
      << "the bound alone caught the offset on every file, so nothing here "
         "shows the ceiling working";

  ASSERT_NE(largest, nullptr);
  const Frame & a = largest->mine.frames[0];
  const Frame & b = largest->theirs.frames[0];
  ASSERT_GE(a.width, 24u);
  ASSERT_GE(a.height, 24u);
  Reading block = largest->mine;
  Frame & f = block.frames[0];
  const uint32_t x0 = (a.width / 16u) * 8u, y0 = (a.height / 16u) * 8u;
  const uint32_t full = f.bits == 8 ? 255u : 65535u;
  const unsigned channels = f.model == "cmyk" ? 4u : 3u;
  for (uint32_t y = y0; y < y0 + 8u; y++) {
    for (uint32_t x = x0; x < x0 + 8u; x++) {
      const size_t i = ((size_t)y * a.width + x) * 4u;
      for (unsigned c = 0; c < channels; c++) {
        const unsigned bnd = sw.bound(a, b, c);
        const uint32_t t = b.v[i + c];
        f.v[i + c] = (uint16_t)(t + bnd <= full ? t + bnd : t - bnd);
      }
    }
  }
  const Finding fd = judge(largest->file, block, largest->theirs, sw, nullptr);
  EXPECT_EQ(fd.outcome, "agree")
      << "one 8 x 8 block at the bound in " << largest->file << " ("
      << a.width << "x" << a.height << ") was reported (" << fd.detail
      << "), so the ceiling is narrower than two inverse DCTs need";
  std::printf("%s %s: one 8 x 8 block at the bound in %s: %s (%s %zu of %zu, "
      "ceiling %zu)\n", sw.reference, sw.format, largest->file.c_str(),
      fd.outcome.c_str(), fd.crowd.family.c_str(), fd.crowd.count,
      fd.crowd.of, fd.crowd.ceiling);
}

void run_sweep(Sweep sw) {
  if (!oracle_gate::reachable(sw.reference)) {
    GTEST_SKIP() << "the " << sw.reference << " reference is unreachable; "
                 << "SecondReference." << sw.reference
                 << "OracleIsReachable says why";
  }
  std::string why;
  std::vector<Allowed> allowed = allow_list(&why);
  ASSERT_TRUE(why.empty()) << why;

  std::vector<std::string> files;
  for (const auto & d : sw.dirs) { collect(d.first, sw.exts, d.second, &files); }
  ASSERT_FALSE(files.empty()) << "no " << sw.format << " files to compare";

  const std::string tag = std::string(sw.reference) + "-" + sw.format;
  std::vector<Reading> theirs;
  ASSERT_TRUE(ask(sw.reference, sw.tool, sw.format, tag, files, &theirs, &why))
      << why;

  std::map<std::string, size_t> tally;
  std::vector<std::string> unlisted;
  bool planted = false;
  // Over the files that agree: how many samples are not identical. Zero on a
  // DCT format would mean the reference's inverse DCT computes what this
  // library's (and so libjpeg's) does to the bit, which is evidence against
  // its independence there rather than for the decoder; the count is printed
  // so that the claim in IMAGES is a measurement.
  size_t agree_inexact = 0, agree_samples = 0;
  // The agreeing files, kept for the crowding controls, and the most crowded
  // of them, whose margin the summary prints.
  std::vector<Agreed> agreed;
  Crowding most;
  std::string most_file;
  std::ofstream table(report_path(sw));
  table << "# file\toutcome\tmax\tdetail\tours\ttheirs\tinexact/samples"
        << (sw.crowding ? "\tat the bound/ceiling" : "") << "\n";
  for (size_t i = 0; i < files.size(); i++) {
    const std::string path = repo() + "/" + files[i];
    Reading mine = ours(path, &sw.options, sw.items);
    const bool jpeg = std::strcmp(sw.format, "jpeg") == 0;
    const std::vector<uint8_t> bytes = jpeg ? slurp(path) : std::vector<uint8_t>();
    const Sof sof = jpeg ? jpeg_sof(bytes) : Sof();
    if (jpeg) {
      const bool ycck = adobe_transform(bytes) == 2;
      const bool lossless = sof.marker == 0xC3 || sof.marker == 0xC7 ||
          sof.marker == 0xCB || sof.marker == 0xCF;
      for (Frame & f : mine.frames) {
        f.ycck = ycck && f.model == "cmyk";
        f.lossless = lossless;
      }
    }
    Reading seen = theirs[i];
    if (mine.ok) {
      for (Frame & f : seen.frames) { f = orient(f, mine.orientation); }
    }
    if (jpeg && sof.precision > 8 && sof.precision < 16) {
      // A frame of 9 to 15 bits is compared at its own precision, where both
      // sides are exact integers: the reference hands its samples over as
      // 0..2^P-1, and this library's sixteen-bit raster holds them widened
      // (by bit replication, gimg_ops_convert_bit_depth's rule), which the
      // shift takes back off. Widening the reference's instead would compare
      // two widening rules rather than two decoders.
      // The full-scale alpha both sides add is narrowed with the rest.
      const unsigned drop = 16u - (unsigned)sof.precision;
      for (Frame & f : mine.frames) {
        if (f.bits != 16) { continue; }
        for (uint16_t & v : f.v) { v = (uint16_t)(v >> drop); }
      }
      for (Frame & f : seen.frames) {
        if (f.bits != 16) { continue; }
        for (size_t j = 3; j < f.v.size(); j += 4u) {
          f.v[j] = (uint16_t)(f.v[j] >> drop);
        }
      }
    }
    Diff first;
    const Finding fd = judge(files[i], mine, seen, sw, &first);
    tally[fd.outcome]++;
    table << files[i] << "\t" << fd.outcome << "\t" << fd.max << "\t"
          << fd.detail;
    if (fd.outcome == "differs") {
      table << " (frame " << first.frame << ", first at " << first.x << ","
            << first.y << " channel "
            << first.channel << ": ours " << first.mine[0] << " "
            << first.mine[1] << " " << first.mine[2] << " " << first.mine[3]
            << ", theirs " << first.theirs[0] << " " << first.theirs[1] << " "
            << first.theirs[2] << " " << first.theirs[3] << "; " << first.over
            << " of " << first.samples << " samples past the bound, compared at "
            << first.depth << " bits; largest at " << first.max_x << ","
            << first.max_y << ": ours " << first.max_mine[0] << " "
            << first.max_mine[1] << " " << first.max_mine[2] << " "
            << first.max_mine[3] << ", theirs " << first.max_theirs[0] << " "
            << first.max_theirs[1] << " " << first.max_theirs[2] << " "
            << first.max_theirs[3] << ")";
    }
    if (fd.saturated) {
      table << " (" << fd.saturated << " saturated associated samples excused)";
    }
    table << "\t" << mine.what << "\t" << seen.what << "\t" << fd.inexact
          << "/" << fd.samples;
    if (sw.crowding) {
      table << "\t" << (fd.crowd.family.empty() ? std::string("-")
                          : fd.crowd.family + " " + std::to_string(fd.crowd.count) +
                              "/" + std::to_string(fd.crowd.ceiling));
    }
    table << "\n";
    if (fd.outcome == "agree") {
      agree_inexact += fd.inexact;
      agree_samples += fd.samples;
      if (sw.crowding) {
        agreed.push_back(Agreed{files[i], mine, seen});
        if (!fd.crowd.family.empty() &&
            (most_file.empty() || fd.crowd.share > most.share)) {
          most = fd.crowd;
          most_file = files[i];
        }
      }
    }
    if (fd.outcome == "agree" && !planted) {
      planted = plant(sw, files[i], mine, seen);
    }
    if (fd.outcome == "agree" || fd.outcome == "both-refuse") { continue; }
    bool ok = false;
    for (Allowed & a : allowed) {
      if (listed(a, sw, fd)) {
        a.seen++;
        ok = true;
        break;
      }
    }
    if (!ok) {
      unlisted.push_back(files[i] + ": " + fd.outcome +
          (fd.outcome == "differs" ? " by " + std::to_string(fd.max) : "") +
          (fd.detail.empty() ? "" : " - " + fd.detail) +
          " (ours: " + mine.what + "; " + sw.reference + ": " +
          theirs[i].what + ")");
    }
  }

  std::ostringstream summary;
  summary << oracle_gate::provenance(sw.reference) << "; " << sw.format << ": "
          << files.size() << " files";
  for (const auto & t : tally) { summary << ", " << t.second << " " << t.first; }
  summary << "; of the agreeing files' " << agree_samples << " samples, "
          << agree_inexact << " within the bound but not equal";
  if (sw.crowding && !most_file.empty()) {
    char share[32];
    std::snprintf(share, sizeof share, "%.1f%%", 100.0 * most.share);
    summary << "; most crowded agreeing file " << most_file << ": " << most.family
            << " " << most.count << " of " << most.of << " at the bound, "
            << share << " of its ceiling of " << most.ceiling;
  }
  std::printf("%s\n", summary.str().c_str());
  ::testing::Test::RecordProperty("summary", summary.str());

  std::string unlisted_text;
  for (const std::string & u : unlisted) { unlisted_text += "\n  " + u; }
  EXPECT_TRUE(unlisted.empty())
      << unlisted.size() << " disagreement(s) with " << sw.reference
      << " that tests/data/second-reference-allow.tsv does not list "
      << "(table: " << report_path(sw) << "):" << unlisted_text;

  std::string stale;
  for (const Allowed & a : allowed) {
    if (a.reference != sw.reference || a.format != sw.format) { continue; }
    // An entry whose pattern cannot name a file under this sweep's
    // directories is about another sweep of the same reference and format
    // (the written files' sweep beside the fixtures'). Judged by the
    // pattern's literal head, not by the files found, so an entry whose
    // files were removed from a swept directory is still reported.
    const std::string head = a.files.substr(0, a.files.find_first_of("*?["));
    bool about_this_sweep = false;
    for (const auto & d : sw.dirs) {
      const std::string dir = d.first + "/";
      if (head.compare(0, dir.size(), dir) == 0 ||
          dir.compare(0, head.size(), head) == 0) {
        about_this_sweep = true;
        break;
      }
    }
    if (!about_this_sweep) { continue; }
    if (a.seen != a.count) {
      stale += "\n  line " + std::to_string(a.line) + " (" + a.files + ", " +
          a.outcome + "): listed for " + std::to_string(a.count) +
          " file(s), happened for " + std::to_string(a.seen);
    }
  }
  EXPECT_TRUE(stale.empty())
      << "entries in tests/data/second-reference-allow.tsv that no longer "
      << "describe what happens - a listed difference that stopped happening "
      << "is one nobody is checking any more:" << stale;

  EXPECT_TRUE(planted)
      << "no agreeing file had a sample opaque on both sides, so the control "
         "did not run";
  if (sw.crowding) { crowding_controls(sw, agreed); }
  EXPECT_GE(tally["agree"], sw.floor)
      << "fewer " << sw.format << " files agree with " << sw.reference
      << " than the floor this sweep was pinned at";
}

GIMG_Decode_Options defaults() {
  GIMG_Decode_Options o;
  gimg_decode_options_default(&o);
  return o;
}

/**
 * The bound for JPEG's DCT processes against Go, per channel.
 *
 * T.81 A.3.3 defines the inverse DCT as exact arithmetic and leaves the
 * integer approximation to the decoder, so two correct decoders may put a
 * reconstructed sample one apart; the bound grants each component that one.
 * For a colour file the components then go through the JFIF conversion
 * (R = Y + 1.402 Cr', G = Y - 0.344136 Cb' - 0.714136 Cr', B = Y + 1.772
 * Cb'), which carries a component difference of one into the channel scaled
 * by its coefficients, and each side rounds once more:
 *
 *   R  1 + 1.402 + 1 = 3.40     G  1 + 0.344 + 0.714 + 1 = 3.06
 *   B  1 + 1.772 + 1 = 3.77
 *
 * so 3 for each colour channel, whose differences are integers. A grayscale
 * file has no conversion, and its bound is the one. Chroma is upsampled by
 * replication on both sides (this library's SIMPLE, Go's sample-at-x/2), so
 * the filter, which T.81 leaves to the application, is not part of what is
 * compared. A CMYK file is compared ink against ink: at the IDCT's one for
 * Adobe transform 0, where the components are the inks, and at the colour
 * bound for C, M and Y under transform 2 (YCCK), where they are R, G and B of
 * the YCC conversion turned over, K staying at one.
 */
unsigned jpeg_dct_bound(const Frame & mine, const Frame &, unsigned channel) {
  // A lossless frame has no transform and no conversion (its components are
  // the samples, T.81 H.1): nothing to allow for.
  if (mine.lossless) { return 0u; }
  if (mine.model == "cmyk") { return (mine.ycck && channel < 3u) ? 3u : 1u; }
  if (channel == 3u) { return 0u; }
  return mine.gray ? 1u : 3u;
}

/**
 * How many samples of one JPEG DCT frame may sit at jpeg_dct_bound(), per
 * family, and how many do.
 *
 * The bound is per sample, so by itself it lets every sample sit at it: a
 * decoder off by one in every sample of a grayscale file is inside a bound of
 * one everywhere and agrees. What separates that from two decoders that each
 * compute T.81 A.3.3 within one is how often the two can be one apart, which
 * is a property of the inverse DCT, not of the file.
 *
 * T.81 leaves the integer approximation of A.3.3 to the decoder and states
 * no accuracy for it. The published accuracy for an 8x8 integer inverse DCT
 * is IEEE Std 1180-1990's (the criteria H.261, H.263 Annex A and the MPEG
 * standards adopt): against the transform computed in double precision and
 * rounded, the peak error is at most one, and the mean square error is at
 * most 0.06 at each of the 64 positions and 0.02 overall. With a peak of one,
 * a mean square error is the share of outputs that are off at all, so an
 * inverse DCT that meets it is off on at most 6% of the outputs at any one
 * position. Two of them disagree only where at least one is off: at most 12%.
 * IEEE 1180's figures are averages over 10,000 blocks, and a file is a
 * handful; the ceiling takes the per-position figure, the larger of the two
 * the standard allows, rather than the overall one, for that reason.
 *
 * - **gray**, and each **ink** of an Adobe CMYK frame (transform 0), and K
 *   under YCCK: the component is the sample, its bound is one, and a sample
 *   at the bound is one the two inverse DCTs put one apart. Ceiling: 12% of
 *   the frame's samples of that channel.
 * - **color** (YCbCr, and C, M, Y under YCCK): a channel's bound of three is
 *   mostly the conversion's - 1.402 or 1.772 of a component's one, and a
 *   rounding each side - so a color sample near its bound says little about
 *   the inverse DCT. What an offset in every sample does to a color pixel is
 *   move all three channels the same way, and that is what is counted: the
 *   pixels whose three channels are all off by at least one in one direction.
 *   A luma difference of one does that (Y enters R, G and B with weight one;
 *   a chroma difference moves G against R or B, never all three one way), at
 *   most 12% of pixels as above. Without one, each channel can be off by one
 *   only through the two sides rounding the same value differently - this
 *   library rounds to nearest, as T.871 clause 7 says, and a reference that
 *   rounds another way can put a channel one apart wherever the value's
 *   fraction falls on the side where the two rules differ, at most half of
 *   them - and all three one way together at most an eighth of the time,
 *   for fractions spread independently over [0, 1). Ceiling: 12% + 12.5% =
 *   24.5% of the frame's pixels, in either direction.
 *
 * Measured over the corpus (both references), the most crowded agreeing
 * file sits well below each ceiling (the summary prints the margin), while an
 * offset of one in every sample puts most of a frame's samples at the bound
 * (the control in run_sweep() applies one to every agreeing file). A file
 * over its ceiling is the outcome "at-bound", which
 * tests/data/second-reference-allow.tsv must list with the count it may not
 * grow past, as a difference is listed with its largest value.
 */
Crowding jpeg_crowding(const Frame & mine, const Frame & theirs, const Diff & d) {
  Crowding worst;
  if (mine.lossless || d.pixels == 0u) { return worst; }
  auto consider = [&](const std::string & family, size_t count, size_t of,
                      unsigned per_mille) {
    Crowding c;
    c.family = family;
    c.count = count;
    c.of = of;
    c.ceiling = (of * per_mille) / 1000u;
    c.share = c.ceiling ? (double)count / (double)c.ceiling
                        : (count ? 1e9 : 0.0);
    c.over = count > c.ceiling;
    if (worst.family.empty() || c.share > worst.share) { worst = c; }
  };
  const unsigned kInk = 120u;     // 2 x 0.06
  const unsigned kColor = 245u;  // 2 x 0.06 + 1/8
  const bool cmyk_mine = mine.model == "cmyk";
  const bool cmyk_theirs = theirs.model == "cmyk";
  if (mine.gray) {
    consider("gray", d.at_bound[0], d.pixels, kInk);
  } else if (cmyk_mine && cmyk_theirs && !mine.ycck) {
    for (unsigned k = 0; k < 4u; k++) {
      consider("ink " + std::to_string(k), d.at_bound[k], d.pixels, kInk);
    }
  } else if (cmyk_mine && cmyk_theirs) {
    consider("color (C, M, Y)", std::max(d.common[0], d.common[1]), d.pixels, kColor);
    consider("ink 3", d.at_bound[3], d.pixels, kInk);
  } else {
    consider("color", std::max(d.common[0], d.common[1]), d.pixels, kColor);
  }
  return worst;
}

Sweep jpeg_sweep(const char * reference, const char * tool, uint8_t upsampling,
    size_t floor) {
  Sweep sw;
  sw.reference = reference;
  sw.tool = tool;
  sw.format = "jpeg";
  sw.dirs = {{"tests/data/jpeg", false}};
  sw.exts = {".jpg", ".jpeg"};
  sw.items = Items::First;
  sw.options = defaults();
  sw.options.jpeg_chroma_upsampling = upsampling;
  sw.bound = jpeg_dct_bound;
  sw.crowding = jpeg_crowding;
  sw.floor = floor;
  return sw;
}

Sweep lossless_sweep(const char * reference, const char * tool,
    const char * format, std::vector<std::pair<std::string, bool>> dirs,
    std::vector<const char *> exts, Items items, size_t floor) {
  Sweep sw;
  sw.reference = reference;
  sw.tool = tool;
  sw.format = format;
  sw.dirs = std::move(dirs);
  sw.exts = std::move(exts);
  sw.items = items;
  sw.options = defaults();
  sw.bound = exact;
  sw.floor = floor;
  return sw;
}

} // namespace

TEST(SecondReference, JpegAgreesWithGo) {
  run_sweep(jpeg_sweep("goimage", "ref-go-image",
      GIMG_JPEG_CHROMA_UPSAMPLE_SIMPLE, 74));
}

TEST(SecondReference, JpegAgreesWithJpegDecoder) {
  run_sweep(jpeg_sweep("imagers", "ref-image-rs",
      GIMG_JPEG_CHROMA_UPSAMPLE_FANCY, 84));
}

TEST(SecondReference, PngAgreesWithGo) {
  run_sweep(lossless_sweep("goimage", "ref-go-image", "png",
      {{"tests/data/png", false}}, {".png"}, Items::First, 76));
}

TEST(SecondReference, PngAgreesWithImageRs) {
  run_sweep(lossless_sweep("imagers", "ref-image-rs", "png",
      {{"tests/data/png", false}}, {".png"}, Items::All, 70));
}

TEST(SecondReference, TiffAgreesWithGo) {
  run_sweep(lossless_sweep("goimage", "ref-go-image", "tiff",
      {{"tests/data/tiff", false}, {"tests/data/tiff-corpus", true},
       {"tests/data/tiff-fax", false}, {"tests/data/tiff-logluv", false}},
      {".tif", ".tiff"}, Items::First, 52));
}

TEST(SecondReference, TiffAgreesWithImageRs) {
  run_sweep(lossless_sweep("imagers", "ref-image-rs", "tiff",
      {{"tests/data/tiff", false}, {"tests/data/tiff-corpus", true},
       {"tests/data/tiff-fax", false}, {"tests/data/tiff-logluv", false}},
      {".tif", ".tiff"}, Items::First, 54));
}

TEST(SecondReference, GifAgreesWithImageRs) {
  run_sweep(lossless_sweep("imagers", "ref-image-rs", "gif",
      {{"tests/data/gif", false}}, {".gif"}, Items::All, 67));
}

TEST(SecondReference, BmpAgreesWithImageRs) {
  run_sweep(lossless_sweep("imagers", "ref-image-rs", "bmp",
      {{"tests/data/bmp", false}, {"third_party/bmpsuite", true}}, {".bmp"},
      Items::First, 81));
}

TEST(SecondReference, IcoAgreesWithImageRs) {
  Sweep sw = lossless_sweep("imagers", "ref-image-rs", "ico",
      {{"tests/data/ico", false}, {"third_party/ico-refs", false}},
      {".ico", ".cur"}, Items::All, 8);
  sw.match_by_size = true;
  run_sweep(sw);
}

// What this library writes of a grayscale APNG whose canvas the extension
// leaves transparent, read back by image-rs: colour type 4 (gray with alpha)
// for png_apng_ct0_canvas.png, and colour type 0 with a tRNS key for the
// same frames with their one opaque black made 1 (tests/codec/png's
// PngEncode tests say why each). image-rs composes both as this library
// decodes them, every frame (written 2026-11-30, when the decoder first gave
// such a file its alpha and the writer first kept it).
TEST(SecondReference, GrayApngsThisLibraryWritesAgreeWithImageRs) {
  const std::string rel = "tests/out/second-ref-written-png";
  const std::string dir = repo() + "/" + rel;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  ASSERT_TRUE(std::filesystem::create_directories(dir, ec)) << dir;
  const std::vector<uint8_t> src =
      slurp(repo() + "/tests/data/png/png_apng_ct0_canvas.png");
  ASSERT_FALSE(src.empty());
  for (bool keyed : {false, true}) {
    GIMG_Stream * in = nullptr;
    ASSERT_EQ(gimg_stream_create_memory(src.data(), src.size(), &in), GIMG_OK);
    GIMG_Doc * doc = nullptr;
    ASSERT_EQ(gimg_doc_load(in, nullptr, nullptr, &doc), GIMG_OK);
    gimg_stream_destroy(in);
    for (size_t i = 0; keyed && i < gimg_doc_item_count(doc); i++) {
      GIMG_Raster * r = nullptr;
      ASSERT_EQ(gimg_item_decode(gimg_doc_item(doc, i), nullptr, &r), GIMG_OK);
      for (uint32_t y = 0; y < gimg_raster_height(r); y++) {
        uint8_t * p = (uint8_t *)gimg_raster_pixels(r) +
            (size_t)y * gimg_raster_stride_bytes(r);
        for (uint32_t x = 0; x < gimg_raster_width(r); x++, p += 4) {
          if (p[3] == 255u && p[0] == 0u) {
            p[0] = p[1] = p[2] = 1u;
          }
        }
      }
      ASSERT_EQ(gimg_item_set_raster(gimg_doc_item(doc, i), r), GIMG_OK);
    }
    GIMG_Stream * out = nullptr;
    ASSERT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
    ASSERT_EQ(gimg_doc_save(doc, out, "png", nullptr, nullptr), GIMG_OK);
    const void * b = nullptr;
    size_t n = 0;
    ASSERT_EQ(gimg_stream_output_buffer(out, &b, &n), GIMG_OK);
    ASSERT_GT(n, 26u);
    EXPECT_EQ(((const uint8_t *)b)[25], keyed ? 0u : 4u) << "IHDR colour type";
    std::ofstream(dir + (keyed ? "/gray_trns_apng.png" : "/gray_alpha_apng.png"),
        std::ios::binary)
        .write((const char *)b, (std::streamsize)n);
    gimg_stream_destroy(out);
    gimg_doc_destroy(doc);
  }
  run_sweep(lossless_sweep("imagers", "ref-image-rs", "png",
      {{rel, false}}, {".png"}, Items::All, 2));
}

TEST(SecondReference, WebpAgreesWithImageWebp) {
  run_sweep(lossless_sweep("imagers", "ref-image-rs", "webp",
      {{"tests/data/webp", false}, {"third_party/webp-refs", true}}, {".webp"},
      Items::All, 409));
}

/* The allow list's patterns are read by pattern_matches(), written out so that
 * the sweep builds where there is no fnmatch(3). Where there is one, every case
 * below is also put to it, so the two cannot drift apart unseen; the expected
 * column is what fnmatch(pattern, name, 0) answers on glibc. */
TEST(SecondReferenceAllowList, PatternsMatchAsFnmatchDoes) {
  struct Case { const char * pat; const char * name; bool match; };
  const Case cases[] = {
      {"tests/data/jpeg/hier*", "tests/data/jpeg/hier_baseline.jpg", true},
      {"tests/data/jpeg/hier*", "tests/data/jpeg/xhier.jpg", false},
      {"tests/data/jpeg/*arith*", "tests/data/jpeg/prog_arith_q75.jpg", true},
      {"tests/data/*", "tests/data/jpeg/a.jpg", true},  // '*' crosses '/'
      {"*", "", true},
      {"", "", true},
      {"", "a", false},
      {"a*b*c", "aXXbYYc", true},
      {"a*b*c", "aXXbYY", false},
      {"**", "x/y", true},
      {"a?c", "abc", true},
      {"a?c", "ac", false},
      {"a?c", "a/c", true},
      {"[ab]x", "bx", true},
      {"[ab]x", "cx", false},
      {"[a-c]x", "bx", true},
      {"[!a-c]x", "bx", false},
      {"[!a-c]x", "dx", true},
      {"[^a]x", "bx", true},
      {"[]]x", "]x", true},
      {"[a-]x", "-x", true},
      {"\\*x", "*x", true},
      {"\\*x", "ax", false},
      {"[ab", "[ab", true},
      {"a\\", "a\\", false},
      {"exact.tif", "exact.tif", true},
      {"exact.tif", "exact.tiff", false},
  };
  for (const Case & c : cases) {
    EXPECT_EQ(pattern_matches(c.pat, c.name), c.match)
        << "pattern '" << c.pat << "' against '" << c.name << "'";
#ifndef _WIN32
    EXPECT_EQ(fnmatch(c.pat, c.name, 0) == 0, c.match)
        << "fnmatch disagrees with the table: '" << c.pat << "' against '" << c.name << "'";
#endif
  }
}

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
