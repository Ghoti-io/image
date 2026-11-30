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
 * The animation canvas cache: the head and the checkpoints.  The design, and
 * what it costs and holds, is in anim_cache_internal.h.
 */

#include <ghoti.io/image/macros.h>

#include <string.h>

#include "../core/alloc_internal.h"
#include "../core/budget_internal.h"
#include "anim_cache_internal.h"
#include "codec_internal.h"

size_t gimg_anim_cache_interval(size_t frame_count) {
  // ceil(sqrt(n)), by integers: the smallest k with k >= ceil(n / k), which
  // is the smallest with k * k >= n.  A search, because it runs once a load
  // and a float square root would need checking at the edges anyway.  No
  // product is formed, so nothing overflows.  The search stops at 2^32 - 1,
  // which is short of ceil(sqrt(n)) only for n past (2^32 - 1)^2 frames.
  if (frame_count <= 1u) {
    return 1u;
  }
  size_t lo = 1u;
  size_t hi = frame_count;
  if (hi > (size_t)UINT32_MAX) {
    hi = (size_t)UINT32_MAX;
  }
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2u;
    const size_t up = frame_count / mid + (frame_count % mid != 0u);
    if (mid >= up) {
      hi = mid;
    }
    else {
      lo = mid + 1u;
    }
  }
  return lo;
}

size_t gimg_anim_keep_cap(size_t max_memory, uint8_t keep) {
  if (keep == GIMG_ANIM_KEEP_NONE) {
    return 0u;
  }
  if (max_memory == GIMG_LIMIT_NONE) {
    return GIMG_LIMIT_NONE;
  }
  // The share rounded down, by parts so that nothing overflows: with
  // m = 100q + r, floor(m * p / 100) = q * p + floor(r * p / 100).  At the
  // default of 25 it is floor(m / 4), the quarter it always was.
  const size_t p = keep == GIMG_ANIM_KEEP_DEFAULT ? 25u : (size_t)keep;
  return (max_memory / 100u) * p + (max_memory % 100u) * p / 100u;
}

void gimg_anim_cache_init(gimg_anim_cache_t * cache,
    const GIMG_Allocator * alloc, const gimg_anim_seq_ops_t * seq_ops) {
  memset(cache, 0, sizeof(*cache));
  cache->allocator = gimg_alloc_or_default(alloc);
  cache->seq_ops = seq_ops;
  cache->interval = 1u;
  cache->lock_ready = (GCU_MUTEX_CREATE(cache->lock) == 0);
}

void gimg_anim_cache_plan(gimg_anim_cache_t * cache, size_t frame_count) {
  cache->frame_count = frame_count;
  cache->interval = gimg_anim_cache_interval(frame_count);
  cache->slot_count = 0u;
  if (frame_count < 3u || !cache->lock_ready) {
    return;
  }
  // Checkpoint j is the input to frame (j+1)*k, for every such frame there
  // is: (N-1)/k of them, which is below sqrt(N) because k is not.
  const size_t slots = (frame_count - 1u) / cache->interval;
  if (slots == 0u) {
    return;
  }
  cache->slots = (gimg_anim_snap_t *)gimg_calloc(
      cache->allocator, slots, sizeof(gimg_anim_snap_t));
  if (cache->slots) {
    cache->slot_count = slots;
  }
  // The window's table: one entry for each frame between two checkpoints'.
  // Taken here for the same reason, and without it there is no window.
  if (cache->interval >= 2u) {
    cache->window = (gimg_anim_snap_t *)gimg_calloc(
        cache->allocator, cache->interval - 1u, sizeof(gimg_anim_snap_t));
    if (cache->window) {
      cache->window_count = cache->interval - 1u;
    }
  }
}

static void snap_release(gimg_anim_cache_t * cache, gimg_anim_snap_t * s) {
  gimg_free(cache->allocator, s->canvas);
  gimg_free(cache->allocator, s->aux);
  if (s->seq && cache->seq_ops) {
    cache->seq_ops->destroy(cache->allocator, s->seq);
  }
  memset(s, 0, sizeof(*s));
}

/** Give back every window entry; whether there was one.  Under the lock (or
 * where nothing else can reach the cache). */
