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
 * The XMP packet reader and the JPEG main/extended split (xmp_internal.h).
 */

#include <ghoti.io/image/macros.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../core/alloc_internal.h"
#include "md5_internal.h"
#include "xmp_internal.h"

static const char xmp_ns_rdf[] = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";
static const char xmp_ns_meta[] = "adobe:ns:meta/";
static const char xmp_ns_note[] = "http://ns.adobe.com/xmp/note/";
static const char xmp_ns_xmp[] = "http://ns.adobe.com/xap/1.0/";
static const char xmp_ns_crs[] = "http://ns.adobe.com/camera-raw-settings/1.0/";
static const char xmp_ns_photoshop[] = "http://ns.adobe.com/photoshop/1.0/";

/** Why a split cannot keep a tree whose rdf:RDF is in the default namespace;
 * the one shape a merge can still keep (see gimg_xmp_merge()). */
static const char xmp_why_default_rdf[] =
    "the packet's rdf:RDF is in the default namespace, so a Description "
    "written beside its own has no prefix for rdf:about";

/** The wrapper a main packet gets (XMP Part 1, 7.3: the begin attribute holds
 * a byte-order mark, U+FEFF in UTF-8; the id is the fixed one). */
static const char xmp_wrapper_begin[] =
    "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>";
static const char xmp_wrapper_end[] = "<?xpacket end=\"w\"?>";

typedef struct {
  const unsigned char * p;
  size_t n;
} xmp_range;

static bool xmp_is(xmp_range r, const char * s) {
  const size_t n = strlen(s);
  return r.n == n && (n == 0 || memcmp(r.p, s, n) == 0);
}

static bool xmp_space(unsigned char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// XML 1.0 names, byte-wise: every byte of a multi-byte UTF-8 sequence is
// taken as a name character, which admits every name the standard does (and
// some it does not, which a well-formed packet never holds).
static bool xmp_name_start(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' ||
      c == ':' || c >= 0x80u;
}

static bool xmp_name_char(unsigned char c) {
  return xmp_name_start(c) || (c >= '0' && c <= '9') || c == '-' || c == '.';
}

/** The first @p needle in @p n bytes at @p s, or NULL. */
static const unsigned char * xmp_find(
    const unsigned char * s, size_t n, const char * needle) {
  const size_t k = strlen(needle);
  if (k > n) {
    return NULL;
  }
  for (size_t i = 0; i + k <= n; i++) {
    const unsigned char * c =
        (const unsigned char *)memchr(s + i, needle[0], n - k + 1 - i);
    if (!c) {
      return NULL;
    }
    i = (size_t)(c - s);
    if (memcmp(c, needle, k) == 0) {
      return c;
    }
  }
  return NULL;
}

static bool xmp_starts(
    const unsigned char * s, size_t len, size_t i, const char * w) {
  const size_t k = strlen(w);
  return i + k <= len && memcmp(s + i, w, k) == 0;
}

/** A start tag: its whole text from '<' to '>', its name, and whether it
 * closes itself. */
typedef struct {
  xmp_range raw;
  xmp_range name;
  bool empty;
} xmp_tag;

typedef struct {
  xmp_range name;
  xmp_range value; ///< Between the quotes, as written.
  xmp_range raw;   ///< name="value", as written.
  unsigned char quote;
} xmp_attr;

/** The start tag at @p pos, checked: a name, attributes each a name, an equals
 * sign and a quoted value with no '<' in it, separated by white space. */
static bool xmp_start_tag(
    const unsigned char * s, size_t len, size_t pos, xmp_tag * t) {
  if (pos + 1u >= len || s[pos] != '<' || !xmp_name_start(s[pos + 1u])) {
    return false;
  }
  size_t i = pos + 1u;
  const size_t ns = i;
  while (i < len && xmp_name_char(s[i])) {
    i++;
  }
  t->name = (xmp_range){s + ns, i - ns};
  for (;;) {
    const size_t ws = i;
    while (i < len && xmp_space(s[i])) {
      i++;
    }
    if (i >= len) {
      return false;
    }
    if (s[i] == '>') {
      t->empty = false;
      i++;
      break;
    }
    if (s[i] == '/') {
      if (i + 1u < len && s[i + 1u] == '>') {
        t->empty = true;
        i += 2u;
        break;
      }
      return false;
    }
    if (i == ws || !xmp_name_start(s[i])) {
      return false;
    }
    while (i < len && xmp_name_char(s[i])) {
      i++;
    }
    while (i < len && xmp_space(s[i])) {
      i++;
    }
    if (i >= len || s[i] != '=') {
      return false;
    }
    i++;
    while (i < len && xmp_space(s[i])) {
      i++;
    }
    if (i >= len || (s[i] != '"' && s[i] != '\'')) {
      return false;
    }
    const unsigned char q = s[i++];
    while (i < len && s[i] != q) {
      if (s[i] == '<') {
        return false;
      }
      i++;
    }
    if (i >= len) {
      return false;
    }
    i++;
  }
  t->raw = (xmp_range){s + pos, i - pos};
  return true;
}

/** The next attribute of a checked tag; *@p at is 0 for the first. */
static bool xmp_next_attr(const xmp_tag * t, size_t * at, xmp_attr * a) {
  const unsigned char * s = t->raw.p;
  size_t i = *at ? *at : 1u + t->name.n;
  while (xmp_space(s[i])) {
    i++;
  }
  if (s[i] == '>' || s[i] == '/') {
    return false;
  }
  const size_t ns = i;
  while (xmp_name_char(s[i])) {
    i++;
  }
  a->name = (xmp_range){s + ns, i - ns};
  while (xmp_space(s[i])) {
    i++;
  }
  i++; // '='
  while (xmp_space(s[i])) {
    i++;
  }
  a->quote = s[i];
  const size_t vs = ++i;
  while (s[i] != a->quote) {
    i++;
  }
  a->value = (xmp_range){s + vs, i - vs};
  i++;
  a->raw = (xmp_range){s + ns, i - ns};
  *at = i;
  return true;
}

static xmp_range xmp_prefix(xmp_range qname) {
  const unsigned char * c = (const unsigned char *)memchr(qname.p, ':', qname.n);
  return (xmp_range){qname.p, c ? (size_t)(c - qname.p) : 0u};
}

static xmp_range xmp_local(xmp_range qname) {
  const unsigned char * c = (const unsigned char *)memchr(qname.p, ':', qname.n);
  return c ? (xmp_range){c + 1, qname.n - (size_t)(c + 1 - qname.p)} : qname;
}

static bool xmp_is_decl(xmp_range name) {
  return xmp_is(name, "xmlns") ||
      (name.n > 6u && memcmp(name.p, "xmlns:", 6) == 0);
}

/**
 * The namespace @p prefix is bound to in @p scopes, innermost first. "xml" is
 * bound by the standard and is answered as such (@p is_xml).
 */
static bool xmp_resolve(const xmp_tag * const * scopes, size_t nscopes,
    xmp_range prefix, xmp_range * uri, bool * is_xml) {
  *is_xml = xmp_is(prefix, "xml");
  if (*is_xml) {
    return true;
  }
  for (size_t k = 0; k < nscopes; k++) {
    size_t at = 0;
    xmp_attr a;
    while (xmp_next_attr(scopes[k], &at, &a)) {
      const bool match = prefix.n == 0
          ? xmp_is(a.name, "xmlns")
          : a.name.n == 6u + prefix.n && memcmp(a.name.p, "xmlns:", 6) == 0 &&
              memcmp(a.name.p + 6, prefix.p, prefix.n) == 0;
      if (match) {
        *uri = a.value;
        return true;
      }
    }
  }
  return false;
}

/** Whether @p qname, resolved in @p scopes, is {@p ns}@p local. */
static bool xmp_named(const xmp_tag * const * scopes, size_t nscopes,
    xmp_range qname, const char * ns, const char * local) {
  xmp_range uri = {NULL, 0};
  bool is_xml = false;
  return xmp_resolve(scopes, nscopes, xmp_prefix(qname), &uri, &is_xml) &&
      !is_xml && xmp_is(uri, ns) && xmp_is(xmp_local(qname), local);
}

/**
 * The declarations in scope at a Description (its own, then rdf:RDF's, then
 * x:xmpmeta's), sorted by prefix, for a split: there a packet may be of any
 * size, and resolving each of a Description's properties by scanning every
 * attribute in scope would cost the square of their number. The reader of a
 * main packet, which one APP1 bounds, scans.
 */
typedef struct {
  xmp_range prefix;
  xmp_range uri;
  size_t order; ///< Innermost first: the first of a prefix is the one in force.
} xmp_binding;

static int xmp_range_cmp(xmp_range a, xmp_range b) {
  const size_t n = a.n < b.n ? a.n : b.n;
  const int c = n ? memcmp(a.p, b.p, n) : 0;
  if (c != 0) {
    return c;
  }
  return a.n < b.n ? -1 : (a.n > b.n ? 1 : 0);
}

static int xmp_binding_cmp(const void * a, const void * b) {
  const xmp_binding * x = (const xmp_binding *)a;
  const xmp_binding * y = (const xmp_binding *)b;
  const int c = xmp_range_cmp(x->prefix, y->prefix);
  if (c != 0) {
    return c;
  }
  return x->order < y->order ? -1 : (x->order > y->order ? 1 : 0);
}

/** The binding of @p prefix in a sorted index, or false. */
static bool xmp_index_find(const xmp_binding * ix, size_t n, xmp_range prefix,
    xmp_range * uri) {
  size_t lo = 0, hi = n;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2u;
    if (xmp_range_cmp(ix[mid].prefix, prefix) < 0) {
      lo = mid + 1u;
    }
    else {
      hi = mid;
    }
  }
  if (lo < n && xmp_range_cmp(ix[lo].prefix, prefix) == 0) {
    *uri = ix[lo].uri;
    return true;
  }
  return false;
}

