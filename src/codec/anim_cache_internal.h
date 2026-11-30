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
 * The canvas cache the animation decoders (GIF, APNG, animated WebP) share.
 *
 * A frame of these formats is drawn on the canvas the frames before it left,
 * so decoding frame i means drawing frames 0 to i, unless some earlier decode
 * left a canvas behind to start from.  The cache keeps two kinds of canvas:
 *
 * - **The head**: the canvas the last decode ended on, which is the input to
 *   the frame after the one it returned.  A forward walk - the order every
 *   player uses - starts each frame from it and draws one frame.  It moves
 *   forward only, except that frame 0 always replaces it (a looping player
 *   starts over there), so two walks in opposite directions do not take turns
 *   dragging it back.
 * - **Checkpoints**: the canvas that is the input to frame j*k, for j = 1,
 *   2, ..., where k = ceil(sqrt(N)) for an N-frame file, so there are fewer
 *   than sqrt(N) of them.  A decode takes one at each such frame it draws
 *   through on its way to the frame asked for, and a decode of frame i starts
 *   from the head or from the checkpoint at or below i, whichever is later.
 *   Once the checkpoint below i exists, frame i costs at most k frame draws,
 *   in any order of access; a reverse walk of N frames costs about
 *   N + N(k+1)/2 frame draws instead of N(N+1)/2.  A forward walk draws one
 *   frame at a time and passes through no such frame, so it takes none: the
 *   memory is only spent by an order of access that needs it.
 * - **The window** (GIMG_Decode_Options.anim_backward =
 *   GIMG_ANIM_BACKWARD_WINDOW only): the canvases that are the inputs to the
 *   frames between one checkpoint's frame c and the next, c + 1 to
 *   c + k - 1.  A decode under that option that draws from below its frame
 *   keeps the inputs it passes in its own stretch (frames past c and before
 *   the one it returns), so the next decode of a reverse walk finds the input
 *   to its frame there and draws one frame: about 2N frame draws for the
 *   walk instead of N(k+1)/2, for at most k - 1 more canvases.  A decode
 *   under it whose frame is in another stretch empties the window first; a
 *   window entry that lends a WebP state is used up.  A forward walk passes
 *   no frame below its own, and fills none.
 *
 * What a canvas holds besides its pixels is the codec's: APNG keeps the
 * rectangle a frame that disposes to the previous content saved (`aux`, the
 * size of the canvas), WebP the VP8 sequence state a lossy inter frame reads
 * (`seq`, through gimg_anim_seq_ops_t), GIF the background setting the canvas
 * was drawn under (`key`) and WebP whether the frame before was a key frame
 * (`flag`).
 *
 * **It is an optimization and never an input.**  A canvas is only kept from a
 * prefix of frames that decoded, and drawing is deterministic, so a decode
 * that starts from one returns what a decode from nothing returns.  With it
 * goes the account of what drawing those frames recovered from: one log of
 * every frame's recoveries, kept in frame order for frames [0, log_frames),
 * shared by every canvas, which a decode that starts at frame s replays up to
 * s so that it reports (and under strict refuses) what a decode that drew
 * them would.  A canvas past log_frames is not used.
 *
 * **Memory.**  Every block goes through the document's allocator, so a decode
 * that takes one holds it under that decode's `max_memory`.  A checkpoint or
 * a window entry is only taken when the cap has room for it (asked without
 * recording a refusal), and together they never hold more than the share of
 * the `max_memory` of the decode that takes the latest one that its
 * GIMG_Decode_Options.anim_keep names (a quarter by default; none at
 * GIMG_ANIM_KEEP_NONE).  A checkpoint that needs room the window holds
 * empties the window.  At most the cache holds the head, fewer than sqrt(N)
 * checkpoints, k - 1 window entries, and the log (one GIMG_Diagnostic for
 * each recovery made in frames [0, log_frames)).
 *
 * **Failing to keep one only costs speed.**  Allocation, the cap, or another
 * thread holding the state a canvas needs: each means a decode starts from an
 * earlier canvas or from nothing.  So that a checkpoint can never be what
 * makes a decode fail, a decode that fails for memory (GIMG_ERR_OOM, or a
 * refusal by the cap) after it took checkpoints gives them back and runs
 * again without taking any (gimg_anim_pass_retry()), and one whose
 * diagnostics the caller's list then has no room for gives them back and
 * forwards the rest (gimg_anim_pass_forward()); the head and the log are only
 * written once the decode can no longer fail.  What
 * gimg_item_decode() does after the codec returns (the turn to an Exif
 * orientation) is made again with the cache cleared when it fails for
 * memory (gimg_anim_cache_clear()).
 *
 * **Threads.**  Every field after load is guarded by `lock`.  Canvases are
 * copied in and out under it; a WebP sequence state is moved out of the head
 * the decode that takes it owns it, and another finds it gone and starts
 * earlier), copied out of a checkpoint (which keeps its own) and moved out of
 * a window entry (which is then given back).
 */