static bool window_release(gimg_anim_cache_t * cache) {
  bool held = false;
  for (size_t e = 0; e < cache->window_count; e++) {
    if (cache->window[e].next) {
      held = true;
      snap_release(cache, &cache->window[e]);
    }
  }
  cache->window_held = 0u;
  return held;
}

void gimg_anim_cache_free(gimg_anim_cache_t * cache) {
  if (!cache) {
    return;
  }
  for (size_t j = 0; j < cache->slot_count; j++) {
    snap_release(cache, &cache->slots[j]);
  }
  gimg_free(cache->allocator, cache->slots);
  (void)window_release(cache);
  gimg_free(cache->allocator, cache->window);
  snap_release(cache, &cache->head);
  gimg_free(cache->allocator, cache->log);
  if (cache->lock_ready) {
    GCU_MUTEX_DESTROY(cache->lock);
  }
  memset(cache, 0, sizeof(*cache));
}

void gimg_anim_cache_forget_head(gimg_anim_cache_t * cache) {
  if (!cache || !cache->lock_ready) {
    return;
  }
  gimg_anim_snap_t stale;
  GCU_MUTEX_LOCK(cache->lock);
  stale = cache->head;
  memset(&cache->head, 0, sizeof(cache->head));
  GCU_MUTEX_UNLOCK(cache->lock);
  snap_release(cache, &stale);
}

bool gimg_anim_cache_clear(gimg_anim_cache_t * cache) {
  if (!cache || !cache->lock_ready) {
    return false;
  }
  bool held = false;
  gimg_anim_snap_t head;
  GIMG_Diagnostic * log;
  GCU_MUTEX_LOCK(cache->lock);
  head = cache->head;
  memset(&cache->head, 0, sizeof(cache->head));
  log = cache->log;
  held = head.next != 0u || log != NULL;
  cache->log = NULL;
  cache->log_count = 0u;
  cache->log_capacity = 0u;
  cache->log_frames = 0u;
  for (size_t j = 0; j < cache->slot_count; j++) {
    if (cache->slots[j].next) {
      held = true;
      snap_release(cache, &cache->slots[j]);
    }
  }
  cache->slots_held = 0u;
  if (window_release(cache)) {
    held = true;
  }
  GCU_MUTEX_UNLOCK(cache->lock);
  snap_release(cache, &head);
  gimg_free(cache->allocator, log);
  return held;
}

void gimg_anim_cache_stats(gimg_anim_cache_t * cache, size_t * out_checkpoints,
    size_t * out_checkpoint_bytes, size_t * out_head_next) {
  size_t n = 0;
  size_t bytes = 0;
  size_t head = 0;
  if (cache && cache->lock_ready) {
    GCU_MUTEX_LOCK(cache->lock);
    for (size_t j = 0; j < cache->slot_count; j++) {
      if (cache->slots[j].next) {
        n++;
      }
    }
    bytes = cache->slots_held;
    head = cache->head.next;
    GCU_MUTEX_UNLOCK(cache->lock);
  }
  if (out_checkpoints) {
    *out_checkpoints = n;
  }
  if (out_checkpoint_bytes) {
    *out_checkpoint_bytes = bytes;
  }
  if (out_head_next) {
    *out_head_next = head;
  }
}

void gimg_anim_cache_window_stats(gimg_anim_cache_t * cache,
    size_t * out_entries, size_t * out_bytes) {
  size_t n = 0;
  size_t bytes = 0;
  if (cache && cache->lock_ready) {
    GCU_MUTEX_LOCK(cache->lock);
    for (size_t e = 0; e < cache->window_count; e++) {
      if (cache->window[e].next) {
        n++;
      }
    }
    bytes = cache->window_held;
    GCU_MUTEX_UNLOCK(cache->lock);
  }
  if (out_entries) {
    *out_entries = n;
  }
  if (out_bytes) {
    *out_bytes = bytes;
  }
}

