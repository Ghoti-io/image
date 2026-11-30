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
 * What this library reads of an XMP packet, and how it splits one for JPEG.
 *
 * XMP is otherwise carried as bytes and never parsed. Two things need more:
 * a JPEG's one APP1 segment holds 65,504 bytes of packet (65,533 bytes of
 * payload after the 29-byte namespace signature), Adobe XMP Specification Part
 * 3 ("Storage in files", 1.1.3.1) allows a packet of at most 65,502 there, and
 * a larger one is stored as a main packet plus *extended XMP*. The main packet
 * names the extended part with the
 * property xmpNote:HasExtendedXMP (namespace http://ns.adobe.com/xmp/note/),
 * whose value is the GUID: the MD5 digest of the extended serialization, as
 * 32 hexadecimal digits. The extended serialization is a whole XMP tree of its
 * own, without a packet wrapper, cut into portions that each go in an APP1 of
 * their own (see jpeg_internal.h).
 *
 * The reader here is an XML 1.0 tokenizer scoped to what an XMP packet is: an
 * optional x:xmpmeta (or x:xapmeta) element holding one rdf:RDF, whose
 * children are rdf:Description elements, whose attributes (other than
 * rdf:about, xml:lang and namespace declarations) and child elements are the
 * properties. Names are resolved through their namespace declarations, never
 * by prefix. A packet of any other shape - a DOCTYPE, a typed node, an
 * rdf:ID or rdf:nodeID, text where properties go, a UTF-16 packet - is
 * refused, not guessed at.
 *
 * Splitting keeps the packet's own x:xmpmeta and rdf:RDF start tags (and so
 * every declaration in them), keeps each rdf:Description's start tag
 * declarations, xml:lang and rdf:about, and copies each property byte for
 * byte. The properties stay in the main packet and are moved to the extended
 * part, in the order Part 3's 1.1.3.2 recommends, until the main packet fits:
 * xmp:Thumbnails (which Part 3 deletes and this moves), then every property in
 * the Camera Raw namespace, then photoshop:History, then the rest largest
 * first. A property is never cut in two.
 * Comments and processing instructions inside the tree, the packet's padding
 * and its original wrapper are not carried: the main packet gets a fresh
 * wrapper (`<?xpacket begin="..." id="W5M0MpCehiHzreSzNTczkc9d"?>` and
 * `<?xpacket end="w"?>`) and the extended part none. A stale
 * xmpNote:HasExtendedXMP in the source is dropped, and the main packet gets
 * one naming the new extended part.
 */

#ifndef GHOTI_IO_GIMG_SRC_META_XMP_INTERNAL_H
#define GHOTI_IO_GIMG_SRC_META_XMP_INTERNAL_H

#include <ghoti.io/image/macros.h>

#include <ghoti.io/image/allocator.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/meta.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The most packet a split puts in the main APP1: Part 3, 1.1.3.1 and its
 * Table 6, "at most 65502 bytes". One APP1 has room for 65,504 (65,533 bytes
 * of payload less the 29 of "http://ns.adobe.com/xap/1.0/" and its NUL); Part
 * 3 counts the marker's two bytes in the 65,535 as well, and a writer that
 * keeps to the smaller figure is read by both arithmetics. */
#define GIMG_XMP_JPEG_MAIN_MAX 65502u

/**
 * Whether the packet's main tree names extended XMP, and the GUID it names.
 *
 * @param packet The packet (an APP1 payload after its signature).
 * @param len Its length.
 * @param out_guid On GIMG_OK with *out_found set, the 32 hexadecimal digits of
 *   xmpNote:HasExtendedXMP as the packet spells them, NUL-terminated.
 * @param out_found Set when the property is there with a value of 32
 *   hexadecimal digits.
 * @return GIMG_OK (found or not); GIMG_ERR_CORRUPT when the packet is not an
 *   XMP tree this reader takes, so whether it names extended XMP cannot be
 *   told; GIMG_ERR_INTERNAL for a null argument.
 */
GIMG_NODISCARD GIMG_Result gimg_xmp_extended_guid(const unsigned char * packet,
    size_t len, char out_guid[33], bool * out_found);