/** Skip white space, comments and processing instructions. */
static bool xmp_skip_misc(const unsigned char * s, size_t len, size_t * pos) {
  size_t i = *pos;
  for (;;) {
    while (i < len && xmp_space(s[i])) {
      i++;
    }
    if (xmp_starts(s, len, i, "<!--")) {
      const unsigned char * e = xmp_find(s + i + 4, len - i - 4, "-->");
      if (!e) {
        return false;
      }
      i = (size_t)(e - s) + 3u;
      continue;
    }
    if (xmp_starts(s, len, i, "<?")) {
      const unsigned char * e = xmp_find(s + i + 2, len - i - 2, "?>");
      if (!e) {
        return false;
      }
      i = (size_t)(e - s) + 2u;
      continue;
    }
    break;
  }
  *pos = i;
  return true;
}

/** The end tag at @p pos for @p name; *@p pos past it. */
static bool xmp_end_tag(
    const unsigned char * s, size_t len, size_t * pos, xmp_range name) {
  size_t i = *pos;
  if (!xmp_starts(s, len, i, "</") || i + 2u + name.n > len ||
      memcmp(s + i + 2u, name.p, name.n) != 0) {
    return false;
  }
  i += 2u + name.n;
  if (i < len && xmp_name_char(s[i])) {
    return false; // a longer name
  }
  while (i < len && xmp_space(s[i])) {
    i++;
  }
  if (i >= len || s[i] != '>') {
    return false;
  }
  *pos = i + 1u;
  return true;
}

/**
 * The content of an element whose start tag ends at *@p pos, through its end
 * tag: *@p pos past the end tag, *@p text_end where the end tag starts.
 * Elements are counted, not named, below the first level; the end tag that
 * closes the element is checked against its name.
 */
static bool xmp_skip_content(const unsigned char * s, size_t len, size_t * pos,
    xmp_range name, size_t * text_end) {
  size_t depth = 1;
  size_t i = *pos;
  while (i < len) {
    const unsigned char * lt = (const unsigned char *)memchr(s + i, '<', len - i);
    if (!lt) {
      return false;
    }
    i = (size_t)(lt - s);
    if (xmp_starts(s, len, i, "<!--")) {
      const unsigned char * e = xmp_find(s + i + 4, len - i - 4, "-->");
      if (!e) {
        return false;
      }
      i = (size_t)(e - s) + 3u;
    }
    else if (xmp_starts(s, len, i, "<![CDATA[")) {
      const unsigned char * e = xmp_find(s + i + 9, len - i - 9, "]]>");
      if (!e) {
        return false;
      }
      i = (size_t)(e - s) + 3u;
    }
    else if (xmp_starts(s, len, i, "<?")) {
      const unsigned char * e = xmp_find(s + i + 2, len - i - 2, "?>");
      if (!e) {
        return false;
      }
      i = (size_t)(e - s) + 2u;
    }
    else if (xmp_starts(s, len, i, "<!")) {
      return false; // A declaration has no place inside an element.
    }
    else if (xmp_starts(s, len, i, "</")) {
      if (depth == 1u) {
        *text_end = i;
        if (!xmp_end_tag(s, len, &i, name)) {
          return false;
        }
        *pos = i;
        return true;
      }
      const unsigned char * gt =
          (const unsigned char *)memchr(s + i, '>', len - i);
      if (!gt) {
        return false;
      }
      i = (size_t)(gt - s) + 1u;
      depth--;
    }
    else {
      xmp_tag t;
      if (!xmp_start_tag(s, len, i, &t)) {
        return false;
      }
      i += t.raw.n;
      depth += t.empty ? 0u : 1u;
    }
  }
  return false;
}