#ifndef GHOTI_IO_GIMG_SRC_CODEC_ANIM_CACHE_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_CODEC_ANIM_CACHE_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/stream.h>
#include <ghoti.io/cutil/mutex.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One kept canvas. */
typedef struct {
  size_t next;           ///< The frame it is the input to; 0 when empty.
  uint32_t key;          ///< The codec's key (GIF: the background setting).
  int flag;              ///< The codec's flag (WebP: frame next-1 was a key).
  uint64_t pass;         ///< The decode pass that took it.
  unsigned char * canvas;
  size_t canvas_bytes;   ///< Length of `canvas`, and of `aux` when there is one.
  size_t stride;         ///< Row stride `canvas` was written with.
  unsigned char * aux;   ///< APNG's saved rectangle, or NULL.
  void * seq;            ///< WebP's sequence state, or NULL.
  size_t held;           ///< Bytes it holds: canvas, aux and seq.
} gimg_anim_snap_t;

/** How the cache handles a codec's sequence state (WebP's only). */
typedef struct {
  void (*destroy)(const GIMG_Allocator * alloc, void * seq);
  /** A copy of @p seq that shares nothing with it. */
  GIMG_Result (*clone)(
      const GIMG_Allocator * alloc, const void * seq, void ** out);
  /** What a clone of @p seq allocates, in total. */
  size_t (*bytes)(const void * seq);
} gimg_anim_seq_ops_t;

typedef struct {
  const GIMG_Allocator * allocator;
  const gimg_anim_seq_ops_t * seq_ops; ///< NULL: the codec has no state.
  size_t frame_count;  ///< Set by gimg_anim_cache_plan(); 0 until then.
  size_t interval;     ///< k: checkpoint j is the input to frame (j+1)*k.
  size_t slot_count;   ///< Checkpoints there is room for (0 when none).
  gimg_anim_snap_t * slots;
  size_t slots_held;   ///< Bytes the checkpoints hold together.
  /** The window: entry e is the input to frame window_base + e + 1. */
  gimg_anim_snap_t * window;
  size_t window_count; ///< Entries there is room for: k - 1 (0 when none).
  size_t window_base;  ///< The checkpoint frame (a multiple of k) it follows.
  size_t window_held;  ///< Bytes the window holds.
  gimg_anim_snap_t head;
  /** Every recovery frames [0, log_frames) make, in frame order. */
  GIMG_Diagnostic * log;
  size_t log_count;
  size_t log_capacity;
  size_t log_frames;
  uint64_t passes;     ///< Decode passes begun; numbers the next.
  bool lock_ready;     ///< `lock` was created.
  GCU_MUTEX_T lock;    ///< Guards every field above once load returns.
} gimg_anim_cache_t;

/**
 * Make the lock.  Called when the document state is made, before any path
 * that can free it, so that gimg_anim_cache_free() has one rule.  Failing to
 * make the lock leaves the cache off, which costs time and nothing else.
 */
void gimg_anim_cache_init(gimg_anim_cache_t * cache,
    const GIMG_Allocator * alloc, const gimg_anim_seq_ops_t * seq_ops);

/**
 * Size the checkpoints for @p frame_count frames, once load knows it.  The
 * slot table is taken here, through the document's allocator, so that no
 * decode has to; failing to take it leaves only the head.
 */