void gimg_anim_pass_begin(gimg_anim_pass_t * pass, gimg_anim_cache_t * cache,
    const GIMG_Decode_Options * options) {
  memset(pass, 0, sizeof(*pass));
  if (!cache || !cache->lock_ready || cache->frame_count < 2u) {
    return;
  }
  pass->cache = cache;
  pass->store = true;
  // The decode's own cap, as gimg_item_decode() resolved it, and the share
  // of it the caller lets the document keep (a quarter unless asked), so that
  // by default what a document keeps between decodes is never most of what
  // one decode may use.
  const GIMG_Limits * limits = options ? options->limits : NULL;
  size_t cap = limits ? limits->max_memory : 0u;
  if (cap == 0u) {
    cap = GIMG_DEFAULT_MAX_MEMORY;
  }
  pass->cap = gimg_anim_keep_cap(
      cap, options ? options->anim_keep : (uint8_t)GIMG_ANIM_KEEP_DEFAULT);
  pass->window = options && cache->window_count > 0u &&
      options->anim_backward == GIMG_ANIM_BACKWARD_WINDOW;
  pass->refused_before = gimg_budget_refused();
  GCU_MUTEX_LOCK(cache->lock);
  pass->id = ++cache->passes;
  GCU_MUTEX_UNLOCK(cache->lock);
}

/** Free the checkpoints @p pass took, and take no more; whether it had
 * any.  The budget's refusal flag goes back to what it was when the pass
 * began, since a refusal the checkpoints caused is not one the call met. */
static bool pass_release(gimg_anim_pass_t * pass) {
  if (!pass->cache || !pass->store || pass->taken == 0u) {
    return false;
  }
  gimg_anim_cache_t * cache = pass->cache;
  GCU_MUTEX_LOCK(cache->lock);
  for (size_t j = 0; j < cache->slot_count; j++) {
    gimg_anim_snap_t * s = &cache->slots[j];
    if (s->next && s->pass == pass->id) {
      cache->slots_held -= s->held;
      snap_release(cache, s);
    }
  }
  for (size_t e = 0; e < cache->window_count; e++) {
    gimg_anim_snap_t * s = &cache->window[e];
    if (s->next && s->pass == pass->id) {
      cache->window_held -= s->held;
      snap_release(cache, s);
    }
  }
  GCU_MUTEX_UNLOCK(cache->lock);
  gimg_budget_set_refused(pass->refused_before);
  pass->store = false;
  pass->taken = 0u;
  return true;
}

bool gimg_anim_pass_retry(gimg_anim_pass_t * pass, GIMG_Result r) {
  if (r == GIMG_OK || !pass->cache || !pass->store || pass->taken == 0u) {
    return false;
  }
  const bool refused_here = gimg_budget_refused() && !pass->refused_before;
  if (r != GIMG_ERR_OOM && !refused_here) {
    return false;
  }
  return pass_release(pass);
}

GIMG_NODISCARD GIMG_Result gimg_anim_pass_forward(gimg_anim_pass_t * pass,
    GIMG_Diagnostics * to, const GIMG_Diagnostics * from) {
  if (!to || !from) {
    return GIMG_OK;
  }
  const size_t before = to->count;
  GIMG_Result r = gimg_diag_forward(to, from);
  if (r == GIMG_OK || !pass_release(pass)) {
    return r;
  }
  // Each entry is appended whole or not at all, so the list holds the first
  // ones; the rest go now that the checkpoints have made room.
  GIMG_Diagnostics rest = *from;
  const size_t done = to->count - before;
  rest.items = from->items + done;
  rest.count = from->count - done;
  rest.capacity = rest.count;
  return gimg_diag_forward(to, &rest);
}

/** Whether @p s can seed a decode of frame @p index through @p view, and what
 * it needs to (see gimg_anim_usable_fn); 0 when it cannot.  Under the lock. */
static int snap_usable(const gimg_anim_cache_t * cache,
    const gimg_anim_snap_t * s, size_t index, const gimg_anim_view_t * view) {
  if (!s->next || !s->canvas || s->next > index ||
      s->next > cache->log_frames || s->key != view->key ||
      s->canvas_bytes != view->canvas_bytes || s->stride != view->stride) {
    return 0;
  }
  const int need =
      view->usable ? view->usable(view->ctx, s->next) : GIMG_ANIM_FROM_CANVAS;
  if (need == GIMG_ANIM_FROM_SEQ && !s->seq) {
    return 0;
  }
  return need;
}

