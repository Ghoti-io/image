/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Image.
 *
 * Ghoti.io Image is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Image is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * Decode one 8×8 block: baseline DC/AC, progressive DC initial/refinement,
 * progressive AC initial/refinement. Calls bitstream for symbols; outputs
 * coefficient block. No dequant or IDCT. Used by jpeg_entropy.c.
 */

#include <ghoti.io/image/macros.h>
#include <ghoti.io/image/codec.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "jpeg_debug_internal.h"
#include "jpeg_internal.h"

GIMG_NODISCARD GIMG_Result jpeg_decode_block(gimg_jpeg_bitstream_t * bs,
    const gimg_jpeg_huff_table_t * dc_tbl,
    const gimg_jpeg_huff_table_t * ac_tbl, int16_t * block,
    int16_t * dc_predictor, int is_last_block) {
  jpeg_bitstream_align_skip_rst(bs);
  memset(block, 0, 64 * sizeof(int16_t));
  int sym = jpeg_huff_decode(bs, dc_tbl);
  if (sym < 0) {
    return GIMG_ERR_CORRUPT;
  }
  // T.81 F.2.1.3.1: the DC predictions of *every* component are reset at a
  // restart, not just the one whose block happens to follow the marker.  This
  // used to zero only *dc_predictor and then clear the flag, so in a 4:2:0
  // image the two chroma predictors carried across the restart and every
  // chroma block after the first interval was decoded against a stale
  // prediction.  The caller now performs the reset, for all components at once,
  // where it can see them all.
  // T.81 F.1.2.1 Table F.1: a DC difference category is 0..11 at 8-bit and
  // 0..15 at 12-bit precision.  The category comes straight out of the Huffman
  // table, so a crafted DHT can put any byte here; reject it rather than use it
  // as a bit count.
  int nbits = sym;
  if (nbits > 15) {
    return GIMG_ERR_CORRUPT;
  }
  int diff = 0;
  if (nbits > 0) {
    diff = jpeg_bitstream_read_bits(bs, nbits);
    if (diff < 0) {
      return GIMG_ERR_CORRUPT;
    }
    diff = jpeg_extend(diff, nbits);
  }
  *dc_predictor += diff;
  block[0] = *dc_predictor;

  for (int k = 1; k < 64; k++) {
    // T.81 Annex F Figure F.16: baseline AC uses first-match only (no
    // longest-match).
    sym = jpeg_huff_decode(bs, ac_tbl);
    if (sym < 0) {
      if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
        // Segment ended before byte boundary (e.g. 0-bit padding); treat as
        // EOB.
        sym = 0;
      }
      else {
        return GIMG_ERR_CORRUPT;
      }
    }
    if (sym == 0) {
      // T.81 Annex F: EOB (0,0); remaining coefficients in zigzag order are
      // zero.
      for (; k < 64; k++) {
        block[k] = 0;
      }
      break;
    }
    int run = sym >> 4;
    int size = sym & 0x0F;
    k += run;
    // T.81 Annex F: (run, size) with k+run >= 64 is invalid.
    if (k >= 64) {
      return GIMG_ERR_CORRUPT;
    }
    int ac = 0;
    if (size > 0) {
      ac = jpeg_bitstream_read_bits(bs, size);
      if (ac < 0) {
        if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
          // T.81 B.2.2: decoders must not interpret padding as data; treat
          // underflow as EOB.
          for (; k < 64; k++) {
            block[k] = 0;
          }
          return GIMG_OK;
        }
        return GIMG_ERR_CORRUPT;
      }
      ac = jpeg_extend(ac, size);
    }
    block[k] = (int16_t)ac;
  }
  return GIMG_OK;
}

/** Progressive: decode DC only (Ss=0, Se=0). Ah=0: initial (size + bits).
 *  T.81 Annex G.1.1.1: point transform Pt = Al; decoded value is DIFF with
 *  low Al bits zero; we store (diff << al) so refinement scans can add low
 * bits. If out_sym and out_diff are non-NULL, they receive the decoded symbol
 * and diff (for TRACE_JPEG_DC_SYMBOLS). When trace_all, log every step
 * (position, sym, bits, computation). is_last_block: when 1, underflow is
 * treated as DC size 0 (T.81 B.2.2 does not specify padding value; supports 0-
 * or 1-bit padding from third-party encoders). */