static bool xmp_hex32(xmp_range r) {
  if (r.n != 32u) {
    return false;
  }
  for (size_t i = 0; i < 32u; i++) {
    const unsigned char c = r.p[i];
    if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') ||
            (c >= 'a' && c <= 'f'))) {
      return false;
    }
  }
  return true;
}

static xmp_range xmp_trim(xmp_range r) {
  while (r.n > 0u && xmp_space(r.p[0])) {
    r.p++;
    r.n--;
  }
  while (r.n > 0u && xmp_space(r.p[r.n - 1u])) {
    r.n--;
  }
  return r;
}

/** One rdf:Description of the tree. */
typedef struct {
  xmp_tag tag;
  bool has_about;
  xmp_attr about;
  size_t first_prop; ///< Its properties are prop[first_prop, +nprops).
  size_t nprops;
  // What the split keeps of it in each part.
  size_t part_attr_bytes[2], part_child_bytes[2];
  size_t part_attrs[2], part_children[2];
  /** What it writes besides its properties, closing itself ("/>"); measured
   * once, since moving a property changes nothing of it. 0 until measured. */
  size_t shell;
} xmp_desc;

/** One property: an attribute of its Description, or a child element. */
typedef struct {
  xmp_range raw;
  xmp_range uri, local; ///< Its expanded name (for a merge's duplicates).
  size_t desc;
  bool is_attr;
  bool stale; ///< An xmpNote:HasExtendedXMP; the split writes its own.
  int part;   ///< 0 the main packet, 1 the extended part.
  int order;  ///< Which group of Part 3's partitioning it is moved out with.
} xmp_prop;

typedef struct {
  const GIMG_Allocator * alloc;
  bool collect; ///< Record the Descriptions and properties (for a split).
  bool has_meta;
  xmp_tag meta;
  xmp_tag rdf;
  xmp_desc * desc;
  size_t ndesc, cdesc;
  xmp_prop * prop;
  size_t nprop, cprop;
  bool guid_found;
  char guid[33];
  const char * unsplittable; ///< Why the tree cannot be split, or NULL.
  xmp_binding * bind; ///< The current Description's index (collect only).
  size_t nbind, cbind;
} xmp_tree;

static void xmp_tree_free(xmp_tree * t) {
  gimg_free(t->alloc, t->desc);
  gimg_free(t->alloc, t->prop);
  gimg_free(t->alloc, t->bind);
  t->desc = NULL;
  t->prop = NULL;
  t->bind = NULL;
}

/** Index the declarations of @p scopes, innermost first (collect only). */
static GIMG_Result xmp_index_build(
    xmp_tree * t, const xmp_tag * const * scopes, size_t nscopes) {
  t->nbind = 0;
  for (size_t k = 0; k < nscopes; k++) {
    size_t at = 0;
    xmp_attr a;
    while (xmp_next_attr(scopes[k], &at, &a)) {
      if (!xmp_is_decl(a.name)) {
        continue;
      }
      if (t->nbind == t->cbind) {
        const size_t cap = t->cbind ? t->cbind * 2u : 16u;
        if (cap > SIZE_MAX / sizeof(xmp_binding)) {
          return GIMG_ERR_OOM;
        }
        xmp_binding * b = (xmp_binding *)gimg_realloc(
            t->alloc, t->bind, cap * sizeof(xmp_binding));
        if (!b) {
          return GIMG_ERR_OOM;
        }
        t->bind = b;
        t->cbind = cap;
      }
      xmp_binding * b = &t->bind[t->nbind];
      b->prefix = a.name.n == 5u ? (xmp_range){a.name.p, 0}
                                 : (xmp_range){a.name.p + 6, a.name.n - 6u};
      b->uri = a.value;
      b->order = t->nbind;
      t->nbind++;
    }
  }
  if (t->nbind > 1u) {
    qsort(t->bind, t->nbind, sizeof(xmp_binding), xmp_binding_cmp);
  }
  return GIMG_OK;
}

/**
 * Resolve @p prefix at a Description, or at a child element @p child of it
 * (NULL for the Description itself): through the index when the tree is
 * collecting, else by scanning @p scopes, which are the Description's.
 */
static bool xmp_resolve_at(const xmp_tree * t, const xmp_tag * child,
    const xmp_tag * const * scopes, size_t nscopes, xmp_range prefix,
    xmp_range * uri, bool * is_xml) {
  if (!t->collect) {
    if (child) {
      const xmp_tag * all[4] = {child, scopes[0], scopes[1], scopes[2]};
      return xmp_resolve(all, nscopes + 1u, prefix, uri, is_xml);
    }
    return xmp_resolve(scopes, nscopes, prefix, uri, is_xml);
  }
  if (child) {
    const xmp_tag * own[1] = {child};
    if (xmp_resolve(own, 1, prefix, uri, is_xml)) {
      return true;
    }
  }
  *is_xml = xmp_is(prefix, "xml");
  return *is_xml || xmp_index_find(t->bind, t->nbind, prefix, uri);
}

static bool xmp_named_at(const xmp_tree * t, const xmp_tag * child,
    const xmp_tag * const * scopes, size_t nscopes, xmp_range qname,
    const char * ns, const char * local) {
  xmp_range uri = {NULL, 0};
  bool is_xml = false;
  return xmp_resolve_at(t, child, scopes, nscopes, xmp_prefix(qname), &uri,
             &is_xml) &&
      !is_xml && xmp_is(uri, ns) && xmp_is(xmp_local(qname), local);
}

/**
 * The group a property leaves the main packet with, earliest first: Part 3,
 * 1.1.3.2 ("Partitioning XMP") moves the Camera Raw namespace out first, then
 * photoshop:History, then every other property largest first. Before all
 * three it deletes xmp:Thumbnails; a split here never drops a property, so the
 * thumbnail is moved out first instead.
 */
static int xmp_order(xmp_range uri, xmp_range local) {
  if (xmp_is(uri, xmp_ns_xmp) && xmp_is(local, "Thumbnails")) {
    return 0;
  }
  if (xmp_is(uri, xmp_ns_crs)) {
    return 1;
  }
  if (xmp_is(uri, xmp_ns_photoshop) && xmp_is(local, "History")) {
    return 2;
  }
  return 3;
}