/** How many log entries belong to frames below @p next.  Under the lock. */
static size_t log_prefix(const gimg_anim_cache_t * cache, size_t next) {
  // The log is in frame order, so this is a search.
  size_t lo = 0;
  size_t hi = cache->log_count;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2u;
    if ((size_t)cache->log[mid].item_index < next) {
      lo = mid + 1u;
    }
    else {
      hi = mid;
    }
  }
  return lo;
}

GIMG_NODISCARD GIMG_Result gimg_anim_cache_resume(gimg_anim_pass_t * pass, size_t index,
    const gimg_anim_view_t * view, const GIMG_Decode_Options * replay_to,
    size_t * out_start, int * out_flag, void ** out_seq) {
  *out_start = 0u;
  *out_flag = 0;
  *out_seq = NULL;
  gimg_anim_cache_t * cache = pass->cache;
  if (!cache) {
    return GIMG_OK;
  }
  pass->target = index;
  GIMG_Result r = GIMG_OK;
  GCU_MUTEX_LOCK(cache->lock);
  const size_t k = cache->interval;
  if (pass->window && cache->window_base != index / k * k) {
    // The window serves one stretch between checkpoints, and this decode
    // fills the one its frame is in: what another stretch left is given
    // back first.
    (void)window_release(cache);
    cache->window_base = index / k * k;
  }
  // Candidates in order of how far they get: the head, the window entries
  // at or below the frame and the checkpoints at or below it, each from the
  // highest down.  Checkpoint j is the input to frame (j+1)*k, so those with
  // j < index/k qualify; window entry e is the input to frame base + e + 1.
  size_t j = index / k;
  if (j > cache->slot_count) {
    j = cache->slot_count;
  }
  size_t w = 0;
  if (cache->window_count && index > cache->window_base) {
    w = index - cache->window_base;
    if (w > cache->window_count) {
      w = cache->window_count;
    }
  }
  int head_need = snap_usable(cache, &cache->head, index, view);
  for (;;) {
    int slot_need = 0;
    while (j > 0u &&
        (slot_need = snap_usable(cache, &cache->slots[j - 1u], index, view)) ==
            0) {
      j--;
    }
    int win_need = 0;
    while (w > 0u &&
        (win_need = snap_usable(cache, &cache->window[w - 1u], index, view)) ==
            0) {
      w--;
    }
    const size_t head_next = head_need ? cache->head.next : 0u;
    const size_t win_next = w ? cache->window[w - 1u].next : 0u;
    const size_t slot_next = j ? cache->slots[j - 1u].next : 0u;
    gimg_anim_snap_t * s = NULL;
    int need = 0;
    bool from_window = false;
    if (head_need && head_next >= win_next && head_next >= slot_next) {
      s = &cache->head;
      need = head_need;
      head_need = 0;
    }
    else if (w > 0u && win_next >= slot_next) {
      s = &cache->window[w - 1u];
      need = win_need;
      from_window = true;
      w--;
    }
    else if (j > 0u) {
      s = &cache->slots[j - 1u];
      need = slot_need;
      j--;
    }
    else {
      break;
    }
    void * seq = NULL;
    if (need == GIMG_ANIM_FROM_SEQ) {
      if (s == &cache->head || from_window) {
        // Lent, not copied: the head's state is the decoder's to continue
        // and come back with, and a decode that finds it gone starts
        // earlier.  A window entry's is moved out the same way, and the
        // entry, of no use without it, is given back below.
        seq = s->seq;
        s->seq = NULL;
      }
      else if (!cache->seq_ops ||
          cache->seq_ops->clone(cache->allocator, s->seq, &seq) != GIMG_OK) {
        // A checkpoint keeps its own; without a copy it is no use here,
        // and an earlier one may be.
        continue;
      }
    }
    memcpy(view->canvas, s->canvas, s->canvas_bytes);
    if (view->aux && s->aux) {
      memcpy(view->aux, s->aux, s->canvas_bytes);
    }
    *out_start = s->next;
    *out_flag = s->flag;
    *out_seq = seq;
    const size_t n = log_prefix(cache, s->next);
    for (size_t i = 0; i < n && r == GIMG_OK; i++) {
      const GIMG_Diagnostic * e = &cache->log[i];
      r = gimg_decode_replay(replay_to, e, e->item_index, e->offset);
    }
    if (from_window && seq) {
      cache->window_held -= s->held;
      snap_release(cache, s);
    }
    break;
  }
  GCU_MUTEX_UNLOCK(cache->lock);
  return r;
}