void gimg_anim_cache_plan(gimg_anim_cache_t * cache, size_t frame_count);

/** Release everything, the lock included. */
void gimg_anim_cache_free(gimg_anim_cache_t * cache);

/** Forget the head, so that the next decode does not start from it (the GIF
 * writer, which walks a document forward twice). */
void gimg_anim_cache_forget_head(gimg_anim_cache_t * cache);

/**
 * Give back everything the cache holds: the head, the checkpoints and the
 * log.  For a call that ran out of memory after a decode filled the cache
 * inside its cap (gimg_item_decode() turning the raster to its orientation):
 * the blocks were optional, and that call is made again without them.
 * @return Whether the cache held anything.
 */
bool gimg_anim_cache_clear(gimg_anim_cache_t * cache);

/** k, the checkpoint interval for @p frame_count frames: ceil(sqrt(N)). */
size_t gimg_anim_cache_interval(size_t frame_count);

/** One decode's use of the cache. */
typedef struct {
  gimg_anim_cache_t * cache; ///< NULL: the decode uses none.
  uint64_t id;
  bool store;           ///< Whether it may take canvases.
  size_t taken;         ///< Checkpoints and window entries it took.
  size_t cap;           ///< Most bytes checkpoints and window may hold.
  bool window;          ///< Whether it fills the window (anim_backward).
  size_t target;        ///< The frame it returns (set by resume).
  bool refused_before;  ///< Whether the budget had refused one already.
} gimg_anim_pass_t;

/**
 * The most the checkpoints and the window may hold for a decode whose
 * `max_memory` (resolved: GIMG_DEFAULT_MAX_MEMORY for 0) is @p max_memory and
 * whose GIMG_Decode_Options.anim_keep is @p keep: 0 at GIMG_ANIM_KEEP_NONE,
 * GIMG_LIMIT_NONE when @p max_memory is, otherwise the share (a quarter at
 * GIMG_ANIM_KEEP_DEFAULT) rounded down, computed without overflow.
 */
size_t gimg_anim_keep_cap(size_t max_memory, uint8_t keep);

/**
 * Begin a decode.  @p cache NULL, not planned for more than one frame, or
 * without its lock gives a pass that uses no cache.  @p options are the
 * decode's, or NULL: the max_memory of their limits and their anim_keep set
 * the ceiling (gimg_anim_keep_cap()), and their anim_backward whether the
 * pass fills the window.
 */
void gimg_anim_pass_begin(gimg_anim_pass_t * pass, gimg_anim_cache_t * cache,
    const GIMG_Decode_Options * options);

/**
 * After an attempt ended with @p r: whether to make it again.  Yes only when
 * it failed for memory (GIMG_ERR_OOM, or the cap refused an allocation during
 * it) and it took checkpoints, which might be why: they are then freed, the
 * refusal is forgotten, and the pass takes no more.  The caller discards what
 * the attempt produced (pixels, diagnostics) and runs it again.
 */
bool gimg_anim_pass_retry(gimg_anim_pass_t * pass, GIMG_Result r);

/**
 * gimg_diag_forward() of @p from to @p to, for after an attempt succeeded:
 * when the caller's list cannot take them and the pass took checkpoints,
 * those are given back (the pass takes no more) and the rest are forwarded
 * again, so that a list the checkpoints left no room for still fills.
 */
GIMG_NODISCARD GIMG_Result gimg_anim_pass_forward(gimg_anim_pass_t * pass,
    GIMG_Diagnostics * to, const GIMG_Diagnostics * from);

/** What a codec says about starting at frame @p next: 0 it cannot,
 * GIMG_ANIM_FROM_CANVAS from the canvas alone, GIMG_ANIM_FROM_SEQ only with
 * the sequence state kept with it. */
#define GIMG_ANIM_FROM_CANVAS 1
#define GIMG_ANIM_FROM_SEQ 2
typedef int (*gimg_anim_usable_fn)(const void * ctx, size_t next);