static GIMG_Result xmp_add_prop(xmp_tree * t, xmp_range raw, xmp_range uri,
    xmp_range local, bool is_attr, bool stale, int order) {
  if (!t->collect) {
    return GIMG_OK;
  }
  if (t->nprop == t->cprop) {
    const size_t cap = t->cprop ? t->cprop * 2u : 16u;
    if (cap > SIZE_MAX / sizeof(xmp_prop)) {
      return GIMG_ERR_OOM;
    }
    xmp_prop * p =
        (xmp_prop *)gimg_realloc(t->alloc, t->prop, cap * sizeof(xmp_prop));
    if (!p) {
      return GIMG_ERR_OOM;
    }
    t->prop = p;
    t->cprop = cap;
  }
  xmp_prop * p = &t->prop[t->nprop++];
  p->raw = raw;
  p->uri = uri;
  p->local = local;
  p->desc = t->ndesc - 1u;
  p->is_attr = is_attr;
  p->stale = stale;
  p->part = 0;
  p->order = order;
  t->desc[t->ndesc - 1u].nprops++;
  return GIMG_OK;
}

static void xmp_note_guid(xmp_tree * t, xmp_range value) {
  if (!t->guid_found && xmp_hex32(value)) {
    memcpy(t->guid, value.p, 32);
    t->guid[32] = '\0';
    t->guid_found = true;
  }
}

/**
 * Read @p s as an XMP tree. GIMG_ERR_CORRUPT for anything that is not one
 * (not well formed where this reads, a name in no namespace, a root other
 * than x:xmpmeta or rdf:RDF); a well-formed tree of a shape a split cannot
 * keep whole is read, with t->unsplittable saying why.
 */
static GIMG_Result xmp_parse(xmp_tree * t, const unsigned char * s, size_t len) {
  size_t i = 0;
  if (len >= 2u && ((s[0] == 0xFEu && s[1] == 0xFFu) ||
                       (s[0] == 0xFFu && s[1] == 0xFEu) || s[0] == 0u ||
                       s[1] == 0u)) {
    return GIMG_ERR_CORRUPT; // UTF-16 or UTF-32; XMP in JPEG is UTF-8.
  }
  if (len >= 3u && s[0] == 0xEFu && s[1] == 0xBBu && s[2] == 0xBFu) {
    i = 3u;
  }
  if (!xmp_skip_misc(s, len, &i)) {
    return GIMG_ERR_CORRUPT;
  }
  if (xmp_starts(s, len, i, "<!")) {
    return GIMG_ERR_CORRUPT; // A DOCTYPE: XMP has none (Part 1, 7.3).
  }
  xmp_tag root;
  if (!xmp_start_tag(s, len, i, &root)) {
    return GIMG_ERR_CORRUPT;
  }
  i += root.raw.n;
  const xmp_tag * one[1] = {&root};
  if (xmp_named(one, 1, root.name, xmp_ns_meta, "xmpmeta") ||
      xmp_named(one, 1, root.name, xmp_ns_meta, "xapmeta")) {
    t->has_meta = true;
    t->meta = root;
    if (root.empty) {
      return GIMG_ERR_CORRUPT; // No tree at all.
    }
    if (!xmp_skip_misc(s, len, &i) || !xmp_start_tag(s, len, i, &t->rdf)) {
      return GIMG_ERR_CORRUPT;
    }
    i += t->rdf.raw.n;
  }
  else {
    t->rdf = root;
  }
  const xmp_tag * up[2] = {&t->rdf, &t->meta};
  const size_t nup = t->has_meta ? 2u : 1u;
  if (!xmp_named(up, nup, t->rdf.name, xmp_ns_rdf, "RDF")) {
    return GIMG_ERR_CORRUPT;
  }
  if (xmp_prefix(t->rdf.name).n == 0u) {
    t->unsplittable = xmp_why_default_rdf;
  }
  if (t->rdf.empty) {
    return GIMG_OK;
  }
  for (;;) {
    if (!xmp_skip_misc(s, len, &i)) {
      return GIMG_ERR_CORRUPT;
    }
    if (xmp_starts(s, len, i, "</")) {
      if (!xmp_end_tag(s, len, &i, t->rdf.name)) {
        return GIMG_ERR_CORRUPT;
      }
      break;
    }
    xmp_tag d;
    if (!xmp_start_tag(s, len, i, &d)) {
      return GIMG_ERR_CORRUPT;
    }
    i += d.raw.n;
    const xmp_tag * dscope[3] = {&d, &t->rdf, &t->meta};
    const size_t nd = nup + 1u;
    if (t->collect) {
      GIMG_Result ir = xmp_index_build(t, dscope, nd);
      if (ir != GIMG_OK) {
        return ir;
      }
    }
    if (!xmp_named_at(t, NULL, dscope, nd, d.name, xmp_ns_rdf, "Description")) {
      // A typed node (Part 1 forbids one at the top), or anything else.
      t->unsplittable =
          "the packet holds a top-level element other than rdf:Description";
      size_t te = 0;
      if (!d.empty && !xmp_skip_content(s, len, &i, d.name, &te)) {
        return GIMG_ERR_CORRUPT;
      }
      continue;
    }
    if (t->collect) {
      if (t->ndesc == t->cdesc) {
        const size_t cap = t->cdesc ? t->cdesc * 2u : 4u;
        if (cap > SIZE_MAX / sizeof(xmp_desc)) {
          return GIMG_ERR_OOM;
        }
        xmp_desc * nd2 = (xmp_desc *)gimg_realloc(
            t->alloc, t->desc, cap * sizeof(xmp_desc));
        if (!nd2) {
          return GIMG_ERR_OOM;
        }
        t->desc = nd2;
        t->cdesc = cap;
      }
      xmp_desc * e = &t->desc[t->ndesc++];
      memset(e, 0, sizeof(*e));
      e->tag = d;
      e->first_prop = t->nprop;
    }
    // Its attributes: declarations and xml:* stay with the element, rdf:about
    // is its subject, anything else is a property.
    size_t at = 0;
    xmp_attr a;
    while (xmp_next_attr(&d, &at, &a)) {
      if (xmp_is_decl(a.name)) {
        continue;
      }
      const xmp_range pre = xmp_prefix(a.name);
      if (pre.n == 0u) {
        t->unsplittable = "a Description has an attribute in no namespace";
        continue;
      }
      xmp_range uri;
      bool is_xml = false;
      if (!xmp_resolve_at(t, NULL, dscope, nd, pre, &uri, &is_xml)) {
        return GIMG_ERR_CORRUPT; // An undeclared prefix.
      }
      if (is_xml) {
        continue;
      }
      if (xmp_is(uri, xmp_ns_rdf)) {
        if (xmp_is(xmp_local(a.name), "about")) {
          if (t->collect) {
            t->desc[t->ndesc - 1u].has_about = true;
            t->desc[t->ndesc - 1u].about = a;
          }
        }
        else {
          t->unsplittable =
              "a Description carries an RDF attribute other than rdf:about";
        }
        continue;
      }
      const bool note = xmp_is(uri, xmp_ns_note) &&
          xmp_is(xmp_local(a.name), "HasExtendedXMP");
      if (note) {
        xmp_note_guid(t, a.value);
      }
      GIMG_Result r = xmp_add_prop(t, a.raw, uri, xmp_local(a.name), true,
          note, xmp_order(uri, xmp_local(a.name)));
      if (r != GIMG_OK) {
        return r;
      }
    }
    if (d.empty) {
      continue;
    }
    // Its children: each element a property; white space, comments and
    // processing instructions between them.
    for (;;) {
      size_t j = i;
      while (j < len && s[j] != '<') {
        if (!xmp_space(s[j])) {
          t->unsplittable = "a Description holds text between its properties";
        }
        j++;
      }
      i = j;
      if (i >= len) {
        return GIMG_ERR_CORRUPT;
      }
      if (xmp_starts(s, len, i, "<!--") || xmp_starts(s, len, i, "<?")) {
        if (!xmp_skip_misc(s, len, &i)) {
          return GIMG_ERR_CORRUPT;
        }
        continue;
      }
      if (xmp_starts(s, len, i, "<!")) {
        return GIMG_ERR_CORRUPT;
      }
      if (xmp_starts(s, len, i, "</")) {
        if (!xmp_end_tag(s, len, &i, d.name)) {
          return GIMG_ERR_CORRUPT;
        }
        break;
      }
      const size_t start = i;
      xmp_tag c;
      if (!xmp_start_tag(s, len, i, &c)) {
        return GIMG_ERR_CORRUPT;
      }
      i += c.raw.n;
      size_t text_end = i;
      if (!c.empty && !xmp_skip_content(s, len, &i, c.name, &text_end)) {
        return GIMG_ERR_CORRUPT;
      }
      const bool note = xmp_named_at(t, &c, dscope, nd, c.name, xmp_ns_note,
          "HasExtendedXMP");
      int order = 3;
      xmp_range uri = {NULL, 0};
      if (!note) {
        bool is_xml = false;
        if (!xmp_resolve_at(t, &c, dscope, nd, xmp_prefix(c.name), &uri,
                &is_xml) ||
            is_xml) {
          return GIMG_ERR_CORRUPT;
        }
        order = xmp_order(uri, xmp_local(c.name));
      }
      else if (!c.empty) {
        const xmp_range body = {s + start + c.raw.n,
            text_end - (start + c.raw.n)};
        if (!memchr(body.p, '<', body.n)) {
          xmp_note_guid(t, xmp_trim(body));
        }
      }
      GIMG_Result r = xmp_add_prop(t, (xmp_range){s + start, i - start}, uri,
          xmp_local(c.name), false, note, order);
      if (r != GIMG_OK) {
        return r;
      }
    }
  }
  if (t->has_meta) {
    if (!xmp_skip_misc(s, len, &i) || !xmp_end_tag(s, len, &i, t->meta.name)) {
      return GIMG_ERR_CORRUPT;
    }
  }
  return GIMG_OK;
}