/** Checkpoint slot for frame @p f, or NULL when @p f is not a checkpoint's. */
static gimg_anim_snap_t * slot_for(const gimg_anim_cache_t * cache, size_t f) {
  if (f == 0u || f % cache->interval != 0u) {
    return NULL;
  }
  const size_t j = f / cache->interval - 1u;
  return j < cache->slot_count ? &cache->slots[j] : NULL;
}

/** Whether @p s should be replaced by a checkpoint of @p bytes under @p key,
 * within @p cap.  Under the lock. */
static bool slot_wanted(const gimg_anim_cache_t * cache,
    const gimg_anim_snap_t * s, uint32_t key, size_t canvas_bytes,
    size_t bytes, size_t cap) {
  if (s->next && s->key == key && s->canvas_bytes == canvas_bytes) {
    return false;
  }
  const size_t others = cache->slots_held - (s->next ? s->held : 0u);
  return bytes <= cap && others <= cap - bytes;
}

/** The window entry for frame @p f, or NULL when @p pass does not fill the
 * window or @p f is not a frame it would keep: past the last checkpoint at or
 * below the pass's frame, and below that frame. */
static gimg_anim_snap_t * window_for(
    const gimg_anim_cache_t * cache, const gimg_anim_pass_t * pass, size_t f) {
  const size_t k = cache->interval;
  if (!pass->window || f % k == 0u || f >= pass->target ||
      f / k != pass->target / k) {
    return NULL;
  }
  const size_t e = f - f / k * k - 1u;
  return e < cache->window_count ? &cache->window[e] : NULL;
}

/** Whether window entry @p s, the input to frame @p f, should be filled with
 * @p bytes under @p key: the window is this stretch's, the entry is empty or
 * other, and the bytes fit the ceiling beside the checkpoints and the rest of
 * the window.  Under the lock. */
static bool window_wanted(const gimg_anim_cache_t * cache,
    const gimg_anim_snap_t * s, size_t f, uint32_t key, size_t canvas_bytes,
    size_t bytes, size_t cap) {
  const size_t k = cache->interval;
  if (cache->window_base != f / k * k) {
    return false;
  }
  if (s->next == f && s->key == key && s->canvas_bytes == canvas_bytes) {
    return false;
  }
  const size_t others =
      cache->slots_held + cache->window_held - (s->next ? s->held : 0u);
  return bytes <= cap && others <= cap - bytes;
}

bool gimg_anim_cache_wants(const gimg_anim_pass_t * pass, size_t f,
    const gimg_anim_view_t * view, size_t bytes) {
  gimg_anim_cache_t * cache = pass->cache;
  if (!cache || !pass->store) {
    return false;
  }
  const gimg_anim_snap_t * s = slot_for(cache, f);
  const gimg_anim_snap_t * we = s ? NULL : window_for(cache, pass, f);
  if (!s && !we) {
    return false;
  }
  GCU_MUTEX_LOCK(cache->lock);
  const bool wanted = s
      ? slot_wanted(cache, s, view->key, view->canvas_bytes, bytes, pass->cap)
      : window_wanted(
            cache, we, f, view->key, view->canvas_bytes, bytes, pass->cap);
  GCU_MUTEX_UNLOCK(cache->lock);
  return wanted;
}

/** A copy of @p n bytes at @p src, taken only when the cap has room: an
 * optional block must not leave a refusal behind it. */
static unsigned char * optional_copy(
    const GIMG_Allocator * alloc, const unsigned char * src, size_t n) {
  if (!gimg_budget_would_allow(NULL, n)) {
    return NULL;
  }
  unsigned char * p = (unsigned char *)gimg_malloc(alloc, n);
  if (p) {
    memcpy(p, src, n);
  }
  return p;
}