GIMG_NODISCARD GIMG_Result jpeg_decode_block_progressive_dc(gimg_jpeg_bitstream_t * bs,
    const gimg_jpeg_huff_table_t * dc_tbl, int16_t * block,
    int16_t * dc_predictor, int al, int is_last_block) {
  int sym = jpeg_huff_decode(bs, dc_tbl);
  if (sym < 0) {
    if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
      sym = 0; // Segment ended before byte boundary; treat as DC size 0 (no
               // extra bits).
    }
    else {
      return GIMG_ERR_CORRUPT;
    }
  }
  // Same bound as the sequential decoder: the DC category comes from the
  // Huffman table and must be a category, not an arbitrary byte
  // (T.81 F.1.2.1 Table F.1).
  int nbits = sym;
  if (nbits > 15) {
    return GIMG_ERR_CORRUPT;
  }
  int diff = 0;
  if (nbits > 0) {
    diff = jpeg_bitstream_read_bits(bs, nbits);
    if (diff < 0) {
      if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
        diff = 0; // Padding / end of segment; treat as 0.
      }
      else {
        return GIMG_ERR_CORRUPT;
      }
    }
    diff = jpeg_extend(diff, nbits);
  }
  *dc_predictor += (int16_t)GIMG_JPEG_LSHIFT(diff, al);
  block[0] = *dc_predictor;
  return GIMG_OK;
}

/** Progressive DC refinement (Ss=0, Se=0, Ah>0): one bit per block.
 *  T.81 Annex G.1.1.2.1: refinement scan codes "the least significant bit of
 * the point transformed DC coefficients" — the bit at position Al in the scan
 * header. Decoder places that bit into the coefficient: block[0] |= (bit <<
 * Al). (Al is 0-based in the scan; for first refinement pass Ah=1, Al=0 we set
 * bit 0.) When trace_all, log DC_REFINE_ENTER, DC_REFINE_BIT, DC_REFINE_VALUE.
 *  is_last_block: when 1, underflow treated as 0 (T.81 B.2.2 padding
 * unspecified). */
GIMG_NODISCARD GIMG_Result jpeg_decode_block_progressive_dc_refine(gimg_jpeg_bitstream_t * bs,
    int16_t * block, int16_t * dc_predictor, unsigned int al,
    int is_last_block) {
  int b = jpeg_bitstream_read_bit(bs);
  if (b < 0) {
    if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
      b = 0; // Segment ended; treat as 0 (do not assume padding value).
    }
    else {
      return GIMG_ERR_CORRUPT;
    }
  }
  if (al <= 15u && (b & 1)) {
    block[0] = (int16_t)((uint16_t)(unsigned)block[0] | (1u << al));
  }
  *dc_predictor = block[0];
  return GIMG_OK;
}

/** Progressive AC initial (Ah=0): decode band [ss, se], store (value << al).
 * Algorithm: Huffman (run,size), EOB/(r,0)/ZRL; extend value, place at k;
 * repeat. T.81 Annex G: (0,0)=EOB; (15,0)=ZRL (16 zero coeffs); (r,0) r=1..14 =
 * EOB with run length EOBRUN = 2^r + next r bits (then skip EOBRUN-1 following
 * blocks). If out_eobrun is non-NULL we implement EOBRUN; else (r,0) r!=15 is
 * error. If do_trace, emit TRACE_JPEG_AC_SYMBOLS [block=N] run=X size=Y val=Z
 * or EOB. trace_block_id: when >= 0 and do_trace, prefix lines with "block=N ".
 *  trace_scan_idx: when do_trace and TRACE_AC_COMPARE=1, emit canonical
 *  "AC_INITIAL scan=N block=B ..." for compare_progressive_trace.py.
 *  When trace_all, log every step: AC_INITIAL_HUFF_ENTER/EXIT,
 * EOB/ZRL/EOBRUN/COEFF. is_last_block: when 1, underflow treated as EOB (T.81
 * B.2.2 padding unspecified). */