GIMG_NODISCARD GIMG_Result gimg_xmp_extended_guid(const unsigned char * packet,
    size_t len, char out_guid[33], bool * out_found) {
  if (!packet || !out_guid || !out_found) {
    return GIMG_ERR_INTERNAL;
  }
  *out_found = false;
  out_guid[0] = '\0';
  xmp_tree t;
  memset(&t, 0, sizeof t);
  const GIMG_Result r = xmp_parse(&t, packet, len);
  if (r != GIMG_OK) {
    return r;
  }
  if (t.guid_found) {
    memcpy(out_guid, t.guid, 33);
    *out_found = true;
  }
  return GIMG_OK;
}

/** Where the split writes: counting when @p buf is NULL. */
typedef struct {
  unsigned char * buf;
  size_t len;
} xmp_out;

static void xmp_put(xmp_out * o, const void * p, size_t n) {
  if (o->buf && n > 0u) {
    memcpy(o->buf + o->len, p, n);
  }
  o->len += n;
}

static void xmp_puts(xmp_out * o, const char * s) {
  xmp_put(o, s, strlen(s));
}

static void xmp_putr(xmp_out * o, xmp_range r) {
  xmp_put(o, r.p, r.n);
}

/** A start tag as an opening one (a self-closing one loses its slash). */
static void xmp_open(xmp_out * o, const xmp_tag * t) {
  if (t->empty) {
    xmp_put(o, t->raw.p, t->raw.n - 2u);
    xmp_puts(o, ">");
  }
  else {
    xmp_putr(o, t->raw);
  }
}

static void xmp_close(xmp_out * o, const xmp_tag * t) {
  xmp_puts(o, "</");
  xmp_putr(o, t->name);
  xmp_puts(o, ">");
}

/** What Description @p d holds in @p part, or nothing when it holds no
 * property there. */
static void xmp_emit_desc(
    xmp_out * o, const xmp_tree * t, const xmp_desc * d, int part) {
  if (d->part_attrs[part] + d->part_children[part] == 0u) {
    return;
  }
  xmp_puts(o, "<");
  xmp_putr(o, d->tag.name);
  if (d->has_about) {
    xmp_puts(o, " ");
    xmp_putr(o, d->about.raw);
  }
  size_t at = 0;
  xmp_attr a;
  while (xmp_next_attr(&d->tag, &at, &a)) {
    if (xmp_is_decl(a.name) || xmp_is(xmp_prefix(a.name), "xml")) {
      xmp_puts(o, " ");
      xmp_putr(o, a.raw);
    }
  }
  for (size_t k = 0; k < d->nprops; k++) {
    const xmp_prop * p = &t->prop[d->first_prop + k];
    if (p->is_attr && !p->stale && p->part == part) {
      xmp_puts(o, " ");
      xmp_putr(o, p->raw);
    }
  }
  if (d->part_children[part] == 0u) {
    xmp_puts(o, "/>");
    return;
  }
  xmp_puts(o, ">");
  for (size_t k = 0; k < d->nprops; k++) {
    const xmp_prop * p = &t->prop[d->first_prop + k];
    if (!p->is_attr && !p->stale && p->part == part) {
      xmp_putr(o, p->raw);
    }
  }
  xmp_close(o, &d->tag);
}