void gimg_anim_cache_checkpoint(gimg_anim_pass_t * pass, size_t f, int flag,
    const gimg_anim_view_t * view, bool with_aux, const void * seq) {
  gimg_anim_cache_t * cache = pass->cache;
  if (!cache || !pass->store) {
    return;
  }
  gimg_anim_snap_t * slot = slot_for(cache, f);
  gimg_anim_snap_t * entry = slot ? NULL : window_for(cache, pass, f);
  if (!slot && !entry) {
    return;
  }
  gimg_anim_snap_t fresh;
  memset(&fresh, 0, sizeof(fresh));
  fresh.next = f;
  fresh.key = view->key;
  fresh.flag = flag;
  fresh.pass = pass->id;
  fresh.canvas_bytes = view->canvas_bytes;
  fresh.stride = view->stride;
  fresh.canvas =
      optional_copy(cache->allocator, view->canvas, view->canvas_bytes);
  bool ok = fresh.canvas != NULL;
  fresh.held = view->canvas_bytes;
  if (ok && with_aux && view->aux) {
    fresh.aux = optional_copy(cache->allocator, view->aux, view->canvas_bytes);
    ok = fresh.aux != NULL;
    fresh.held += view->canvas_bytes;
  }
  if (ok && seq && cache->seq_ops) {
    const size_t sb = cache->seq_ops->bytes(seq);
    ok = gimg_budget_would_allow(NULL, sb) &&
        cache->seq_ops->clone(cache->allocator, seq, &fresh.seq) == GIMG_OK;
    fresh.held += sb;
  }
  if (!ok) {
    snap_release(cache, &fresh);
    return;
  }
  gimg_anim_snap_t displaced;
  memset(&displaced, 0, sizeof(displaced));
  GCU_MUTEX_LOCK(cache->lock);
  // Asked again under the lock that the write is made under: another decode
  // may have filled the slot, or the others grown, since the caller asked.
  if (slot && slot_wanted(cache, slot, fresh.key, fresh.canvas_bytes,
                  fresh.held, pass->cap)) {
    if (slot->next) {
      cache->slots_held -= slot->held;
      displaced = *slot;
    }
    // A checkpoint has the first claim on the ceiling: when the window holds
    // the room it needs, the window is given back.
    const size_t after = cache->slots_held + fresh.held;
    if (cache->window_held > 0u &&
        (after > pass->cap || cache->window_held > pass->cap - after)) {
      (void)window_release(cache);
    }
    *slot = fresh;
    cache->slots_held += fresh.held;
    memset(&fresh, 0, sizeof(fresh));
    pass->taken++;
  }
  else if (entry && window_wanted(cache, entry, f, fresh.key,
                        fresh.canvas_bytes, fresh.held, pass->cap)) {
    if (entry->next) {
      cache->window_held -= entry->held;
      displaced = *entry;
    }
    *entry = fresh;
    cache->window_held += fresh.held;
    memset(&fresh, 0, sizeof(fresh));
    pass->taken++;
  }
  GCU_MUTEX_UNLOCK(cache->lock);
  snap_release(cache, &fresh);
  snap_release(cache, &displaced);
}

/** Append to the log the entries of @p d that belong to frames
 * [log_frames, upto), and move log_frames to @p upto.  @p d holds what the
 * decode's frames recovered from, in frame order, those it replayed included
 * (they are of frames below log_frames, so they are passed over), and entries
 * of no frame (GIMG_DIAG_NO_INDEX) are not the frames' and are passed over
 * too.  Nothing changes when the room cannot be had.  Under the lock. */