GIMG_NODISCARD GIMG_Result jpeg_decode_block_progressive_ac_initial(gimg_jpeg_bitstream_t * bs,
    const gimg_jpeg_huff_table_t * ac_tbl, int16_t * block, int ss, int se,
    int al, unsigned int * out_eobrun, int is_last_block) {
  int k = ss;
  // T.81 Annex G: at start of block, if EOBRUN > 0 this block is all-zero in
  // band.
  if (out_eobrun && *out_eobrun > 0) {
    for (k = ss; k <= se; k++) {
      block[k] = 0;
    }
    (*out_eobrun)--;
    return GIMG_OK;
  }
  while (k <= se) {
    // Use first_match_only=0 (longest-match) for progressive AC initial: the
    // standard table can have EOB as a prefix of a longer codeword;
    // longest-match reads the full codeword (T.81 Annex G).
    int sym = jpeg_huff_decode(bs, ac_tbl);
    if (sym < 0) {
      if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
        sym =
            0; // Segment ended; treat as EOB (T.81 B.2.2 padding unspecified).
      }
      else {
        return GIMG_ERR_CORRUPT;
      }
    }
    int run = sym >> 4;
    int size = sym & 0x0F;
    if (sym == 0) {
      for (; k <= se; k++) {
        block[k] = 0;
      }
      break;
    }
    // T.81 Annex G: (0,0)=EOB; (15,0)=ZRL; (r,0) r=1..14 = EOB with run 2^r + r
    // bits.
    if (size == 0) {
      if (run != 15) {
        if (out_eobrun && run >= 1 && run <= 14) {
          // EOB run: EOBRUN = 2^r + next r bits (T.81 Annex G).
          unsigned int eobrun = 1u << (unsigned)run;
          if (run > 0) {
            int rbits = jpeg_bitstream_read_bits(bs, run);
            if (rbits < 0) {
              if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
                rbits = 0; // T.81 B.2.2: segment end; treat as 0.
              }
              else {
                return GIMG_ERR_CORRUPT;
              }
            }
            eobrun += (unsigned int)rbits;
          }
          // T.81 G.1.2.2: EOBRUN counts the blocks the run covers *including*
          // this one, which is zeroed just below.  What carries to the blocks
          // that follow is therefore one less.  Storing the full count zeroed
          // one block too many for every EOB run, and the symbols belonging to
          // that block were never read - the scan then ended with bits to
          // spare and every later scan, which depends on these coefficients,
          // decoded against the wrong block state.
          *out_eobrun = eobrun - 1u;
          for (; k <= se; k++) {
            block[k] = 0;
          }
          break;
        }
        // Unreachable as the decoder is called today, and kept anyway.  The
        // branch above needs out_eobrun, 1 <= run <= 14; the only caller
        // (jpeg_entropy.c) always passes &eobrun, run == 0 with size == 0 is
        // EOB and was handled at the top of the loop, and run == 15 is the ZRL
        // case just below - so run is always in range and this is dead.  It
        // stops being dead the moment a second caller passes NULL, which is
        // what it is here to catch.
        return GIMG_ERR_CORRUPT; // (r,0) r!=15 without EOBRUN support.
      }
      // ZRL: 16 zero coefficients (T.81 Annex G).
      k += 16;
      if (k > se) {
        for (int i = k - 16; i <= se; i++) {
          block[i] = 0;
        }
        break;
      }
      continue;
    }
    k += run;
    if (k > se) {
      for (int i = k - run; i <= se; i++) {
        block[i] = 0;
      }
      if (size > 0 && jpeg_bitstream_read_bits(bs, size) < 0) {
        if (!jpeg_bitstream_last_block_short(bs, is_last_block)) {
          return GIMG_ERR_CORRUPT;
        }
      }
      break;
    }
    int ac = 0;
    if (size > 0) {
      ac = jpeg_bitstream_read_bits(bs, size);
      if (ac < 0) {
        if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
          ac = 0; // T.81 B.2.2: segment end; treat as 0.
        }
        else {
          return GIMG_ERR_CORRUPT;
        }
      }
      ac = jpeg_extend(ac, size);
    }
    block[k] = (int16_t)GIMG_JPEG_LSHIFT(ac, al);
    k++;
  }
  return GIMG_OK;
}