/** The bytes xmp_emit_desc() writes for @p d in @p part. */
static size_t xmp_desc_size(const xmp_tree * t, xmp_desc * d, int part) {
  if (d->part_attrs[part] + d->part_children[part] == 0u) {
    return 0;
  }
  if (d->shell == 0u) {
    // Everything but the properties, which are counted as they move.
    xmp_out o = {NULL, 0};
    xmp_desc shell = *d;
    shell.nprops = 0;
    shell.part_attrs[part] = 1u; // so the shell is written at all
    shell.part_children[part] = 0u; // and closes itself
    xmp_emit_desc(&o, t, &shell, part);
    d->shell = o.len;
  }
  size_t n = d->shell + d->part_attr_bytes[part] + d->part_child_bytes[part];
  if (d->part_children[part] > 0u) {
    // The shell closed itself ("/>"); with children it opens and closes.
    n = n - 2u + 1u + 2u + d->tag.name.n + 1u;
  }
  return n;
}

static void xmp_emit_part(
    xmp_out * o, const xmp_tree * t, int part, const char * guid) {
  if (part == 0) {
    xmp_puts(o, xmp_wrapper_begin);
  }
  if (t->has_meta) {
    xmp_open(o, &t->meta);
  }
  xmp_open(o, &t->rdf);
  if (part == 0 && guid) {
    const xmp_range rp = xmp_prefix(t->rdf.name);
    xmp_puts(o, "<");
    xmp_putr(o, rp);
    xmp_puts(o, ":Description ");
    xmp_putr(o, rp);
    xmp_puts(o, ":about=");
    if (t->ndesc > 0u && t->desc[0].has_about) {
      const unsigned char q = t->desc[0].about.quote;
      xmp_put(o, &q, 1);
      xmp_putr(o, t->desc[0].about.value);
      xmp_put(o, &q, 1);
    }
    else {
      xmp_puts(o, "\"\"");
    }
    xmp_puts(o, " xmlns:xmpNote=\"");
    xmp_puts(o, xmp_ns_note);
    xmp_puts(o, "\" xmpNote:HasExtendedXMP=\"");
    xmp_puts(o, guid);
    xmp_puts(o, "\"/>");
  }
  for (size_t k = 0; k < t->ndesc; k++) {
    xmp_emit_desc(o, t, &t->desc[k], part);
  }
  xmp_close(o, &t->rdf);
  if (t->has_meta) {
    xmp_close(o, &t->meta);
  }
  if (part == 0) {
    xmp_puts(o, xmp_wrapper_end);
  }
}

/** The size of a part as it stands. */
static size_t xmp_part_size(xmp_tree * t, int part, bool with_note) {
  xmp_out o = {NULL, 0};
  // The frame alone: no Description holds anything in a copy with none.
  xmp_tree frame = *t;
  frame.ndesc = 0;
  xmp_emit_part(&o, &frame, part,
      with_note ? "00000000000000000000000000000000" : NULL);
  size_t n = o.len;
  if (part == 0 && with_note && t->ndesc > 0u && t->desc[0].has_about) {
    n += t->desc[0].about.value.n; // "" is the first Description's value
  }
  for (size_t k = 0; k < t->ndesc; k++) {
    n += xmp_desc_size(t, &t->desc[k], part);
  }
  return n;
}

typedef struct {
  int order;
  size_t size;
  size_t index;
} xmp_rank;

static int xmp_rank_cmp(const void * a, const void * b) {
  const xmp_rank * x = (const xmp_rank *)a;
  const xmp_rank * y = (const xmp_rank *)b;
  if (x->order != y->order) {
    return x->order < y->order ? -1 : 1; // Part 3's groups, in its order
  }
  if (x->size != y->size) {
    return x->size > y->size ? -1 : 1; // largest first
  }
  return x->index < y->index ? -1 : (x->index > y->index ? 1 : 0);
}

static void xmp_account(xmp_tree * t, xmp_prop * p, int part, int sign) {
  xmp_desc * d = &t->desc[p->desc];
  if (p->is_attr) {
    d->part_attrs[part] = sign > 0 ? d->part_attrs[part] + 1u
                                   : d->part_attrs[part] - 1u;
    d->part_attr_bytes[part] = sign > 0
        ? d->part_attr_bytes[part] + 1u + p->raw.n
        : d->part_attr_bytes[part] - 1u - p->raw.n;
  }
  else {
    d->part_children[part] = sign > 0 ? d->part_children[part] + 1u
                                      : d->part_children[part] - 1u;
    d->part_child_bytes[part] = sign > 0
        ? d->part_child_bytes[part] + p->raw.n
        : d->part_child_bytes[part] - p->raw.n;
  }
}

