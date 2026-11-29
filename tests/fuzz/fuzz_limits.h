/**
 * @file
 *
 * Shared decode limits for the fuzz harnesses.
 *
 * A header is a handful of bytes and can name an image of any size the format's
 * fields allow, so without a cap the fuzzer spends its budget rediscovering
 * that a 200-byte file asking for 9217x14144 at 12 bits per sample needs
 * gigabytes.  That is what GIMG_Limits is for, not a defect.
 *
 * Every harness needs it, not only the one for the format being fuzzed:
 * gimg_doc_load probes the bytes and dispatches to whichever codec claims them,
 * so the PNG harnesses decode a JPEG bomb just as readily as the JPEG ones do.
 *
 * The limits go on the load as well as the decode, because a save re-decodes
 * its source item and has no decode options to pass - it honors what the
 * document was loaded with.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#ifndef GIMG_TESTS_FUZZ_FUZZ_LIMITS_H
#define GIMG_TESTS_FUZZ_FUZZ_LIMITS_H

#include <cstdint>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/stream.h>

/**
 * Which limits this input is run under, derived from its own bytes so every
 * seed stays a valid file and the fuzzer reaches the other arms by mutating
 * content it already has.
 *
 *   0  a four-megapixel cap: the arm that keeps a run exploring the decoders
 *      instead of rediscovering that a header can ask for a large picture.
 *   1  no options at all: the library's own defaults, which is what a caller
 *      who has read nothing gets.  Every harness set a pixel cap before, so
 *      the default limits - and the allocation cap under them - were never
 *      fuzzed.
 *   2  the defaults with a small memory cap, which is the arm that walks the
 *      refusal paths under every codec.
 */
enum { FUZZ_ARM_CAPPED = 0, FUZZ_ARM_DEFAULTS = 1, FUZZ_ARM_SMALL_MEMORY = 2 };

static inline int & fuzz_arm_ref() {
  static int arm = FUZZ_ARM_CAPPED;
  return arm;
}

static inline void fuzz_select_arm(const uint8_t * data, size_t size) {
  uint32_t h = 2654435761u;
  for (size_t i = 0; i < size && i < 32u; i++) {
    h = (h ^ data[i]) * 16777619u;
  }
  h = (h ^ (uint32_t)size) * 16777619u;
  // Mostly the capped arm: the other two are slower per input.
  const uint32_t v = (h >> 8) % 8u;
  fuzz_arm_ref() = v == 0u   ? FUZZ_ARM_DEFAULTS
      : v == 1u              ? FUZZ_ARM_SMALL_MEMORY
                             : FUZZ_ARM_CAPPED;
}

static inline const GIMG_Limits * fuzz_limits() {
  static GIMG_Limits l = GIMG_LIMITS_INIT;
  gimg_limits_default(&l);
  if (fuzz_arm_ref() == FUZZ_ARM_SMALL_MEMORY) {
    l.max_memory = 1u << 20;
    return &l;
  }
  l.max_decoded_pixels = 4u * 1024u * 1024u;
  return &l;
}

static inline const GIMG_Load_Options * fuzz_load_options() {
  static GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  if (fuzz_arm_ref() == FUZZ_ARM_DEFAULTS) {
    return nullptr;
  }
  o.limits = fuzz_limits();
  return &o;
}

static inline const GIMG_Decode_Options * fuzz_decode_options() {
  static GIMG_Decode_Options o = GIMG_DECODE_OPTIONS_INIT;
  if (fuzz_arm_ref() == FUZZ_ARM_DEFAULTS) {
    return nullptr;
  }
  o.limits = fuzz_limits();
  return &o;
}

/**
 * A save policy chosen from the input, so one corpus reaches all of them.
 *
 * The policies are not interchangeable on the write side: each codec's colour
 * and metadata writing is gated on them, and GIMG_META_DROP_ALL and
 * GIMG_META_KEEP_RAW_ONLY take different branches from the rest.  A harness
 * pinned to PRESERVE_ALL leaves those branches unfuzzed.
 *
 * It is derived from the bytes rather than consumed from the front of them,
 * so every seed stays a valid file of its format and the fuzzer reaches the
 * other policies by mutating content it already has.
 */
static inline GIMG_Meta_Policy fuzz_save_policy(
    const uint8_t * data, size_t size) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < size && i < 64u; i++) {
    h = (h ^ data[i]) * 16777619u;
  }
  h = (h ^ (uint32_t)size) * 16777619u;
  switch (h % 6u) {
    case 1:
      return GIMG_META_DROP_ALL;
    case 2:
      return GIMG_META_STRIP_GPS;
    case 3:
      return GIMG_META_NORMALIZE_EXIF;
    case 4:
      return GIMG_META_KEEP_RAW_ONLY;
    case 5:
      return GIMG_META_KEEP_COMMON_ONLY;
    case 0:
    default:
      return GIMG_META_PRESERVE_ALL;
  }
}

#endif // GIMG_TESTS_FUZZ_FUZZ_LIMITS_H