/**
 * Split @p packet into a main packet of at most @p main_max bytes and an
 * extended serialization, as Part 3 lays out for JPEG (see the file comment).
 *
 * @param alloc Allocator for both outputs (NULL = default).
 * @param out_main The main packet, allocated; it names the extended part by
 *   its MD5 GUID through xmpNote:HasExtendedXMP.
 * @param out_ext The extended serialization, allocated; NULL (and
 *   *@p out_ext_len 0) when the tree, written without the source's padding,
 *   comments and wrapper, fits in @p main_max on its own, in which case the
 *   main packet names no extended XMP.
 * @param out_why On GIMG_ERR_UNSUPPORTED or GIMG_ERR_LIMIT, a sentence (a
 *   string literal) saying why the packet cannot be split.
 * @return GIMG_OK; GIMG_ERR_UNSUPPORTED for a packet this reader does not take
 *   (see the file comment); GIMG_ERR_LIMIT when the main packet does not fit
 *   even with every property moved out, or the extended part would be past
 *   the 4 GiB its 32-bit length can state; GIMG_ERR_OOM; GIMG_ERR_INTERNAL.
 */
GIMG_NODISCARD GIMG_Result gimg_xmp_split(const GIMG_Allocator * alloc,
    const unsigned char * packet, size_t len, size_t main_max,
    unsigned char ** out_main, size_t * out_main_len, unsigned char ** out_ext,
    size_t * out_ext_len, const char ** out_why);

/** The save report's sentence when gimg_meta_raw_xmp_copy() answers
 * GIMG_ERR_CORRUPT and a writer leaves the XMP out. */
#define GIMG_XMP_UNJOINABLE                                                    \
  "XMP dropped: the document's JPEG main and extended XMP do not make one "    \
  "packet (one of them is not an XMP tree, or a property is in both)"

/**
 * The XMP packet @p raw holds, as one, in memory of @p alloc's (NULL = the
 * default): what gimg_meta_raw_xmp() answers, except that @p prefer, a format
 * id or NULL, names the format whose block is taken first - a writer's own,
 * so that a packet it read comes back byte for byte.
 *
 * @return GIMG_OK; GIMG_ERR_UNSUPPORTED when @p raw (or NULL) holds none;
 *   GIMG_ERR_CORRUPT when a JPEG's main packet and the extended part it names
 *   do not make one tree (gimg_xmp_merge()); GIMG_ERR_OOM;
 *   GIMG_ERR_INTERNAL for a null @p out or @p out_len.
 */
GIMG_NODISCARD GIMG_Result gimg_meta_raw_xmp_copy(const GIMG_Allocator * alloc,
    const GIMG_Meta_Raw * raw, const char * prefer, unsigned char ** out,
    size_t * out_len);

/**
 * Join a JPEG's main packet and its extended serialization into one packet,
 * as Part 3 has a reader recompose them (1.1.3.1): one tree, the main
 * packet's x:xmpmeta and rdf:RDF around every Description of both, the
 * extended part's after the main packet's, and no xmpNote:HasExtendedXMP.
 *
 * Each Description of the extended part keeps its own start tag's
 * declarations and xml: attributes and is given the ones its packet's
 * rdf:RDF and x:xmpmeta gave it (and an empty default namespace where the
 * main packet's would otherwise reach it), so every name in it means what it
 * meant. Its properties are copied byte for byte. The result has a fresh
 * wrapper, as a split's main packet does; padding, comments and processing
 * instructions inside either tree are not carried.
 *
 * Whether @p ext is the extended part @p main_packet names is the caller's to
 * have checked (its MD5 against xmpNote:HasExtendedXMP).
 *
 * @return GIMG_OK; GIMG_ERR_CORRUPT when either is not an XMP tree this
 *   reader takes (gimg_xmp_extended_guid()'s refusals, and a typed node, an
 *   RDF attribute other than rdf:about, an attribute in no namespace or text
 *   between properties), or when a property is in both, so that the two do
 *   not make one tree; GIMG_ERR_OOM; GIMG_ERR_INTERNAL for a null argument.
 */
GIMG_NODISCARD GIMG_Result gimg_xmp_merge(const GIMG_Allocator * alloc,
    const unsigned char * main_packet, size_t main_len, const unsigned char * ext,
    size_t ext_len, unsigned char ** out, size_t * out_len);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GIMG_SRC_META_XMP_INTERNAL_H