/** The decode's canvas, which a kept one is copied into. */
typedef struct {
  unsigned char * canvas;
  size_t canvas_bytes;
  size_t stride;
  unsigned char * aux;        ///< Receives a kept `aux`; NULL if none.
  uint32_t key;
  gimg_anim_usable_fn usable; ///< NULL: every canvas is usable alone.
  const void * ctx;
} gimg_anim_view_t;

/**
 * Start frame @p index from the latest kept canvas at or below it: copy it
 * into @p view, replay the log's recoveries for the frames under it to
 * @p replay_to (whose diagnostics the decode collects), and say where it
 * stands.
 *
 * @param out_start The first frame left to draw; 0 when nothing was kept.
 * @param out_flag The kept canvas's flag (0 when none).
 * @param out_seq The sequence state to continue from, the caller's to own,
 *   or NULL (none needed, or nothing kept).
 * @return What the replay returned: GIMG_OK, or the strict refusal of a
 *   recovery.  The out parameters are set either way.
 */
GIMG_NODISCARD GIMG_Result gimg_anim_cache_resume(gimg_anim_pass_t * pass, size_t index,
    const gimg_anim_view_t * view, const GIMG_Decode_Options * replay_to,
    size_t * out_start, int * out_flag, void ** out_seq);

/**
 * Whether the decode should keep the canvas it is about to draw frame @p f
 * on (@p view): @p f is a checkpoint's frame, that checkpoint is empty or was
 * drawn under another key or size, and @p bytes more (everything the
 * checkpoint would hold) fit the ceiling with the other checkpoints; or the
 * pass fills the window, @p f is below its frame in the same stretch between
 * checkpoints, that entry is empty, and @p bytes fit beside everything else.
 */
bool gimg_anim_cache_wants(const gimg_anim_pass_t * pass, size_t f,
    const gimg_anim_view_t * view, size_t bytes);

/**
 * Keep the canvas that is the input to frame @p f, which the decode holds in
 * @p view (`aux` too, when the codec has one and @p with_aux), with a copy of
 * @p seq when it is not NULL, as a checkpoint or a window entry
 * (gimg_anim_cache_wants()).  Copies everything; the caller keeps its own.
 * Each copy is taken only when the cap has room for it.
 */
void gimg_anim_cache_checkpoint(gimg_anim_pass_t * pass, size_t f, int flag,
    const gimg_anim_view_t * view, bool with_aux, const void * seq);

/**
 * The decode of frame @p index succeeded and can no longer fail: extend the
 * log with the recoveries in @p d (what drawing its frames recovered from, in
 * frame order: those replayed from the log may be among them, and entries of
 * no frame are passed over; anything about the returned raster rather than a
 * frame must not be), and keep the canvas that is the input to frame
 * @p index + 1 as the head.  @p view holds it (`aux` when @p with_aux);
 * @p prepare, when not NULL, is applied to the copy first (GIF disposes the
 * frame on it).  @p seq, when not NULL, is the decode's own state, handed
 * over: the head keeps it or it is destroyed.  A pass with no cache cannot
 * take it, and its caller passes NULL.
 */
void gimg_anim_cache_finish(gimg_anim_pass_t * pass, size_t index, int flag,
    const gimg_anim_view_t * view, bool with_aux,
    void (*prepare)(void * ctx, unsigned char * copy), void * prepare_ctx,
    void * seq, const GIMG_Diagnostics * d);

/** What the cache holds now: checkpoints kept, their bytes, and the frame
 * the head is the input to (0 when none).  For tests. */
void gimg_anim_cache_stats(gimg_anim_cache_t * cache, size_t * out_checkpoints,
    size_t * out_checkpoint_bytes, size_t * out_head_next);

/** What the window holds now: entries kept and their bytes.  For tests. */
void gimg_anim_cache_window_stats(gimg_anim_cache_t * cache,
    size_t * out_entries, size_t * out_bytes);

/** The cache of a document loaded by the GIF, PNG (APNG only) or WebP
 * codec, or NULL.  For tests (anim_cache_doc.c). */
gimg_anim_cache_t * gimg_anim_cache_of(const GIMG_Doc * doc);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_CODEC_ANIM_CACHE_INTERNAL_H