static bool log_extend(
    gimg_anim_cache_t * cache, const GIMG_Diagnostics * d, size_t upto) {
  if (cache->log_frames >= upto) {
    return true;
  }
  size_t add = 0;
  if (d) {
    for (size_t i = 0; i < d->count; i++) {
      const uint32_t item = d->items[i].item_index;
      if (item != GIMG_DIAG_NO_INDEX && (size_t)item >= cache->log_frames &&
          (size_t)item < upto) {
        add++;
      }
    }
  }
  if (add > cache->log_capacity - cache->log_count) {
    size_t want = cache->log_capacity ? cache->log_capacity : 8u;
    while (want - cache->log_count < add) {
      if (want > ((size_t)-1 / sizeof(GIMG_Diagnostic)) / 2u) {
        return false;
      }
      want *= 2u;
    }
    const size_t bytes = want * sizeof(GIMG_Diagnostic);
    if (!gimg_budget_would_allow(cache->log, bytes)) {
      return false;
    }
    GIMG_Diagnostic * grown = (GIMG_Diagnostic *)gimg_realloc(
        cache->allocator, cache->log, bytes);
    if (!grown) {
      return false;
    }
    cache->log = grown;
    cache->log_capacity = want;
  }
  if (add) {
    for (size_t i = 0; i < d->count; i++) {
      const uint32_t item = d->items[i].item_index;
      if (item != GIMG_DIAG_NO_INDEX && (size_t)item >= cache->log_frames &&
          (size_t)item < upto) {
        cache->log[cache->log_count++] = d->items[i];
      }
    }
  }
  cache->log_frames = upto;
  return true;
}

/** Whether a canvas that is the input to frame @p index + 1 should replace
 * the head.  Under the lock. */
static bool head_wanted(const gimg_anim_cache_t * cache, size_t index,
    const gimg_anim_view_t * view) {
  const gimg_anim_snap_t * h = &cache->head;
  // A head already further along is left where it is, except by frame 0,
  // where a looping player starts over.
  return !h->next || h->key != view->key ||
      h->canvas_bytes != view->canvas_bytes || h->stride != view->stride ||
      h->next <= index || index == 0u;
}

void gimg_anim_cache_finish(gimg_anim_pass_t * pass, size_t index, int flag,
    const gimg_anim_view_t * view, bool with_aux,
    void (*prepare)(void * ctx, unsigned char * copy), void * prepare_ctx,
    void * seq, const GIMG_Diagnostics * d) {
  gimg_anim_cache_t * cache = pass->cache;
  if (!cache) {
    // A pass without a cache is handed no state (see the header).
    return;
  }
  if (!pass->store) {
    if (seq && cache->seq_ops) {
      cache->seq_ops->destroy(cache->allocator, seq);
    }
    return;
  }
  // Asked first because the answer is usually no for a walk that is not
  // forward and the work below is a canvas-sized copy; asked again under the
  // lock the write is made under.  The log is extended either way: the
  // checkpoints this decode took are of no use until it covers them.
  GCU_MUTEX_LOCK(cache->lock);
  const bool wanted = head_wanted(cache, index, view);
  if (!wanted) {
    (void)log_extend(cache, d, index + 1u);
  }
  GCU_MUTEX_UNLOCK(cache->lock);
  gimg_anim_snap_t fresh;
  memset(&fresh, 0, sizeof(fresh));
  fresh.seq = seq;
  if (wanted) {
    fresh.next = index + 1u;
    fresh.key = view->key;
    fresh.flag = flag;
    fresh.pass = pass->id;
    fresh.canvas_bytes = view->canvas_bytes;
    fresh.stride = view->stride;
    fresh.canvas =
        optional_copy(cache->allocator, view->canvas, view->canvas_bytes);
    bool ok = fresh.canvas != NULL;
    if (ok && prepare) {
      prepare(prepare_ctx, fresh.canvas);
    }
    if (ok && with_aux && view->aux) {
      fresh.aux =
          optional_copy(cache->allocator, view->aux, view->canvas_bytes);
      ok = fresh.aux != NULL;
    }
    gimg_anim_snap_t displaced;
    memset(&displaced, 0, sizeof(displaced));
    GCU_MUTEX_LOCK(cache->lock);
    // The canvas is only as good as the account of how it was drawn: one the
    // log cannot be made to cover is not kept.
    if (log_extend(cache, d, index + 1u) && ok &&
        head_wanted(cache, index, view)) {
      displaced = cache->head;
      cache->head = fresh;
      memset(&fresh, 0, sizeof(fresh));
    }
    GCU_MUTEX_UNLOCK(cache->lock);
    snap_release(cache, &displaced);
  }
  snap_release(cache, &fresh);
}