/** Progressive AC refinement (Ah!=0). Decoding per ITU-T T.81 | ISO/IEC 10918-1
 *  Annex G.1.2.2 and Figure G.7.
 *
 *  Figure G.7: decode (run, size=1) symbol, read one refinement bit for the
 *  newly-nonzero coefficient, then advance (skip run zeros; for each
 *  already-nonzero read one correction bit). Bitstream order:
 *  [run code][refinement bit][correction bits for already-nz in run], then next
 *  symbol or EOB. G.1.2.2: newly nonzero — bit is sign (1 = +, 0 = −),
 * magnitude at Al is 1; already-nonzero — correction bit 1 means the Al-th bit
 * of the magnitude is 1; only add 2^Al when that bit is not already set
 * (successive approximation). 0 = leave unchanged. After EOB, read one
 * correction bit per already-nonzero from current k to end of band (G.1.2.2).
 *  When do_trace and trace_block_id >= 0, prefix lines with "block=N " for ref.
 *  When trace_all is 1, log every decoding step.
 *  is_last_block: when 1, underflow treated as EOB or 0 (T.81 B.2.2 padding
 * unspecified).
 * Summary: one refinement bit per coefficient in band [ss,se]; (r,0)+EOBRUN for
 * skipped blocks; then correction bits for already-nonzero coeffs (T.81
 * G.1.2.2). */