GIMG_NODISCARD GIMG_Result gimg_xmp_split(const GIMG_Allocator * alloc,
    const unsigned char * packet, size_t len, size_t main_max,
    unsigned char ** out_main, size_t * out_main_len, unsigned char ** out_ext,
    size_t * out_ext_len, const char ** out_why) {
  if (!packet || !out_main || !out_main_len || !out_ext || !out_ext_len ||
      !out_why) {
    return GIMG_ERR_INTERNAL;
  }
  *out_main = NULL;
  *out_ext = NULL;
  *out_main_len = 0;
  *out_ext_len = 0;
  *out_why = NULL;
  xmp_tree t;
  memset(&t, 0, sizeof t);
  t.alloc = gimg_alloc_or_default(alloc);
  t.collect = true;
  GIMG_Result r = xmp_parse(&t, packet, len);
  if (r == GIMG_ERR_CORRUPT) {
    *out_why = "the XMP packet is not a well-formed XMP tree, so it cannot be "
               "split into main and extended XMP";
    xmp_tree_free(&t);
    return GIMG_ERR_UNSUPPORTED;
  }
  if (r != GIMG_OK) {
    xmp_tree_free(&t);
    return r;
  }
  if (t.unsplittable) {
    *out_why = t.unsplittable;
    xmp_tree_free(&t);
    return GIMG_ERR_UNSUPPORTED;
  }
  // Everything in the main packet to start with.
  size_t live = 0;
  for (size_t k = 0; k < t.nprop; k++) {
    if (!t.prop[k].stale) {
      xmp_account(&t, &t.prop[k], 0, +1);
      live++;
    }
  }
  bool split = xmp_part_size(&t, 0, false) > main_max;
  if (split) {
    xmp_rank * rank = NULL;
    if (live > 0u) {
      rank = (xmp_rank *)gimg_malloc(t.alloc, live * sizeof(xmp_rank));
      if (!rank) {
        xmp_tree_free(&t);
        return GIMG_ERR_OOM;
      }
    }
    size_t m = 0;
    for (size_t k = 0; k < t.nprop; k++) {
      if (!t.prop[k].stale) {
        rank[m].order = t.prop[k].order;
        rank[m].size = t.prop[k].raw.n + (t.prop[k].is_attr ? 1u : 0u);
        rank[m].index = k;
        m++;
      }
    }
    if (m > 1u) {
      qsort(rank, m, sizeof(xmp_rank), xmp_rank_cmp);
    }
    // Moving a property changes only its own Description's size in each
    // part, so the running totals are kept by Description.
    size_t main_size = xmp_part_size(&t, 0, true);
    for (size_t k = 0; k < m && main_size > main_max; k++) {
      xmp_prop * p = &t.prop[rank[k].index];
      xmp_desc * d = &t.desc[p->desc];
      main_size -= xmp_desc_size(&t, d, 0);
      xmp_account(&t, p, 0, -1);
      xmp_account(&t, p, 1, +1);
      p->part = 1;
      main_size += xmp_desc_size(&t, d, 0);
    }
    gimg_free(t.alloc, rank);
    if (main_size > main_max) {
      *out_why = "the XMP packet's main tree does not fit in one JPEG APP1 "
                 "segment even with every property moved to extended XMP";
      xmp_tree_free(&t);
      return GIMG_ERR_LIMIT;
    }
  }
  // The extended part first: its digest is the GUID the main packet names.
  char guid[33];
  guid[0] = '\0';
  if (split) {
    xmp_out count = {NULL, 0};
    xmp_emit_part(&count, &t, 1, NULL);
    if (count.len > UINT32_MAX) {
      *out_why = "the extended XMP is past the 4 GiB its 32-bit length can "
                 "state";
      xmp_tree_free(&t);
      return GIMG_ERR_LIMIT;
    }
    xmp_out ext = {(unsigned char *)gimg_malloc(t.alloc, count.len), 0};
    if (!ext.buf) {
      xmp_tree_free(&t);
      return GIMG_ERR_OOM;
    }
    xmp_emit_part(&ext, &t, 1, NULL);
    gimg_md5_hex(ext.buf, ext.len, guid);
    *out_ext = ext.buf;
    *out_ext_len = ext.len;
  }
  xmp_out count = {NULL, 0};
  xmp_emit_part(&count, &t, 0, split ? guid : NULL);
  const size_t expect = xmp_part_size(&t, 0, split);
  xmp_out mainp = {(unsigned char *)gimg_malloc(t.alloc, count.len), 0};
  if (!mainp.buf) {
    gimg_free(t.alloc, *out_ext);
    *out_ext = NULL;
    *out_ext_len = 0;
    xmp_tree_free(&t);
    return GIMG_ERR_OOM;
  }
  xmp_emit_part(&mainp, &t, 0, split ? guid : NULL);
  xmp_tree_free(&t);
  if (mainp.len != expect || mainp.len > main_max) {
    // The accounting above and the writing disagree: a defect here.
    gimg_free(t.alloc, mainp.buf);
    gimg_free(t.alloc, *out_ext);
    *out_ext = NULL;
    *out_ext_len = 0;
    return GIMG_ERR_INTERNAL;
  }
  *out_main = mainp.buf;
  *out_main_len = mainp.len;
  return GIMG_OK;
}

// ---------------------------------------------------------------------------
// Joining a main packet and its extended part (Part 3, 1.1.3.1: a reader
// "must recompose the StandardXMP and ExtendedXMP into a single data model
// tree ... and remove the xmpNote:HasExtendedXMP property").
// ---------------------------------------------------------------------------

/** Whether @p tag carries an attribute named exactly @p name. */
static bool xmp_tag_has(const xmp_tag * tag, xmp_range name) {
  size_t at = 0;
  xmp_attr a;
  while (xmp_next_attr(tag, &at, &a)) {
    if (xmp_range_cmp(a.name, name) == 0) {
      return true;
    }
  }
  return false;
}

/** Whether @p t's x:xmpmeta or rdf:RDF declares a default namespace. */
static bool xmp_tree_has_default(const xmp_tree * t) {
  const xmp_range dflt = {(const unsigned char *)"xmlns", 5};
  return xmp_tag_has(&t->rdf, dflt) || (t->has_meta && xmp_tag_has(&t->meta, dflt));
}

/**
 * The declarations and xml: attributes @p t's rdf:RDF and x:xmpmeta give a
 * Description @p d of it that @p d does not give itself, innermost first,
 * each name once: what @p d needs to mean the same under another packet's
 * rdf:RDF.
 */
static void xmp_emit_inherited(xmp_out * o, const xmp_tree * t, const xmp_tag * d) {
  const xmp_tag * up[2] = {&t->rdf, t->has_meta ? &t->meta : NULL};
  for (int k = 0; k < 2; k++) {
    if (!up[k]) {
      continue;
    }
    size_t at = 0;
    xmp_attr a;
    while (xmp_next_attr(up[k], &at, &a)) {
      if (!xmp_is_decl(a.name) && !xmp_is(xmp_prefix(a.name), "xml")) {
        continue;
      }
      if (xmp_tag_has(d, a.name) || (k == 1 && xmp_tag_has(&t->rdf, a.name))) {
        continue; // Declared closer in, which is the binding in force.
      }
      xmp_puts(o, " ");
      xmp_putr(o, a.raw);
    }
  }
}

/**
 * Description @p d of @p t, every property but a HasExtendedXMP; nothing when
 * that leaves none. @p from, when set, is the packet @p d came from, whose
 * outer declarations it is given (xmp_emit_inherited()); @p blank_default
 * undeclares a default namespace the packet it is written into has and its
 * own did not.
 */
static void xmp_emit_joined(xmp_out * o, const xmp_tree * t, const xmp_desc * d,
    const xmp_tree * from, bool blank_default) {
  size_t attrs = 0, children = 0;
  for (size_t k = 0; k < d->nprops; k++) {
    const xmp_prop * p = &t->prop[d->first_prop + k];
    if (!p->stale) {
      if (p->is_attr) {
        attrs++;
      }
      else {
        children++;
      }
    }
  }
  if (attrs + children == 0u) {
    return;
  }
  xmp_puts(o, "<");
  xmp_putr(o, d->tag.name);
  if (d->has_about) {
    xmp_puts(o, " ");
    xmp_putr(o, d->about.raw);
  }
  if (from) {
    xmp_emit_inherited(o, from, &d->tag);
  }
  size_t at = 0;
  xmp_attr a;
  while (xmp_next_attr(&d->tag, &at, &a)) {
    if (xmp_is_decl(a.name) || xmp_is(xmp_prefix(a.name), "xml")) {
      xmp_puts(o, " ");
      xmp_putr(o, a.raw);
    }
  }
  if (blank_default) {
    xmp_puts(o, " xmlns=\"\"");
  }
  for (size_t k = 0; k < d->nprops; k++) {
    const xmp_prop * p = &t->prop[d->first_prop + k];
    if (p->is_attr && !p->stale) {
      xmp_puts(o, " ");
      xmp_putr(o, p->raw);
    }
  }
  if (children == 0u) {
    xmp_puts(o, "/>");
    return;
  }
  xmp_puts(o, ">");
  for (size_t k = 0; k < d->nprops; k++) {
    const xmp_prop * p = &t->prop[d->first_prop + k];
    if (!p->is_attr && !p->stale) {
      xmp_putr(o, p->raw);
    }
  }
  xmp_close(o, &d->tag);
}

static void xmp_emit_merged(xmp_out * o, const xmp_tree * m, const xmp_tree * e) {
  const xmp_range dflt = {(const unsigned char *)"xmlns", 5};
  const bool main_default = xmp_tree_has_default(m);
  const bool ext_default = xmp_tree_has_default(e);
  xmp_puts(o, xmp_wrapper_begin);
  if (m->has_meta) {
    xmp_open(o, &m->meta);
  }
  xmp_open(o, &m->rdf);
  for (size_t k = 0; k < m->ndesc; k++) {
    xmp_emit_joined(o, m, &m->desc[k], NULL, false);
  }
  for (size_t k = 0; k < e->ndesc; k++) {
    const bool blank = main_default && !ext_default &&
        !xmp_tag_has(&e->desc[k].tag, dflt);
    xmp_emit_joined(o, e, &e->desc[k], e, blank);
  }
  xmp_close(o, &m->rdf);
  if (m->has_meta) {
    xmp_close(o, &m->meta);
  }
  xmp_puts(o, xmp_wrapper_end);
}

typedef struct {
  xmp_range uri, local;
} xmp_name;

static int xmp_name_cmp(const void * a, const void * b) {
  const xmp_name * x = (const xmp_name *)a;
  const xmp_name * y = (const xmp_name *)b;
  const int c = xmp_range_cmp(x->uri, y->uri);
  return c != 0 ? c : xmp_range_cmp(x->local, y->local);
}

/** The expanded names of @p t's properties but HasExtendedXMP, sorted. */
static GIMG_Result xmp_names(const xmp_tree * t, xmp_name ** out, size_t * n) {
  *out = NULL;
  *n = 0;
  if (t->nprop == 0u) {
    return GIMG_OK;
  }
  if (t->nprop > SIZE_MAX / sizeof(xmp_name)) {
    return GIMG_ERR_OOM;
  }
  xmp_name * v = (xmp_name *)gimg_malloc(t->alloc, t->nprop * sizeof(xmp_name));
  if (!v) {
    return GIMG_ERR_OOM;
  }
  size_t m = 0;
  for (size_t k = 0; k < t->nprop; k++) {
    if (!t->prop[k].stale) {
      v[m].uri = t->prop[k].uri;
      v[m].local = t->prop[k].local;
      m++;
    }
  }
  if (m > 1u) {
    qsort(v, m, sizeof(xmp_name), xmp_name_cmp);
  }
  *out = v;
  *n = m;
  return GIMG_OK;
}

/** Whether a property of the one tree is a property of the other too. */
static GIMG_Result xmp_shared_property(
    const xmp_tree * a, const xmp_tree * b, bool * shared) {
  *shared = false;
  xmp_name * x = NULL;
  xmp_name * y = NULL;
  size_t nx = 0, ny = 0;
  GIMG_Result r = xmp_names(a, &x, &nx);
  if (r == GIMG_OK) {
    r = xmp_names(b, &y, &ny);
  }
  for (size_t i = 0, j = 0; r == GIMG_OK && i < nx && j < ny;) {
    const int c = xmp_name_cmp(&x[i], &y[j]);
    if (c == 0) {
      *shared = true;
      break;
    }
    if (c < 0) {
      i++;
    }
    else {
      j++;
    }
  }
  gimg_free(a->alloc, x);
  gimg_free(b->alloc, y);
  return r;
}

/** Read @p s as a tree a merge can join: CORRUPT for one it cannot. */
static GIMG_Result xmp_parse_joinable(xmp_tree * t, const unsigned char * s, size_t len) {
  GIMG_Result r = xmp_parse(t, s, len);
  if (r == GIMG_OK && t->unsplittable && t->unsplittable != xmp_why_default_rdf) {
    // A typed node, an RDF attribute other than rdf:about, an attribute in no
    // namespace or text between properties: not the shape Part 1 gives an
    // XMP tree, so nothing a join could keep whole.
    r = GIMG_ERR_CORRUPT;
  }
  return r;
}

GIMG_NODISCARD GIMG_Result gimg_xmp_merge(const GIMG_Allocator * alloc,
    const unsigned char * main_packet, size_t main_len, const unsigned char * ext,
    size_t ext_len, unsigned char ** out, size_t * out_len) {
  if (!main_packet || !ext || !out || !out_len) {
    return GIMG_ERR_INTERNAL;
  }
  *out = NULL;
  *out_len = 0;
  xmp_tree m, e;
  memset(&m, 0, sizeof m);
  memset(&e, 0, sizeof e);
  m.alloc = e.alloc = gimg_alloc_or_default(alloc);
  m.collect = e.collect = true;
  GIMG_Result r = xmp_parse_joinable(&m, main_packet, main_len);
  if (r == GIMG_OK) {
    r = xmp_parse_joinable(&e, ext, ext_len);
  }
  bool shared = false;
  if (r == GIMG_OK) {
    r = xmp_shared_property(&m, &e, &shared);
  }
  if (r == GIMG_OK && shared) {
    // One data model tree holds a property once; two values for one name are
    // two trees, and which one Part 3's reader keeps is not said.
    r = GIMG_ERR_CORRUPT;
  }
  if (r == GIMG_OK) {
    xmp_out count = {NULL, 0};
    xmp_emit_merged(&count, &m, &e);
    xmp_out o = {(unsigned char *)gimg_malloc(m.alloc, count.len), 0};
    if (!o.buf) {
      r = GIMG_ERR_OOM;
    }
    else {
      xmp_emit_merged(&o, &m, &e);
      *out = o.buf;
      *out_len = o.len;
    }
  }
  xmp_tree_free(&m);
  xmp_tree_free(&e);
  return r;
}