GIMG_NODISCARD GIMG_Result jpeg_decode_block_progressive_ac_refine(gimg_jpeg_bitstream_t * bs,
    const gimg_jpeg_huff_table_t * ac_tbl, int16_t * block, int ss, int se,
    int al, unsigned int * out_eobrun, int is_last_block) {
  // Each guard below that answers jpeg_bitstream_last_block_short() is the
  // last-block tolerance: the scan's data ran out inside its final block, the
  // rest of the block is taken as zero, and the guard records it for the
  // scan's caller to report.  The zero-fill option needs no guard here: with
  // it on, jpeg_bitstream_read_bit() and jpeg_huff_decode() never return a
  // negative value, so none of these is reached.
  //
  // T.81: AC band is [Ss, Se] with 1 <= Ss <= Se <= 63. Clamp to prevent
  // overrun.
  //
  // Neither clamp fires today, and both are deliberate.  The scan header is
  // validated before any of this runs: jpeg_load.c rejects Se > 63 outright,
  // and rejects Ss == 0 with Se != 0, so a scan that reaches an AC decoder at
  // all has 1 <= Ss <= Se <= 63.  That invariant lives in another file, and
  // what it protects here is the index into a 64-entry block; keeping the
  // clamp means a change to that validation cannot turn into an out-of-bounds
  // write in this one.  They are uncovered because they are unreachable, not
  // because nothing tests the band.
  if (se > 63) {
    se = 63;
  }
  if (ss < 1) {
    ss = 1;
  }
  int bitpos = (al >= 0 && al <= 15) ? al : 0;
  int k = ss;

  // T.81 G.1.2.3: an EOB run spans whole blocks, exactly as it does in an
  // AC-initial scan.  A block covered by a running EOB still carries one
  // correction bit for each coefficient already nonzero in the band - the run
  // says "no new coefficients here", not "no bits here".  This decoder used to
  // read the run length and throw it away ("EOBRUN value not needed for
  // single-block decode"), which is only ever right when every run has length
  // one.  Any longer run left the following blocks reading bits that belonged
  // to a later block, and the scan desynchronized from there on.
  if (out_eobrun && *out_eobrun > 0) {
    (*out_eobrun)--;
    for (; k <= se; k++) {
      if (block[k] == 0) {
        continue;
      }
      int rbit = jpeg_bitstream_read_bit(bs);
      if (rbit < 0) {
        if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
          rbit = 0; // T.81 B.2.2: padding bit value is unspecified.
        }
        else {
          return GIMG_ERR_CORRUPT;
        }
      }
      if ((rbit & 1) && (block[k] & (1 << bitpos)) == 0) {
        int16_t delta =
            (int16_t)(block[k] >= 0 ? (1 << bitpos) : -(1 << bitpos));
        block[k] += delta;
      }
    }
    return GIMG_OK;
  }

  while (k <= se) {
    // Break-the-circle: log start of first two blocks (position + nz count).
    // T.81 Annex F / Table K.6: AC refinement uses 17-symbol table; decode
    // first matching codeword only (no longest-match, no EOB peeking).
    int sym = jpeg_huff_decode(bs, ac_tbl);
    if (sym < 0) {
      if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
        break; // Segment ended; treat as EOB (T.81 B.2.2 padding unspecified).
      }
      // T.81 B.2.4: entropy-coded segment ends at the next marker.
      return GIMG_ERR_CORRUPT;
    }
    if (sym == 0) {
      // T.81 Annex G.1.2.2 / libjpeg jdphuff: after EOB we set EOBRUN and break
      // from the symbol loop; then read one correction bit per already-nonzero
      // coefficient in the band [k,Se]. So we read correction bits here.
      for (; k <= se; k++) {
        if (block[k] != 0) {
          int rbit = jpeg_bitstream_read_bit(bs);
          if (rbit < 0) {
            if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
              rbit = 0; // T.81 B.2.2 / recovery: treat as 0.
            }
            else {
              return GIMG_ERR_CORRUPT;
            }
          }
          if (rbit & 1) {
            // T.81 Annex G.1.2.2: correction bit 1 = Al-th bit of magnitude is
            // 1; only add when that bit is not already set (successive
            // approximation).
            if ((block[k] & (1 << bitpos)) == 0) {
              int16_t delta =
                  (int16_t)(block[k] >= 0 ? (1 << bitpos) : -(1 << bitpos));
              block[k] += delta;
            }
          }
        }
      }
      break;
    }
    int run = sym >> 4;
    int size = sym & 15;
    if (size != 0) {
      int b = jpeg_bitstream_read_bit(bs);
      if (b < 0) {
        if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
          b = 0; // T.81 B.2.2 / recovery: treat as 0.
        }
        else {
          return GIMG_ERR_CORRUPT;
        }
      }
      // Advance from k: skip run zeros; for each already-nonzero read one
      // correction bit.
      while (run >= 0 && k <= se) {
        if (block[k] == 0) {
          if (--run < 0) {
            break;
          }
        }
        else {
          int rbit = jpeg_bitstream_read_bit(bs);
          if (rbit < 0) {
            if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
              rbit = 0; // T.81 B.2.2 / recovery: treat as 0.
            }
            else {
              return GIMG_ERR_CORRUPT;
            }
          }
          // T.81 Annex G.1.2.2: correction bit 1 = Al-th bit of magnitude is 1;
          // only add when that bit is not already set (successive
          // approximation).
          if (rbit & 1) {
            if ((block[k] & (1 << bitpos)) == 0) {
              int16_t delta =
                  (int16_t)(block[k] >= 0 ? (1 << bitpos) : -(1 << bitpos));
              block[k] += delta;
            }
          }
        }
        k++;
      }
      if (k > se) {
        // The run asked for more still-zero coefficients than the band holds.
        // libjpeg tolerates this (its zigzag table is padded so the index
        // clamps to 63) rather than rejecting the file, so do the same: put the
        // new coefficient in the last position of the band and carry on.
        k = se;
      }
      // Newly nonzero: refinement bit is the sign (1 = +, 0 = −); magnitude at
      // Al is 1.
      //
      // Unreachable behind the clamp directly above, which has just pulled k
      // down to se, and k only ever counts up from ss.  Kept because it is the
      // last thing between a crafted run length and block[k]: the clamp is an
      // arithmetic argument, and this is the check that does not depend on it
      // being right.
      if (k > se || k < ss) {
        return GIMG_ERR_CORRUPT;
      }
      {
        int16_t val = (int16_t)((b & 1) ? (1 << bitpos) : -(1 << bitpos));
        block[k] = val;
      }
      k++;
    }
    else {
      // size==0: T.81 Annex G.1.2.2 — (r,0) is either EOB run (r < 15) or ZRL
      // (r == 15). Spec defines (r,0) for r < 15 as EOB run with run length 2^r
      // + (r appended bits).
      if (run != 15) {
        // EOB run: consume r appended bits, then correction bits for nonzero in
        // band.
        // EOBRUN = 2^r + the r appended bits (T.81 G.1.2.3).  This block is
        // the first of the run, so the rest carries to later blocks.
        unsigned int eobrun_extra = 0u;
        int eobrun_bits = run;
        if (eobrun_bits > 0) {
          for (int bi = 0; bi < eobrun_bits; bi++) {
            int b = jpeg_bitstream_read_bit(bs);
            if (b < 0) {
              // The last-block tolerance, as in the AC-initial decoder: in
              // the scan's last block the run's length covers no further
              // block, so the missing bits change nothing.  This used to
              // refuse the scan, the one shortfall in the last block that
              // did.
              if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
                b = 0;
              }
              else {
                return GIMG_ERR_CORRUPT;
              }
            }
            eobrun_extra = (eobrun_extra << 1) | (unsigned int)(b & 1);
          }
        }
        if (out_eobrun) {
          unsigned int eobrun_val =
              (1u << (unsigned int)run) + eobrun_extra;
          *out_eobrun = eobrun_val - 1u; // this block is the first of the run
        }
        for (; k <= se; k++) {
          if (block[k] != 0) {
            int rbit = jpeg_bitstream_read_bit(bs);
            if (rbit < 0) {
              if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
                rbit = 0; // T.81 B.2.2 / recovery: treat as 0.
              }
              else {
                return GIMG_ERR_CORRUPT;
              }
            }
            if (rbit & 1) {
              if ((block[k] & (1 << bitpos)) == 0) {
                int16_t delta =
                    (int16_t)(block[k] >= 0 ? (1 << bitpos) : -(1 << bitpos));
                block[k] += delta;
              }
            }
          }
        }
        break; // EOB: done with this block
      }
      // run == 15: ZRL.  T.81 G.1.2.3: skip 16 coefficients that are still
      // zero at this precision - and read one correction bit for every
      // already-nonzero coefficient passed along the way, exactly as the
      // run-skip above does.  libjpeg routes ZRL through that same loop for
      // this reason.  Skipping the nonzeroes silently, as this did, drops one
      // bit per nonzero coefficient and desynchronizes the rest of the scan;
      // chroma refinement, which is dense in ZRL, never survived it.
      int left = 16;
      while (left > 0 && k <= se) {
        if (block[k] == 0) {
          left--;
        }
        else {
          int rbit = jpeg_bitstream_read_bit(bs);
          if (rbit < 0) {
            if (jpeg_bitstream_last_block_short(bs, is_last_block)) {
              rbit = 0; // T.81 B.2.2: padding bit value is unspecified.
            }
            else {
              return GIMG_ERR_CORRUPT;
            }
          }
          if ((rbit & 1) && (block[k] & (1 << bitpos)) == 0) {
            int16_t delta =
                (int16_t)(block[k] >= 0 ? (1 << bitpos) : -(1 << bitpos));
            block[k] += delta;
          }
        }
        k++;
      }
    }
    // Break-the-circle: log position after first symbol of block 0 (before next
    // Huffman decode). If (0,5) then next bit is 6th; if (0,4) we're one bit
    // short.
  }
  return GIMG_OK;
}
