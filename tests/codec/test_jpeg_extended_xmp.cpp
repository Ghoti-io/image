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
 * Extended XMP in JPEG (Adobe XMP Specification Part 3): a main packet that
 * names, through xmpNote:HasExtendedXMP, the MD5 GUID of a second
 * serialization cut into APP1 segments of its own, each with the GUID, the
 * full length and its offset.
 *
 * Before 2026-11-29 none of it was read or written: the extension segments
 * stayed among the unknown APP segments, a packet larger than one APP1
 * refused the save with GIMG_ERR_LIMIT, and nothing checked anything. Here:
 * MD5 against RFC 1321's own suite; the packet reader and the split; the
 * loader's reassembly - in order, out of order, repeated, and every way a
 * set of segments can fail to make one - and the writer's, round trip,
 * splitting, and refusals; and three references that are not this library:
 * ImageMagick for the main packet and the extension segments' framing,
 * Pillow, hashlib and expat for the packet, the digest and the XML
 * (tests/data/jpeg/check_extended_xmp.py), and ExifTool, the one reader of
 * extended XMP pinned here, which merges what this writer split, writes
 * extended XMP this reader puts back together, and is asked which damaged
 * sets of segments make one (tests/data/jpeg/exiftool_extended_xmp.py).
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ghoti.io/image/codec.h>
#include <ghoti.io/image/core.h>
#include <ghoti.io/image/doc.h>
#include <ghoti.io/image/meta.h>
#include <ghoti.io/image/raster.h>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <map>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "../../src/codec/codec_internal.h"
#include "../../src/codec/jpeg/jpeg_internal.h"
#include "../../src/meta/md5_internal.h"
#include "../../src/meta/xmp_internal.h"
#include "../failing_allocator.h"
#include "../oracle_gate.h"

ORACLE_SENTINEL(JpegExtendedXmp, imagemagick)
ORACLE_SENTINEL(JpegExtendedXmp, pillow)
ORACLE_SENTINEL(JpegExtendedXmp, exiftool)

namespace {

using Bytes = std::vector<uint8_t>;

Bytes bytes_of(const std::string & s) {
  return Bytes(s.begin(), s.end());
}

std::string md5(const std::string & s) {
  char h[33];
  gimg_md5_hex(s.data(), s.size(), h);
  return h;
}

const std::string kRdf = "http://www.w3.org/1999/02/22-rdf-syntax-ns#";

/** The most packet Part 3 lets the main APP1 hold (1.1.3.1 and Table 6),
 * written out here rather than taken from the library, whose figure is
 * what is under test. */
constexpr size_t kPart3MainMax = 65502;
const std::string kWrapBegin =
    "<?xpacket begin=\"\xEF\xBB\xBF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>";
const std::string kWrapEnd = "<?xpacket end=\"w\"?>";

/** A main packet that names @p guid, and nothing else. */
std::string naming_packet(const std::string & guid) {
  return "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"" + kRdf +
      "\"><rdf:Description rdf:about=\"\" "
      "xmlns:xmpNote=\"http://ns.adobe.com/xmp/note/\" "
      "xmpNote:HasExtendedXMP=\"" +
      guid + "\"/></rdf:RDF></x:xmpmeta>";
}

/** An extended serialization of @p n bytes of description text. */
std::string extended_tree(size_t n) {
  std::string text;
  for (size_t i = 0; i < n; i++) {
    text.push_back((char)('a' + (i * 7 + i / 26) % 26));
  }
  return "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"" + kRdf +
      "\"><rdf:Description rdf:about=\"\" "
      "xmlns:dc=\"http://purl.org/dc/elements/1.1/\"><dc:source>" +
      text + "</dc:source></rdf:Description></rdf:RDF></x:xmpmeta>";
}

/** An extension segment's payload. */
Bytes ext_segment(const std::string & guid, uint32_t full, uint32_t offset,
    const std::string & data) {
  Bytes p = bytes_of(std::string("http://ns.adobe.com/xmp/extension/") + '\0');
  p.insert(p.end(), guid.begin(), guid.end());
  for (uint32_t v : {full, offset}) {
    for (int k = 24; k >= 0; k -= 8) {
      p.push_back((uint8_t)(v >> k));
    }
  }
  p.insert(p.end(), data.begin(), data.end());
  return p;
}

/** @p ext cut into portions of @p each bytes, in order. */
std::vector<Bytes> segments(
    const std::string & guid, const std::string & ext, size_t each) {
  std::vector<Bytes> out;
  for (size_t off = 0; off < ext.size(); off += each) {
    out.push_back(ext_segment(guid, (uint32_t)ext.size(), (uint32_t)off,
        ext.substr(off, each)));
  }
  return out;
}

Bytes main_segment(const std::string & packet) {
  Bytes p = bytes_of(std::string("http://ns.adobe.com/xap/1.0/") + '\0');
  p.insert(p.end(), packet.begin(), packet.end());
  return p;
}

/** A 16 x 16 gray JPEG from the library's writer. */
Bytes base_jpeg() {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(16, 16, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  memset(gimg_raster_pixels(r), 120, gimg_raster_stride_bytes(r) * 16u);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);
  GIMG_Stream * out = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&out), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  EXPECT_EQ(gimg_doc_save(doc, out, "jpeg", &o, nullptr), GIMG_OK);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(out, &data, &size));
  Bytes b(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  gimg_stream_destroy(out);
  gimg_doc_destroy(doc);
  return b;
}

/** @p jpeg with APP1 segments of @p payloads after its APP0s, in order. */
Bytes with_app1(const Bytes & jpeg, const std::vector<Bytes> & payloads) {
  size_t at = 2;
  while (at + 4 <= jpeg.size() && jpeg[at] == 0xFF && jpeg[at + 1] == 0xE0) {
    at += 2 + (((size_t)jpeg[at + 2] << 8) | jpeg[at + 3]);
  }
  Bytes out(jpeg.begin(), jpeg.begin() + (long)at);
  for (const Bytes & p : payloads) {
    EXPECT_LE(p.size(), 65533u);
    out.push_back(0xFF);
    out.push_back(0xE1);
    out.push_back((uint8_t)((p.size() + 2) >> 8));
    out.push_back((uint8_t)(p.size() + 2));
    out.insert(out.end(), p.begin(), p.end());
  }
  out.insert(out.end(), jpeg.begin() + (long)at, jpeg.end());
  return out;
}

/** The APP1 payloads of @p jpeg, in file order. */
std::vector<Bytes> app1s(const Bytes & jpeg) {
  std::vector<Bytes> out;
  size_t i = 2;
  while (i + 4 <= jpeg.size() && jpeg[i] == 0xFF && jpeg[i + 1] != 0xDA) {
    const size_t len = ((size_t)jpeg[i + 2] << 8) | jpeg[i + 3];
    if (jpeg[i + 1] == 0xE1) {
      out.emplace_back(jpeg.begin() + (long)i + 4,
          jpeg.begin() + (long)(i + 2 + len));
    }
    i += 2 + len;
  }
  return out;
}

struct Loaded {
  GIMG_Result load = GIMG_ERR_INTERNAL;
  Bytes main;      ///< GIMG_JPEG_RAW_APP1_XMP
  Bytes extended;  ///< GIMG_JPEG_RAW_APP1_XMP_EXTENDED
  bool has_extended = false;
  Bytes unknown;   ///< GIMG_JPEG_RAW_APP_UNKNOWN
  std::vector<std::string> said;
  std::vector<GIMG_Diag_Severity> severity;
  GIMG_Doc * doc = nullptr;
  ~Loaded() { gimg_doc_destroy(doc); }
};

bool block(const GIMG_Doc * doc, uint32_t id, Bytes * out) {
  const GIMG_Meta_Raw * raw = doc ? gimg_doc_meta_raw(doc) : nullptr;
  size_t size = 0;
  if (!raw || gimg_meta_raw_get(raw, "jpeg", id, nullptr, &size) != GIMG_OK) {
    return false;
  }
  out->resize(size);
  return gimg_meta_raw_get(raw, "jpeg", id, out->data(), &size) == GIMG_OK;
}

void load(const Bytes & file, Loaded * l, bool strict = false,
    const GIMG_Limits * limits = nullptr) {
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Load_Options o = GIMG_LOAD_OPTIONS_INIT;
  o.strict = strict ? 1u : 0u;
  o.limits = limits;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  l->load = gimg_doc_load(s, &o, &d, &l->doc);
  for (size_t i = 0; i < d.count; i++) {
    l->said.push_back(
        d.items[i].recommended_action ? d.items[i].recommended_action : "");
    l->severity.push_back(d.items[i].severity);
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  if (l->doc) {
    block(l->doc, GIMG_JPEG_RAW_APP1_XMP, &l->main);
    l->has_extended =
        block(l->doc, GIMG_JPEG_RAW_APP1_XMP_EXTENDED, &l->extended);
    block(l->doc, GIMG_JPEG_RAW_APP_UNKNOWN, &l->unknown);
  }
}

/** Save @p doc as JPEG with @p policy. */
GIMG_Result save(const GIMG_Doc * doc, Bytes * out,
    std::vector<std::string> * said = nullptr,
    GIMG_Meta_Policy policy = GIMG_META_PRESERVE_ALL) {
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  GIMG_Save_Options o = GIMG_SAVE_OPTIONS_INIT;
  o.metadata_policy = policy;
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
  rep.diagnostics = &d;
  const GIMG_Result r = gimg_doc_save(doc, s, "jpeg", &o, &rep);
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(s, &data, &size));
  out->assign(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  for (size_t i = 0; said && i < d.count; i++) {
    said->push_back(
        d.items[i].recommended_action ? d.items[i].recommended_action : "");
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return r;
}

/** A document of a gray picture whose XMP raw block is @p payload. */
GIMG_Doc * doc_with_xmp(const Bytes & payload, const Bytes * extended = nullptr) {
  GIMG_Raster * r = nullptr;
  EXPECT_EQ(gimg_raster_create(16, 16, &GIMG_PIXEL_GRAY8, GIMG_RASTER_OWNED,
                nullptr, 0, &r),
      GIMG_OK);
  memset(gimg_raster_pixels(r), 60, gimg_raster_stride_bytes(r) * 16u);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_from_raster(r, &doc), GIMG_OK);
  gimg_raster_destroy(r);
  GIMG_Meta_Raw * raw = nullptr;
  EXPECT_EQ(gimg_doc_ensure_meta_raw(doc, &raw), GIMG_OK);
  EXPECT_EQ(gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP,
                payload.data(), payload.size()),
      GIMG_OK);
  if (extended) {
    EXPECT_EQ(gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP_EXTENDED,
                  extended->data(), extended->size()),
        GIMG_OK);
  }
  return doc;
}

/**
 * A packet of about @p total bytes: two Descriptions whose namespaces are
 * declared on x:xmpmeta, rdf:RDF and the Descriptions themselves, attribute
 * and element properties of many sizes (each unique, so that each can be
 * found), a nested structure, a stale HasExtendedXMP, comments, and padding.
 * @p props receives each property as it is written.
 */
std::string big_packet(
    size_t total, std::vector<std::string> * props, bool stale = true) {
  std::string a = "<rdf:Description rdf:about=\"uuid:x\" "
                  "xmlns:t=\"http://example.com/t/\" "
                  "xmlns:xmpNote=\"http://ns.adobe.com/xmp/note/\"";
  std::string b = "<rdf:Description rdf:about=\"uuid:x\" "
                  "xmlns:u=\"http://example.com/u/\" xml:lang=\"en\"";
  std::string a_kids, b_kids;
  auto attr = [&](std::string & tag, const std::string & p) {
    tag += " " + p;
    props->push_back(p);
  };
  attr(a, "t:short=\"one\"");
  attr(a, "dc:format=\"image/jpeg\"");
  attr(b, "u:attr='single \"quoted\" value'");
  // The stale note, which the split drops and replaces.
  if (stale) {
    a += " xmpNote:HasExtendedXMP=\"0123456789ABCDEF0123456789ABCDEF\"";
  }
  size_t made = 0;
  for (int i = 0; made < total; i++) {
    std::string value(100u + (size_t)(i * 977) % 9000u, (char)('A' + i % 26));
    value += "#" + std::to_string(i);
    std::string p;
    if (i % 5 == 4) {
      p = "<u:s" + std::to_string(i) +
          " rdf:parseType=\"Resource\"><u:inner>" + value +
          "</u:inner><u:other>&amp;&lt;" + std::to_string(i) +
          "</u:other></u:s" + std::to_string(i) + ">";
      b_kids += p + "\n  <!-- a comment -->\n  ";
    }
    else {
      p = "<t:p" + std::to_string(i) + ">" + value + "</t:p" +
          std::to_string(i) + ">";
      a_kids += p + "\n  ";
    }
    props->push_back(p);
    made += p.size();
  }
  std::string packet = kWrapBegin +
      "\n<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"test 1.0\">\n"
      "<rdf:RDF xmlns:rdf=\"" +
      kRdf + "\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n" + a +
      ">\n  " + a_kids + "</rdf:Description>\n" + b + ">\n  " + b_kids +
      "</rdf:Description>\n</rdf:RDF>\n</x:xmpmeta>\n" +
      std::string(2048, ' ') + "\n" + kWrapEnd;
  return packet;
}

size_t count_of(const std::string & hay, const std::string & needle) {
  size_t n = 0;
  for (size_t at = hay.find(needle); at != std::string::npos;
       at = hay.find(needle, at + 1)) {
    n++;
  }
  return n;
}

std::string str(const Bytes & b) {
  return std::string(b.begin(), b.end());
}

std::string out_dir() {
  const std::string d = oracle_gate::repo_root() + "/tests/out/jpeg";
  std::error_code ec;
  std::filesystem::create_directories(d, ec);
  return d;
}

void write_file(const std::string & path, const std::string & bytes) {
  std::ofstream f(path, std::ios::binary);
  f.write(bytes.data(), (std::streamsize)bytes.size());
}

std::string read_file(const std::string & path) {
  std::ifstream f(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), {});
}

} // namespace

// ---------------------------------------------------------------------------
// MD5
// ---------------------------------------------------------------------------

// RFC 1321 A.5, the test suite the RFC gives, and lengths around the padding
// boundaries (55, 56, 63, 64 and 65 bytes, and two blocks), whose digests
// came from Python's hashlib.
TEST(JpegExtendedXmp, Md5IsRfc1321) {
  const struct {
    std::string in;
    const char * want;
  } suite[] = {
      {"", "D41D8CD98F00B204E9800998ECF8427E"},
      {"a", "0CC175B9C0F1B6A831C399E269772661"},
      {"abc", "900150983CD24FB0D6963F7D28E17F72"},
      {"message digest", "F96B697D7CB7938D525A2F31AAF161D0"},
      {"abcdefghijklmnopqrstuvwxyz", "C3FCD3D76192E4007DFB496CCA67E13B"},
      {"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789",
          "D174AB98D277D9F5A5611C2C9F419D9F"},
      {"1234567890123456789012345678901234567890123456789012345678901234567890"
       "1234567890",
          "57EDF4A22BE3C955AC49DA2E2107B67A"},
  };
  for (const auto & c : suite) {
    EXPECT_EQ(md5(c.in), c.want) << c.in;
  }
  const struct {
    size_t n;
    const char * want;
  } edges[] = {{55, "52C0E574E1198DE5FE3F8F11440DCB1B"},
      {56, "46C9907FC908EE68B1E7B8E71286A518"},
      {57, "1C805DD236C35CAB25FCB1BC73802C51"},
      {63, "A62F6D59E837867693F042F5B8F5A236"},
      {64, "7160B8FB5E9E4023D549C3971FBAEEAD"},
      {65, "70BD662E7AEFBDA85A0F7244167B7897"},
      {119, "E84905D4214F4D1CA56C2CDCC152B143"},
      {120, "E3EB5A6C8669EA01A8C185B8ABC8A5DC"},
      {128, "10B2DA1A82F16D99A81A7203FE9F02CB"},
      {1000, "10046F077F2082AC19676B8079F1CB1A"}};
  for (const auto & e : edges) {
    std::string in;
    for (size_t i = 0; i < e.n; i++) {
      in.push_back((char)((i * 7 + 3) & 255));
    }
    EXPECT_EQ(md5(in), e.want) << e.n;
  }
}

// ---------------------------------------------------------------------------
// The packet reader
// ---------------------------------------------------------------------------

TEST(JpegExtendedXmp, TheGuidIsFoundByNamespaceInEitherForm) {
  const std::string g = "8CCE90BBCC9DE708DE88EA20AA553D04";
  const std::string rdf_open =
      "<rdf:RDF xmlns:rdf=\"" + kRdf + "\"><rdf:Description rdf:about=\"\"";
  const struct {
    std::string packet;
    bool found;
  } cases[] = {
      {naming_packet(g), true},
      {kWrapBegin + naming_packet(g) + std::string(100, ' ') + kWrapEnd, true},
      // Another prefix for the same namespace.
      {rdf_open + " xmlns:n=\"http://ns.adobe.com/xmp/note/\" "
                  "n:HasExtendedXMP='" +
              g + "'/></rdf:RDF>",
          true},
      // The element form, white space round the value.
      {rdf_open + "><xmpNote:HasExtendedXMP "
                  "xmlns:xmpNote=\"http://ns.adobe.com/xmp/note/\">\n " +
              g + "\n</xmpNote:HasExtendedXMP></rdf:Description></rdf:RDF>",
          true},
      // Lower case is hexadecimal too.
      {naming_packet("8cce90bbcc9de708de88ea20aa553d04"), true},
      // The prefix spelled xmpNote, bound to another namespace.
      {rdf_open + " xmlns:xmpNote=\"http://example.com/not-note/\" "
                  "xmpNote:HasExtendedXMP=\"" +
              g + "\"/></rdf:RDF>",
          false},
      // Not 32 hexadecimal digits.
      {naming_packet(g.substr(0, 31)), false},
      {naming_packet(g.substr(0, 31) + "G"), false},
      // No property at all.
      {rdf_open + "/></rdf:RDF>", false},
  };
  for (const auto & c : cases) {
    char guid[33];
    bool found = true;
    ASSERT_EQ(gimg_xmp_extended_guid(
                  (const unsigned char *)c.packet.data(), c.packet.size(), guid,
                  &found),
        GIMG_OK)
        << c.packet;
    EXPECT_EQ(found, c.found) << c.packet;
    if (c.found) {
      EXPECT_STRCASEEQ(guid, g.c_str());
    }
  }
}

TEST(JpegExtendedXmp, APacketThatIsNotAnXmpTreeIsNotRead) {
  const std::string g = "8CCE90BBCC9DE708DE88EA20AA553D04";
  const std::string bad[] = {
      "not xml at all",
      "<!DOCTYPE x [<!ENTITY e \"x\">]>" + naming_packet(g),
      naming_packet(g).substr(0, 120),              // cut short
      "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>",    // no tree
      "<foo xmlns=\"http://example.com/\"></foo>", // another root
      // A prefix no declaration binds.
      "<rdf:RDF xmlns:rdf=\"" + kRdf +
          "\"><rdf:Description q:x=\"1\"/></rdf:RDF>",
      // A start tag with no space between its attributes.
      "<rdf:RDF xmlns:rdf=\"" + kRdf + "\"a=\"1\"></rdf:RDF>",
  };
  for (const std::string & p : bad) {
    char guid[33];
    bool found = true;
    EXPECT_EQ(gimg_xmp_extended_guid(
                  (const unsigned char *)p.data(), p.size(), guid, &found),
        GIMG_ERR_CORRUPT)
        << p;
    EXPECT_FALSE(found);
  }
  // UTF-16 (with its byte-order mark): XMP in JPEG is UTF-8.
  const unsigned char utf16[] = {0xFE, 0xFF, 0, '<', 0, 'x'};
  char guid[33];
  bool found = true;
  EXPECT_EQ(gimg_xmp_extended_guid(utf16, sizeof utf16, guid, &found),
      GIMG_ERR_CORRUPT);
}

// Every cut of a packet, and every byte of it changed, is read or refused and
// never read past (the sanitizer builds run this): the reader and the split
// see what the file holds, so they see every one of these.
TEST(JpegExtendedXmp, EveryCutAndChangeOfAPacketIsReadOrRefused) {
  std::vector<std::string> props;
  const std::string src = big_packet(600, &props);
  long read = 0, refused = 0, split = 0;
  auto one = [&](const std::string & p) {
    char guid[33];
    bool found = false;
    const GIMG_Result r = gimg_xmp_extended_guid(
        (const unsigned char *)p.data(), p.size(), guid, &found);
    ASSERT_TRUE(r == GIMG_OK || r == GIMG_ERR_CORRUPT) << (int)r;
    (r == GIMG_OK ? read : refused)++;
    unsigned char * m = nullptr;
    unsigned char * e = nullptr;
    size_t ml = 0, el = 0;
    const char * why = nullptr;
    // A small main packet, so that the split moves something.
    const GIMG_Result sr = gimg_xmp_split(nullptr,
        (const unsigned char *)p.data(), p.size(), 400, &m, &ml, &e, &el, &why);
    ASSERT_TRUE(sr == GIMG_OK || sr == GIMG_ERR_UNSUPPORTED ||
        sr == GIMG_ERR_LIMIT)
        << (int)sr;
    if (sr == GIMG_OK) {
      split++;
      EXPECT_LE(ml, 400u);
    }
    else {
      EXPECT_NE(why, nullptr);
    }
    std::free(m);
    std::free(e);
  };
  for (size_t n = 0; n <= src.size(); n++) {
    one(src.substr(0, n));
  }
  for (size_t i = 0; i < src.size(); i++) {
    for (char c : {'<', '>', '"', '\'', ':', ' ', '/', '\0'}) {
      std::string p = src;
      p[i] = c;
      one(p);
    }
  }
  std::printf("  %ld read, %ld refused, %ld split\n", read, refused, split);
  EXPECT_GT(read, 0);
  EXPECT_GT(refused, 0);
  EXPECT_GT(split, 0);
}

// ---------------------------------------------------------------------------
// The split
// ---------------------------------------------------------------------------

TEST(JpegExtendedXmp, ASplitKeepsEveryPropertyOnceAndFitsTheMainPacket) {
  for (size_t total : {size_t(70000), size_t(300000), size_t(3000000)}) {
    SCOPED_TRACE(total);
    std::vector<std::string> props;
    const std::string src = big_packet(total, &props);
    unsigned char * m = nullptr;
    unsigned char * e = nullptr;
    size_t ml = 0, el = 0;
    const char * why = nullptr;
    ASSERT_EQ(gimg_xmp_split(nullptr, (const unsigned char *)src.data(),
                  src.size(), GIMG_XMP_JPEG_MAIN_MAX, &m, &ml, &e, &el, &why),
        GIMG_OK)
        << (why ? why : "");
    ASSERT_NE(e, nullptr);
    const std::string main_p((const char *)m, ml);
    const std::string ext((const char *)e, el);
    std::free(m);
    std::free(e);
    EXPECT_LE(main_p.size(), (size_t)GIMG_XMP_JPEG_MAIN_MAX);
    // The main packet names the extended part by its digest, and only that.
    char guid[33];
    bool found = false;
    ASSERT_EQ(gimg_xmp_extended_guid((const unsigned char *)main_p.data(),
                  main_p.size(), guid, &found),
        GIMG_OK);
    ASSERT_TRUE(found);
    EXPECT_EQ(std::string(guid), md5(ext));
    EXPECT_EQ(count_of(main_p, "HasExtendedXMP"), 1u);
    EXPECT_EQ(count_of(ext, "HasExtendedXMP"), 0u);
    EXPECT_EQ(count_of(main_p, "0123456789ABCDEF"), 0u) << "the stale note";
    // The extended part is a tree of its own, with no wrapper.
    bool ext_found = true;
    EXPECT_EQ(gimg_xmp_extended_guid((const unsigned char *)ext.data(),
                  ext.size(), guid, &ext_found),
        GIMG_OK);
    EXPECT_EQ(ext.find("<?xpacket"), std::string::npos);
    EXPECT_EQ(main_p.compare(0, kWrapBegin.size(), kWrapBegin), 0);
    // Every property once, whole, in one part or the other; those moved are
    // the largest.
    size_t largest_kept = 0, smallest_moved = SIZE_MAX;
    for (const std::string & p : props) {
      const size_t in_main = count_of(main_p, p);
      const size_t in_ext = count_of(ext, p);
      EXPECT_EQ(in_main + in_ext, 1u) << p.substr(0, 60);
      if (in_main) {
        largest_kept = std::max(largest_kept, p.size());
      }
      if (in_ext) {
        smallest_moved = std::min(smallest_moved, p.size());
      }
    }
    EXPECT_LE(largest_kept, smallest_moved + 1u) << "largest moved first";
    // The source's own start tags are kept, declarations and toolkit with
    // them; each Description keeps its subject, declarations and language.
    EXPECT_NE(main_p.find("x:xmptk=\"test 1.0\""), std::string::npos);
    EXPECT_NE(ext.find("xmlns:dc=\"http://purl.org/dc/elements/1.1/\""),
        std::string::npos);
    EXPECT_GE(count_of(main_p, "rdf:about=\"uuid:x\""), 2u);
    EXPECT_EQ(count_of(main_p + ext, "xml:lang=\"en\""),
        count_of(main_p + ext, "xmlns:u="));
    EXPECT_EQ(count_of(main_p + ext, "<!--"), 0u) << "comments are not carried";
  }
}

TEST(JpegExtendedXmp, APacketThatFitsOnceItsPaddingIsGoneIsNotSplit) {
  const std::string tree = naming_packet("0123456789ABCDEF0123456789ABCDEF");
  const std::string src = kWrapBegin + tree + std::string(70000, ' ') + kWrapEnd;
  unsigned char * m = nullptr;
  unsigned char * e = nullptr;
  size_t ml = 0, el = 0;
  const char * why = nullptr;
  ASSERT_EQ(gimg_xmp_split(nullptr, (const unsigned char *)src.data(),
                src.size(), GIMG_XMP_JPEG_MAIN_MAX, &m, &ml, &e, &el, &why),
      GIMG_OK);
  EXPECT_EQ(e, nullptr);
  EXPECT_EQ(el, 0u);
  const std::string main_p((const char *)m, ml);
  std::free(m);
  EXPECT_LT(main_p.size(), 1000u);
  // A stale note names nothing there is, so it goes too.
  EXPECT_EQ(main_p.find("HasExtendedXMP"), std::string::npos);
}

// Part 3, 1.1.3.2: what leaves the main packet first is xmp:Thumbnails
// (Part 3 deletes it; this split never drops a property, so it moves it),
// then every Camera Raw property, then photoshop:History, and only then the
// rest, largest first. The packet is made so that the order can be seen: the
// one large ordinary property would make the main packet fit alone, and it
// stays, while the three groups go even where one of them is a few bytes.
TEST(JpegExtendedXmp, ASplitMovesWhatPartThreeNamesBeforeTheLargest) {
  const std::string crs = "http://ns.adobe.com/camera-raw-settings/1.0/";
  const std::string ps = "http://ns.adobe.com/photoshop/1.0/";
  const std::string xmpns = "http://ns.adobe.com/xap/1.0/";
  const std::string small_crs = "crs:Exposure=\"+0.50\"";
  const std::string big_crs =
      "<crs:ToneCurve>" + std::string(3000, 'c') + "</crs:ToneCurve>";
  const std::string thumbs = "<xmp:Thumbnails rdf:parseType=\"Resource\">"
                             "<xmp:image>" +
      std::string(5000, 't') + "</xmp:image></xmp:Thumbnails>";
  const std::string history =
      "<photoshop:History>" + std::string(4000, 'h') + "</photoshop:History>";
  const std::string large =
      "<o:Large>" + std::string(60000, 'L') + "</o:Large>";
  const std::string filler =
      "<o:Filler>" + std::string(4000, 'f') + "</o:Filler>";
  // A photoshop property that is not History stays with the ordinary ones.
  const std::string other_ps = "photoshop:City=\"Somewhere\"";
  const std::string src = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
                          "xmlns:rdf=\"" +
      kRdf + "\"><rdf:Description rdf:about=\"\" xmlns:crs=\"" + crs +
      "\" xmlns:photoshop=\"" + ps + "\" xmlns:xmp=\"" + xmpns +
      "\" xmlns:o=\"http://example.com/o/\" " + small_crs + " " + other_ps +
      ">" + large + thumbs + big_crs + history + filler +
      "</rdf:Description></rdf:RDF></x:xmpmeta>";
  ASSERT_GT(src.size(), (size_t)GIMG_XMP_JPEG_MAIN_MAX);
  unsigned char * m = nullptr;
  unsigned char * e = nullptr;
  size_t ml = 0, el = 0;
  const char * why = nullptr;
  ASSERT_EQ(gimg_xmp_split(nullptr, (const unsigned char *)src.data(),
                src.size(), GIMG_XMP_JPEG_MAIN_MAX, &m, &ml, &e, &el, &why),
      GIMG_OK)
      << (why ? why : "");
  ASSERT_NE(e, nullptr);
  const std::string main_p((const char *)m, ml);
  const std::string ext((const char *)e, el);
  std::free(m);
  std::free(e);
  EXPECT_LE(main_p.size(), (size_t)GIMG_XMP_JPEG_MAIN_MAX);
  for (const std::string & moved : {thumbs, small_crs, big_crs, history}) {
    EXPECT_EQ(count_of(ext, moved), 1u) << moved.substr(0, 40);
    EXPECT_EQ(count_of(main_p, moved), 0u) << moved.substr(0, 40);
  }
  for (const std::string & kept : {large, filler, other_ps}) {
    EXPECT_EQ(count_of(main_p, kept), 1u) << kept.substr(0, 40);
    EXPECT_EQ(count_of(ext, kept), 0u) << kept.substr(0, 40);
  }
}

// Part 3 gives the main packet at most 65,502 bytes (1.1.3.1 and Table 6),
// two fewer than one APP1 holds. A splittable packet of 65,502 is written
// whole and one of 65,503 is split; one of 65,503 that cannot be split still
// fits an APP1 and is written whole rather than refused.
TEST(JpegExtendedXmp, TheMainPacketIsHeldToPartThreesFigure) {
  const std::string head = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
                           "xmlns:rdf=\"" +
      kRdf + "\"><rdf:Description rdf:about=\"\" "
             "xmlns:o=\"http://example.com/o/\"><o:a>";
  const std::string mid = "</o:a><o:b>";
  const std::string tail = "</o:b></rdf:Description></rdf:RDF></x:xmpmeta>";
  auto packet_of = [&](size_t n) {
    const size_t body = n - head.size() - mid.size() - tail.size();
    return head + std::string(body / 2, 'a') + mid +
        std::string(body - body / 2, 'b') + tail;
  };
  EXPECT_EQ((size_t)GIMG_XMP_JPEG_MAIN_MAX, kPart3MainMax);
  for (size_t n : {size_t(65502), size_t(65503), size_t(65504)}) {
    SCOPED_TRACE(n);
    const std::string src = packet_of(n);
    ASSERT_EQ(src.size(), n);
    GIMG_Doc * doc = doc_with_xmp(main_segment(src));
    Bytes out;
    ASSERT_EQ(save(doc, &out), GIMG_OK);
    gimg_doc_destroy(doc);
    const std::vector<Bytes> got = app1s(out);
    if (n <= kPart3MainMax) {
      ASSERT_EQ(got.size(), 1u);
      EXPECT_EQ(got[0], main_segment(src)) << "written as it is";
      continue;
    }
    ASSERT_GE(got.size(), 2u) << "split";
    EXPECT_LE(got[0].size(), 29u + kPart3MainMax);
    Loaded l;
    load(out, &l, true);
    ASSERT_EQ(l.load, GIMG_OK);
    ASSERT_TRUE(l.has_extended);
    // Each of the two properties once, whole, in one part or the other.
    const size_t body = n - head.size() - mid.size() - tail.size();
    const std::string all = str(l.main) + str(l.extended);
    const std::string a = "<o:a>" + std::string(body / 2, 'a') + "</o:a>";
    const std::string b =
        "<o:b>" + std::string(body - body / 2, 'b') + "</o:b>";
    EXPECT_EQ(count_of(all, a), 1u);
    EXPECT_EQ(count_of(all, b), 1u);
    EXPECT_EQ(count_of(all, "<o:a>") + count_of(all, "<o:b>"), 2u);
  }
  // Not an XMP tree, so not splittable, and still one APP1.
  const std::string odd = "<not xml " + std::string(65503 - 9, 'v');
  ASSERT_EQ(odd.size(), 65503u);
  GIMG_Doc * doc = doc_with_xmp(main_segment(odd));
  Bytes out;
  std::vector<std::string> said;
  ASSERT_EQ(save(doc, &out, &said), GIMG_OK);
  gimg_doc_destroy(doc);
  EXPECT_TRUE(said.empty());
  const std::vector<Bytes> got = app1s(out);
  ASSERT_EQ(got.size(), 1u);
  EXPECT_EQ(got[0], main_segment(odd));
}

TEST(JpegExtendedXmp, APacketOfAShapeASplitCannotKeepIsRefused) {
  const std::string pad(70000, 'v');
  const std::string rdf = "<rdf:RDF xmlns:rdf=\"" + kRdf + "\">";
  const struct {
    std::string packet;
    GIMG_Result want;
  } cases[] = {
      {"<not xml " + pad, GIMG_ERR_UNSUPPORTED},
      {rdf + "<foo:Thing xmlns:foo=\"http://example.com/\"><foo:v>" + pad +
              "</foo:v></foo:Thing></rdf:RDF>",
          GIMG_ERR_UNSUPPORTED}, // a typed node
      {rdf + "<rdf:Description rdf:ID=\"a\" xmlns:t=\"http://example.com/t/\">"
             "<t:v>" +
              pad + "</t:v></rdf:Description></rdf:RDF>",
          GIMG_ERR_UNSUPPORTED},
      {rdf + "<rdf:Description plain=\"1\" xmlns:t=\"http://example.com/t/\">"
             "<t:v>" +
              pad + "</t:v></rdf:Description></rdf:RDF>",
          GIMG_ERR_UNSUPPORTED},
      {rdf + "<rdf:Description xmlns:t=\"http://example.com/t/\">text<t:v>" +
              pad + "</t:v></rdf:Description></rdf:RDF>",
          GIMG_ERR_UNSUPPORTED},
      {"<RDF xmlns=\"" + kRdf +
              "\"><Description xmlns:t=\"http://example.com/t/\"><t:v>" + pad +
              "</t:v></Description></RDF>",
          GIMG_ERR_UNSUPPORTED}, // RDF in the default namespace
      // The rdf:RDF start tag, which both parts keep, is larger than the main
      // packet may be, so nothing moved out can make it fit. (A Description's
      // own declarations go wherever its properties go.)
      {"<rdf:RDF xmlns:rdf=\"" + kRdf + "\" xmlns:big=\"http://example.com/" +
              pad +
              "\"><rdf:Description xmlns:t=\"http://example.com/t/\"><t:v>1"
              "</t:v></rdf:Description></rdf:RDF>",
          GIMG_ERR_LIMIT},
  };
  for (const auto & c : cases) {
    unsigned char * m = nullptr;
    unsigned char * e = nullptr;
    size_t ml = 0, el = 0;
    const char * why = nullptr;
    EXPECT_EQ(gimg_xmp_split(nullptr, (const unsigned char *)c.packet.data(),
                  c.packet.size(), GIMG_XMP_JPEG_MAIN_MAX, &m, &ml, &e, &el,
                  &why),
        c.want)
        << c.packet.substr(0, 80);
    EXPECT_NE(why, nullptr);
    EXPECT_EQ(m, nullptr);
    EXPECT_EQ(e, nullptr);
  }
}

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------

namespace {

const std::string kExt = extended_tree(150000);
const std::string kGuid = md5(kExt);

} // namespace

TEST(JpegExtendedXmp, ExtendedXmpIsReassembledInAnyOrder) {
  const Bytes base = base_jpeg();
  const Bytes main_p = main_segment(naming_packet(kGuid));
  std::vector<Bytes> in_order = segments(kGuid, kExt, 65400);
  ASSERT_EQ(in_order.size(), 3u);
  const Bytes stranger = {'h', 'e', 'l', 'l', 'o', 0};
  const struct {
    const char * name;
    std::vector<Bytes> apps;
  } files[] = {
      {"in order", {main_p, in_order[0], in_order[1], in_order[2]}},
      {"reversed", {main_p, in_order[2], in_order[1], in_order[0]}},
      {"main packet last", {in_order[1], in_order[0], in_order[2], main_p}},
      {"a segment repeated", {main_p, in_order[0], in_order[1], in_order[1],
                                 in_order[2]}},
      {"overlapping portions that agree",
          {main_p, ext_segment(kGuid, (uint32_t)kExt.size(), 0,
                       kExt.substr(0, 60000)),
              ext_segment(kGuid, (uint32_t)kExt.size(), 50000,
                  kExt.substr(50000, 60000)),
              ext_segment(kGuid, (uint32_t)kExt.size(), 100000,
                  kExt.substr(100000))}},
      {"among other APP1 segments", {stranger, in_order[0], main_p,
                                        in_order[1], stranger, in_order[2]}},
  };
  for (const auto & f : files) {
    SCOPED_TRACE(f.name);
    Loaded l;
    load(with_app1(base, f.apps), &l, true);
    ASSERT_EQ(l.load, GIMG_OK) << (l.said.empty() ? "" : l.said[0]);
    EXPECT_TRUE(l.said.empty());
    EXPECT_EQ(l.main, main_p);
    ASSERT_TRUE(l.has_extended) << "this used to be left among unknown segments";
    EXPECT_EQ(str(l.extended), kExt);
    // What it was made of left the unknown segments; anything else stayed.
    EXPECT_EQ(count_of(str(l.unknown), "http://ns.adobe.com/xmp/extension/"),
        0u);
    EXPECT_EQ(count_of(str(l.unknown), "hello"),
        (size_t)std::count(f.apps.begin(), f.apps.end(), stranger));
  }
}

TEST(JpegExtendedXmp, SegmentsThatDoNotMakeOneAreKeptAsTheyCameAndSaid) {
  const Bytes base = base_jpeg();
  const Bytes main_p = main_segment(naming_packet(kGuid));
  const std::vector<Bytes> s = segments(kGuid, kExt, 65400);
  const uint32_t full = (uint32_t)kExt.size();
  const std::string other = md5("something else");
  std::string flipped = kExt;
  flipped[70000] ^= 1;
  const std::string wrong_guid = md5(kExt + " ");
  const struct {
    const char * name;
    std::vector<Bytes> apps;
    const char * said;
  } cases[] = {
      {"a portion missing", {main_p, s[0], s[2]},
          "extended XMP is missing a part; not reassembled, kept as unknown "
          "segments"},
      {"the last portion missing", {main_p, s[0], s[1]},
          "extended XMP is missing a part; not reassembled, kept as unknown "
          "segments"},
      {"a byte changed", {main_p, s[0],
                             ext_segment(kGuid, full, 65400,
                                 flipped.substr(65400, 65400)),
                             s[2]},
          "extended XMP does not match the digest its main packet names; not "
          "reassembled, kept as unknown segments"},
      {"the main packet names another digest",
          {main_segment(naming_packet(wrong_guid)),
              ext_segment(wrong_guid, full, 0, kExt.substr(0, 65400)),
              ext_segment(wrong_guid, full, 65400, kExt.substr(65400, 65400)),
              ext_segment(wrong_guid, full, 130800, kExt.substr(130800))},
          "extended XMP does not match the digest its main packet names; not "
          "reassembled, kept as unknown segments"},
      {"lengths disagree", {main_p, s[0], ext_segment(kGuid, full + 1, 65400,
                                              kExt.substr(65400, 65400)),
                               s[2]},
          "extended XMP segments disagree about its length; not reassembled, "
          "kept as unknown segments"},
      {"a portion past the length", {main_p, s[0], s[1],
                                        ext_segment(kGuid, full, full - 10,
                                            kExt.substr(full - 20))},
          "an extended XMP segment runs past the length it states; not "
          "reassembled, kept as unknown segments"},
      {"overlapping portions that disagree",
          {main_p, s[0], s[1], s[2],
              ext_segment(kGuid, full, 40000, flipped.substr(40000, 65000))},
          "extended XMP segments disagree about the same bytes; not "
          "reassembled, kept as unknown segments"},
      {"no main packet", {s[0], s[1], s[2]},
          "extended XMP segments with no main XMP packet to name them; kept "
          "as unknown segments"},
      {"a main packet that names none",
          {main_segment("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
                        "xmlns:rdf=\"" +
               kRdf + "\"/></x:xmpmeta>"),
              s[0], s[1], s[2]},
          "extended XMP segments the main XMP packet does not name; kept as "
          "unknown segments"},
      {"a main packet that does not parse",
          {main_segment("<x:xmpmeta"), s[0], s[1], s[2]},
          "the main XMP packet could not be read, so the extended XMP "
          "segments were not reassembled; kept as unknown segments"},
      {"named, and none in the file", {main_p},
          "the main XMP packet names extended XMP the file does not hold"},
      {"named, and only another GUID's",
          {main_p, ext_segment(other, 10, 0, "0123456789")},
          "extended XMP segments of another GUID than the main XMP packet "
          "names, or too short for their header; kept as unknown segments"},
      {"length zero", {main_p, ext_segment(kGuid, 0, 0, "")},
          "extended XMP of length zero; kept as unknown segments"},
  };
  for (const auto & c : cases) {
    SCOPED_TRACE(c.name);
    const Bytes file = with_app1(base, c.apps);
    Loaded l;
    load(file, &l);
    ASSERT_EQ(l.load, GIMG_OK);
    EXPECT_FALSE(l.has_extended);
    ASSERT_FALSE(l.said.empty()) << "this used to say nothing";
    EXPECT_NE(std::find(l.said.begin(), l.said.end(), std::string(c.said)),
        l.said.end())
        << l.said.back();
    // Every extension segment the file holds is still there, as it came.
    size_t held = 0;
    for (const Bytes & a : c.apps) {
      held += a.size() >= 35 &&
              memcmp(a.data(), "http://ns.adobe.com/xmp/extension/", 34) == 0
          ? 1u
          : 0u;
    }
    EXPECT_EQ(count_of(str(l.unknown), "http://ns.adobe.com/xmp/extension/"),
        held);
    Loaded strict;
    load(file, &strict, true);
    EXPECT_EQ(strict.load, GIMG_ERR_CORRUPT);
  }
  // Another GUID's segments beside a whole set of the main packet's: the set
  // is reassembled, and the strays are kept and said.
  Loaded l;
  load(with_app1(base, {main_p, s[0], ext_segment(other, 10, 0, "0123456789"),
                           s[1], s[2]}),
      &l);
  ASSERT_EQ(l.load, GIMG_OK);
  EXPECT_TRUE(l.has_extended);
  EXPECT_EQ(str(l.extended), kExt);
  ASSERT_EQ(l.said.size(), 1u);
  EXPECT_EQ(count_of(str(l.unknown), "http://ns.adobe.com/xmp/extension/"), 1u);
}

TEST(JpegExtendedXmp, ExtendedXmpIsHeldToTheMetadataCaps) {
  const Bytes base = base_jpeg();
  const Bytes file = with_app1(base, [] {
    std::vector<Bytes> a = {main_segment(naming_packet(kGuid))};
    for (const Bytes & s : segments(kGuid, kExt, 65400)) {
      a.push_back(s);
    }
    return a;
  }());
  GIMG_Limits cap = GIMG_LIMITS_INIT;
  cap.max_metadata_size = kExt.size() - 1u;
  Loaded refused;
  load(file, &refused, false, &cap);
  EXPECT_EQ(refused.load, GIMG_ERR_LIMIT);
  cap.max_metadata_size = kExt.size();
  Loaded kept;
  load(file, &kept, false, &cap);
  EXPECT_EQ(kept.load, GIMG_OK);
  EXPECT_TRUE(kept.has_extended);
  // A length past the built-in guard (no cap set) is not taken on the file's
  // word: the segments stay as they came, and it is said.
  const std::string g = md5("x");
  Loaded big;
  load(with_app1(base, {main_segment(naming_packet(g)),
                           ext_segment(g, 5u << 20, 0, "<x/>")}),
      &big);
  ASSERT_EQ(big.load, GIMG_OK);
  EXPECT_FALSE(big.has_extended);
  ASSERT_EQ(big.said.size(), 1u);
  EXPECT_EQ(big.said[0],
      "extended XMP past the built-in size guard; not reassembled, kept as "
      "unknown segments");
}

// A refused allocation anywhere in the load of a file with extended XMP fails
// the load with GIMG_ERR_OOM, or the load succeeds with every block a clean
// load keeps: the reassembly never leaves the extended part, or the segments
// it is made of, half moved.
TEST(JpegExtendedXmp, ALoadUnderAFailedAllocationKeepsAllOrFails) {
  std::vector<Bytes> apps = {main_segment(naming_packet(kGuid))};
  for (const Bytes & s : segments(kGuid, kExt, 65400)) {
    apps.push_back(s);
  }
  apps.push_back({'h', 'e', 'l', 'l', 'o', 0});
  const Bytes file = with_app1(base_jpeg(), apps);
  GIMG_Codec * codec = gimg_codec_by_name("jpeg");
  ASSERT_NE(codec, nullptr);
  const GIMG_Allocator * saved = codec->allocator;
  gimg_test::Failing probe;
  gimg_test::init(probe);
  codec->allocator = &probe.a;
  Loaded clean;
  load(file, &clean);
  codec->allocator = saved;
  ASSERT_EQ(clean.load, GIMG_OK);
  ASSERT_TRUE(clean.has_extended);
  long ok = 0;
  for (long n = 1; n <= probe.attempts; n++) {
    gimg_test::Failing f;
    gimg_test::init(f);
    f.fail_at = n;
    codec->allocator = &f.a;
    {
      Loaded l;
      load(file, &l);
      if (l.load == GIMG_OK) {
        ok++;
        EXPECT_TRUE(l.has_extended) << n;
        EXPECT_EQ(l.extended, clean.extended) << n;
        EXPECT_EQ(l.unknown, clean.unknown) << n;
        EXPECT_EQ(l.main, clean.main) << n;
      }
      else {
        EXPECT_EQ(l.load, GIMG_ERR_OOM) << n;
      }
    }
    codec->allocator = saved;
  }
  std::printf("  %ld allocations, %ld loads succeeded\n", probe.attempts, ok);
}

// ---------------------------------------------------------------------------
// Writing
// ---------------------------------------------------------------------------

TEST(JpegExtendedXmp, ALoadedExtendedXmpIsWrittenBackBehindItsMainPacket) {
  const Bytes main_p = main_segment(naming_packet(kGuid));
  // Portions of a size this writer does not use, out of order, so that what
  // comes back is the writer's own cutting.
  std::vector<Bytes> s = segments(kGuid, kExt, 40000);
  std::reverse(s.begin(), s.end());
  s.insert(s.begin() + 1, main_p);
  Loaded l;
  load(with_app1(base_jpeg(), s), &l);
  ASSERT_TRUE(l.has_extended);
  Bytes out;
  ASSERT_EQ(save(l.doc, &out), GIMG_OK);
  const std::vector<Bytes> got = app1s(out);
  ASSERT_GE(got.size(), 4u);
  EXPECT_EQ(got[0], main_p) << "the main packet, unchanged";
  const std::vector<Bytes> want = segments(kGuid, kExt, 65533 - 75);
  ASSERT_EQ(got.size(), 1u + want.size());
  for (size_t i = 0; i < want.size(); i++) {
    EXPECT_EQ(got[1 + i], want[i]) << "segment " << i;
  }
  Loaded again;
  load(out, &again, true);
  ASSERT_EQ(again.load, GIMG_OK);
  EXPECT_EQ(again.main, main_p);
  EXPECT_EQ(str(again.extended), kExt);
}

TEST(JpegExtendedXmp, APacketTooLargeForOneSegmentIsSplitOnSave) {
  std::vector<std::string> props;
  const std::string src = big_packet(400000, &props);
  GIMG_Doc * doc = doc_with_xmp(main_segment(src));
  Bytes out;
  std::vector<std::string> said;
  ASSERT_EQ(save(doc, &out, &said), GIMG_OK)
      << "this used to refuse the save with GIMG_ERR_LIMIT";
  gimg_doc_destroy(doc);
  EXPECT_TRUE(said.empty());
  for (const Bytes & a : app1s(out)) {
    EXPECT_LE(a.size(), 65533u);
  }
  Loaded l;
  load(out, &l, true);
  ASSERT_EQ(l.load, GIMG_OK);
  ASSERT_TRUE(l.has_extended);
  ASSERT_GT(l.main.size(), 29u);
  const std::string main_p(l.main.begin() + 29, l.main.end());
  EXPECT_LE(main_p.size(), kPart3MainMax);
  const std::string ext = str(l.extended);
  for (const std::string & p : props) {
    EXPECT_EQ(count_of(main_p, p) + count_of(ext, p), 1u) << p.substr(0, 60);
  }
  // And saved again, it is written back as it was read.
  Bytes twice;
  ASSERT_EQ(save(l.doc, &twice), GIMG_OK);
  EXPECT_EQ(app1s(twice), app1s(out));
}

TEST(JpegExtendedXmp, WhatCannotBeWrittenIsRefusedOrReported) {
  const std::string pad(70000, 'v');
  // Too large and not an XMP packet: refused, and why.
  {
    GIMG_Doc * doc = doc_with_xmp(bytes_of("not a signature" + pad));
    Bytes out;
    std::vector<std::string> said;
    EXPECT_EQ(save(doc, &out, &said), GIMG_ERR_LIMIT);
    gimg_doc_destroy(doc);
    ASSERT_EQ(said.size(), 1u);
    EXPECT_EQ(said[0],
        "XMP not written: a block larger than one JPEG APP1 segment that is "
        "not an XMP packet, so it cannot be split into extended XMP");
    EXPECT_TRUE(out.empty());
  }
  // Too large and of a shape a split cannot keep.
  {
    GIMG_Doc * doc = doc_with_xmp(main_segment("<not xml " + pad));
    Bytes out;
    std::vector<std::string> said;
    EXPECT_EQ(save(doc, &out, &said), GIMG_ERR_LIMIT);
    gimg_doc_destroy(doc);
    ASSERT_EQ(said.size(), 1u);
    EXPECT_EQ(said[0],
        "the XMP packet is not a well-formed XMP tree, so it cannot be split "
        "into main and extended XMP");
  }
  // Too large, beside an extended part of its own.
  {
    std::vector<std::string> props;
    const Bytes ext = bytes_of(kExt);
    GIMG_Doc * doc =
        doc_with_xmp(main_segment(big_packet(100000, &props)), &ext);
    Bytes out;
    std::vector<std::string> said;
    EXPECT_EQ(save(doc, &out, &said), GIMG_ERR_LIMIT);
    gimg_doc_destroy(doc);
    ASSERT_EQ(said.size(), 1u);
    EXPECT_EQ(said[0],
        "XMP not written: a main XMP packet larger than one JPEG APP1 segment "
        "beside extended XMP of its own; the two cannot be split again");
  }
  // An extended part the main packet does not name: the main packet is
  // written, the extended part is not, and that is reported.
  for (const std::string & packet :
      {naming_packet(md5("other")), std::string("<x:xmpmeta/>")}) {
    const Bytes ext = bytes_of(kExt);
    GIMG_Doc * doc = doc_with_xmp(main_segment(packet), &ext);
    Bytes out;
    std::vector<std::string> said;
    EXPECT_EQ(save(doc, &out, &said), GIMG_OK);
    gimg_doc_destroy(doc);
    const std::vector<Bytes> got = app1s(out);
    ASSERT_EQ(got.size(), 1u);
    EXPECT_EQ(got[0], main_segment(packet));
    ASSERT_EQ(said.size(), 1u);
    EXPECT_EQ(said[0],
        "XMP dropped: the extended XMP, which the main XMP packet does not "
        "name by its digest (xmpNote:HasExtendedXMP)");
  }
  // STRIP_GPS leaves XMP out, both parts.
  {
    const Bytes ext = bytes_of(kExt);
    GIMG_Doc * doc = doc_with_xmp(main_segment(naming_packet(kGuid)), &ext);
    Bytes out;
    EXPECT_EQ(save(doc, &out, nullptr, GIMG_META_STRIP_GPS), GIMG_OK);
    gimg_doc_destroy(doc);
    EXPECT_TRUE(app1s(out).empty());
  }
}

// ---------------------------------------------------------------------------
// What other readers make of what this library wrote
// ---------------------------------------------------------------------------

namespace {

/** Run @p argv against @p reference, standard output into @p out. */
int ask(const char * reference, const std::vector<std::string> & argv,
    std::string * out) {
  const std::string path = out_dir() + "/extended_xmp_oracle.out";
  oracle_gate::Call c;
  c.reference = reference;
  c.scratch = {out_dir()};
  c.argv = argv;
  c.stdout_path = path;
  const int rc = oracle_gate::run(c);
  *out = read_file(path);
  return rc;
}

/** The written file, and the packet it was written from, on disk. */
struct Written {
  std::string jpeg_path, source_path;
  Bytes jpeg;
  std::string main_packet;
  std::string extension_payloads; ///< Every extension APP1 payload, in order.
};

Written write_split(const std::string & name, size_t total) {
  Written w;
  std::vector<std::string> props;
  const std::string src = big_packet(total, &props);
  GIMG_Doc * doc = doc_with_xmp(main_segment(src));
  EXPECT_EQ(save(doc, &w.jpeg), GIMG_OK);
  gimg_doc_destroy(doc);
  for (const Bytes & a : app1s(w.jpeg)) {
    const std::string s = str(a);
    if (s.compare(0, 35, std::string("http://ns.adobe.com/xmp/extension/") +
                             '\0') == 0) {
      w.extension_payloads += s;
    }
    else if (s.compare(0, 29, std::string("http://ns.adobe.com/xap/1.0/") +
                                  '\0') == 0) {
      w.main_packet = s.substr(29);
    }
  }
  w.jpeg_path = out_dir() + "/" + name + ".jpg";
  w.source_path = out_dir() + "/" + name + ".xmp";
  write_file(w.jpeg_path, str(w.jpeg));
  write_file(w.source_path, src);
  return w;
}

} // namespace

// ImageMagick reads the main packet as the "xmp" profile and every other
// APP1 payload, concatenated, as "app1": a JPEG marker reader that is not
// this library's says where each segment begins and ends, and what it holds.
TEST(JpegExtendedXmp, ImageMagickReadsTheSegmentsAsWritten) {
  if (!oracle_gate::reachable("imagemagick")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  for (size_t total : {size_t(200000), size_t(1000000)}) {
    const Written w =
        write_split("extended_xmp_im_" + std::to_string(total), total);
    ASSERT_FALSE(w.extension_payloads.empty());
    std::string got;
    ASSERT_EQ(ask("imagemagick", {"magick", w.jpeg_path, "xmp:-"}, &got), 0);
    EXPECT_EQ(got, w.main_packet) << "the main packet";
    ASSERT_EQ(ask("imagemagick", {"magick", w.jpeg_path, "app1:-"}, &got), 0);
    EXPECT_EQ(got.size(), w.extension_payloads.size());
    EXPECT_TRUE(got == w.extension_payloads) << "the extension segments";
  }
}

// Pillow reads the main packet; the script walks the segments itself,
// reassembles them, takes the digest with hashlib and parses all three trees
// with expat, and compares the properties with the source packet's.
TEST(JpegExtendedXmp, PillowHashlibAndExpatReadWhatWasWritten) {
  if (!oracle_gate::reachable("pillow")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  const std::string script =
      std::string(GIMG_TEST_DATA_JPEG) + "/check_extended_xmp.py";
  for (size_t total : {size_t(200000), size_t(1000000)}) {
    const Written w =
        write_split("extended_xmp_py_" + std::to_string(total), total);
    std::string got;
    const int rc = ask("pillow",
        {"python3", script, w.jpeg_path, w.source_path, "--expect-extended"},
        &got);
    EXPECT_EQ(rc, 0) << got;
    EXPECT_NE(got.find("\nOK\n"), std::string::npos) << got;
  }
  // The control: a packet that fits one segment is written whole, and the
  // script, told to expect extended XMP, says there is none.
  std::vector<std::string> props;
  const std::string small = big_packet(5000, &props, false);
  GIMG_Doc * doc = doc_with_xmp(main_segment(small));
  Bytes jpeg;
  ASSERT_EQ(save(doc, &jpeg), GIMG_OK);
  gimg_doc_destroy(doc);
  const std::string jpeg_path = out_dir() + "/extended_xmp_py_control.jpg";
  const std::string source_path = out_dir() + "/extended_xmp_py_control.xmp";
  write_file(jpeg_path, str(jpeg));
  write_file(source_path, small);
  std::string got;
  EXPECT_NE(ask("pillow",
                {"python3", script, jpeg_path, source_path, "--expect-extended"},
                &got),
      0)
      << got;
  EXPECT_NE(got.find("FAIL the main packet names no extended XMP"),
      std::string::npos)
      << got;
  EXPECT_EQ(ask("pillow", {"python3", script, jpeg_path, source_path}, &got), 0)
      << got;
}

// ---------------------------------------------------------------------------
// ExifTool: a reader that merges extended XMP, and a writer of it
// ---------------------------------------------------------------------------

namespace {

/** The segments of @p jpeg before its first SOS, each whole (marker,
 * length, payload), and the rest of the file from that SOS on. */
void cut(const Bytes & jpeg, std::vector<Bytes> * segs, Bytes * rest) {
  size_t i = 2;
  while (i + 4 <= jpeg.size() && jpeg[i] == 0xFF && jpeg[i + 1] != 0xDA) {
    const size_t len = ((size_t)jpeg[i + 2] << 8) | jpeg[i + 3];
    segs->emplace_back(jpeg.begin() + (long)i, jpeg.begin() + (long)(i + 2 + len));
    i += 2 + len;
  }
  rest->assign(jpeg.begin() + (long)i, jpeg.end());
}

Bytes join(const std::vector<Bytes> & segs, const Bytes & rest) {
  Bytes out = {0xFF, 0xD8};
  for (const Bytes & s : segs) {
    out.insert(out.end(), s.begin(), s.end());
  }
  out.insert(out.end(), rest.begin(), rest.end());
  return out;
}

bool is_extension(const Bytes & seg) {
  static const std::string sig =
      std::string("http://ns.adobe.com/xmp/extension/") + '\0';
  return seg.size() >= 4 + sig.size() && seg[1] == 0xE1 &&
      std::equal(sig.begin(), sig.end(), seg.begin() + 4);
}

/** Replace @p from by @p to (the same length) in the segments that @p which
 * selects. */
std::vector<Bytes> respell(std::vector<Bytes> segs, const std::string & from,
    const std::string & to, bool (*which)(const Bytes &)) {
  for (Bytes & seg : segs) {
    if (!which(seg)) {
      continue;
    }
    std::string t = str(seg);
    for (size_t at = t.find(from); at != std::string::npos;
         at = t.find(from, at + to.size())) {
      t.replace(at, from.size(), to);
    }
    seg = bytes_of(t);
  }
  return segs;
}

std::string lower(std::string s) {
  for (char & c : s) {
    if (c >= 'A' && c <= 'F') {
      c = (char)(c - 'A' + 'a');
    }
  }
  return s;
}

/** ExifTool's verdict on each of @p files, by base name ("merged", or "not
 * merged: ..."), from tests/data/jpeg/exiftool_extended_xmp.py. */
std::map<std::string, std::string> exiftool_verdicts(
    const std::string & source, const std::vector<std::string> & files,
    std::string * raw) {
  std::vector<std::string> argv = {"python3",
      std::string(GIMG_TEST_DATA_JPEG) + "/exiftool_extended_xmp.py", source};
  argv.insert(argv.end(), files.begin(), files.end());
  std::map<std::string, std::string> out;
  const int rc = ask("exiftool", argv, raw);
  EXPECT_EQ(rc, 0) << *raw;
  std::istringstream lines(*raw);
  std::string line;
  while (std::getline(lines, line)) {
    const size_t colon = line.find(": ");
    if (colon == std::string::npos ||
        line.compare(colon, 11, ": warning: ") == 0) {
      continue;
    }
    out[line.substr(0, colon)] = line.substr(colon + 2);
  }
  return out;
}

} // namespace

// What this writer split, ExifTool merges: every property of the source is a
// tag ExifTool reads with the source's value, it warns of nothing, and
// -validate says OK. The control is the same file without its last
// extension segment, which ExifTool must not call merged.
TEST(JpegExtendedXmp, ExifToolMergesWhatThisWriterSplit) {
  if (!oracle_gate::reachable("exiftool")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  for (size_t total : {size_t(200000), size_t(1000000)}) {
    SCOPED_TRACE(total);
    const Written w =
        write_split("extended_xmp_exif_" + std::to_string(total), total);
    std::vector<Bytes> segs;
    Bytes rest;
    cut(w.jpeg, &segs, &rest);
    size_t last = segs.size();
    for (size_t k = 0; k < segs.size(); k++) {
      if (is_extension(segs[k])) {
        last = k;
      }
    }
    ASSERT_LT(last, segs.size());
    segs.erase(segs.begin() + (long)last);
    const std::string control = out_dir() + "/extended_xmp_exif_" +
        std::to_string(total) + "_control.jpg";
    write_file(control, str(join(segs, rest)));
    std::string raw;
    std::map<std::string, std::string> v =
        exiftool_verdicts(w.source_path, {w.jpeg_path, control}, &raw);
    const std::string name = "extended_xmp_exif_" + std::to_string(total);
    EXPECT_EQ(v[name + ".jpg"], "merged") << raw;
    EXPECT_EQ(v[name + "_control.jpg"].compare(0, 12, "not merged: "), 0)
        << raw;
    EXPECT_NE(raw.find(name + "_control.jpg: warning: Incomplete extended XMP"),
        std::string::npos)
        << raw;
  }
}

// Damaged and rearranged sets of segments, read by ExifTool and by this
// reader: the two take the same ones and refuse the same ones, but for one
// case. A portion whose bytes were changed after the digest was taken is
// merged by ExifTool, which does not check the MD5 the GUID is; Part 3 says
// the GUID is that digest "to allow detection of mismatched or modified
// ExtendedXMP", and this reader refuses it. That case is asserted as the
// disagreement it is, so that it is seen if either side changes.
TEST(JpegExtendedXmp, ExifToolAndThisReaderTakeTheSameSegments) {
  if (!oracle_gate::reachable("exiftool")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  const Written w = write_split("extended_xmp_exif_var", 200000);
  std::vector<Bytes> segs;
  Bytes rest;
  cut(w.jpeg, &segs, &rest);
  std::vector<Bytes> ext, other;
  for (const Bytes & seg : segs) {
    (is_extension(seg) ? ext : other).push_back(seg);
  }
  ASSERT_GE(ext.size(), 3u);
  char guid_c[33];
  bool found = false;
  ASSERT_EQ(gimg_xmp_extended_guid(
                (const unsigned char *)w.main_packet.data(),
                w.main_packet.size(), guid_c, &found),
      GIMG_OK);
  ASSERT_TRUE(found);
  const std::string guid = guid_c;
  auto any = [](const Bytes &) { return true; };
  auto main_only = [](const Bytes & seg) {
    return seg.size() > 4 && seg[1] == 0xE1 && !is_extension(seg);
  };
  struct Variant {
    std::string name;
    std::vector<Bytes> segs;
    bool reader_takes;
    std::string exiftool; ///< "merged", or the start of its "not merged" line
  };
  std::vector<Variant> vs;
  vs.push_back({"as_written", segs, true, "merged"});
  {
    std::vector<Bytes> r(ext.rbegin(), ext.rend());
    r.insert(r.end(), other.begin(), other.end());
    vs.push_back({"reordered", r, true, "merged"});
  }
  {
    std::vector<Bytes> r = segs;
    r.insert(r.begin() + 1, ext[1]);
    vs.push_back({"repeated", r, true, "merged"});
  }
  vs.push_back(
      {"lower_case", respell(segs, guid, lower(guid), +any), true, "merged"});
  vs.push_back({"lower_case_main", respell(segs, guid, lower(guid), +main_only),
      false, "not merged: "});
  vs.push_back({"lower_case_segments",
      respell(segs, guid, lower(guid), is_extension), false, "not merged: "});
  vs.push_back({"other_guid",
      respell(segs, guid, std::string(32, '0'), +main_only), false,
      "not merged: "});
  {
    std::vector<Bytes> r = segs;
    for (size_t k = r.size(); k-- > 0;) {
      if (is_extension(r[k])) {
        r.erase(r.begin() + (long)k);
        break;
      }
    }
    vs.push_back({"missing_one", r, false, "not merged: "});
  }
  {
    std::vector<Bytes> r = segs;
    for (Bytes & seg : r) {
      if (seg == ext[2]) {
        seg[4 + 35 + 32 + 3] ^= 1u; // the full length's low byte
      }
    }
    vs.push_back({"length_differs", r, false, "not merged: "});
  }
  {
    std::vector<Bytes> r = segs;
    for (Bytes & seg : r) {
      if (seg == ext[1]) {
        seg[4 + 75 + 200] ^= 1u; // a byte of the portion, not its header
      }
    }
    vs.push_back({"altered", r, false, "not merged: 1 properties differ"});
  }
  std::vector<std::string> files;
  for (const Variant & v : vs) {
    files.push_back(out_dir() + "/extended_xmp_exif_var_" + v.name + ".jpg");
    write_file(files.back(), str(join(v.segs, rest)));
  }
  std::string raw;
  std::map<std::string, std::string> verdict =
      exiftool_verdicts(w.source_path, files, &raw);
  for (const Variant & v : vs) {
    SCOPED_TRACE(v.name);
    const std::string got =
        verdict["extended_xmp_exif_var_" + v.name + ".jpg"];
    EXPECT_EQ(got.compare(0, v.exiftool.size(), v.exiftool), 0)
        << "ExifTool: " << got;
    Loaded l;
    load(join(v.segs, rest), &l);
    ASSERT_EQ(l.load, GIMG_OK);
    EXPECT_EQ(l.has_extended, v.reader_takes);
    EXPECT_EQ(l.said.empty(), v.reader_takes);
    if (v.reader_takes) {
      ASSERT_GT(l.main.size(), 29u);
      EXPECT_EQ(lower(md5(str(l.extended))), lower(guid));
    }
  }
}

// What ExifTool writes, this reader puts back together. ExifTool is given a
// picture from this library's writer with no XMP and properties too large
// for one APP1 between them; it splits the packet itself. The file it wrote
// is also a second writer's reading of Part 3's layout: the GUID in upper
// case, the portions behind the main packet in order and no larger than
// 65,458 bytes, the extended part a tree of its own with no packet wrapper.
TEST(JpegExtendedXmp, ThisReaderMergesWhatExifToolWrote) {
  if (!oracle_gate::reachable("exiftool")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  const std::string base = out_dir() + "/extended_xmp_exif_base.jpg";
  const std::string args = out_dir() + "/extended_xmp_exif_args.txt";
  const std::string written = out_dir() + "/extended_xmp_exif_written.jpg";
  write_file(base, str(base_jpeg()));
  const std::string description(100000, 'd');
  const std::string rights(30000, 'r');
  const std::string history(20000, 'h');
  write_file(args,
      "-XMP-dc:Description=" + description + "\n-XMP-dc:Rights=" + rights +
          "\n-XMP-photoshop:History=" + history +
          "\n-XMP-xmp:Label=a label\n");
  std::error_code ec;
  std::filesystem::remove(written, ec);
  std::string said;
  ASSERT_EQ(ask("exiftool", {"exiftool", "-q", "-o", written, "-@", args, base},
                &said),
      0)
      << said;
  const Bytes file = bytes_of(read_file(written));
  ASSERT_FALSE(file.empty());

  // The layout, as ExifTool wrote it.
  std::vector<Bytes> segs;
  Bytes rest;
  cut(file, &segs, &rest);
  size_t main_at = segs.size();
  std::string main_p;
  for (size_t k = 0; k < segs.size(); k++) {
    const Bytes p(segs[k].begin() + 4, segs[k].end());
    if (segs[k][1] == 0xE1 && !is_extension(segs[k]) &&
        str(p).compare(0, 29, std::string("http://ns.adobe.com/xap/1.0/") +
                                  '\0') == 0) {
      main_at = k;
      main_p = str(p).substr(29);
    }
  }
  ASSERT_LT(main_at, segs.size());
  EXPECT_LE(main_p.size(), kPart3MainMax);
  char guid_c[33];
  bool found = false;
  ASSERT_EQ(gimg_xmp_extended_guid((const unsigned char *)main_p.data(),
                main_p.size(), guid_c, &found),
      GIMG_OK);
  ASSERT_TRUE(found) << "ExifTool split the packet";
  const std::string guid = guid_c;
  std::string joined;
  uint32_t full = 0;
  size_t n_ext = 0;
  for (size_t k = main_at + 1; k < segs.size() && is_extension(segs[k]); k++) {
    const Bytes & seg = segs[k];
    const std::string g(seg.begin() + 4 + 35, seg.begin() + 4 + 35 + 32);
    EXPECT_EQ(g, guid);
    auto be32 = [&](size_t at) {
      return ((uint32_t)seg[at] << 24) | ((uint32_t)seg[at + 1] << 16) |
          ((uint32_t)seg[at + 2] << 8) | (uint32_t)seg[at + 3];
    };
    full = be32(4 + 67);
    EXPECT_EQ(be32(4 + 71), (uint32_t)joined.size()) << "in order";
    const size_t portion = seg.size() - 4 - 75;
    EXPECT_LE(portion, 65458u);
    joined.append(seg.begin() + 4 + 75, seg.end());
    n_ext++;
  }
  ASSERT_GE(n_ext, 2u) << "the extension segments follow the main packet";
  for (const Bytes & seg : segs) {
    n_ext -= is_extension(seg) ? 1u : 0u;
  }
  EXPECT_EQ(n_ext, 0u) << "every extension segment follows the main packet";
  EXPECT_EQ(joined.size(), (size_t)full);
  EXPECT_EQ(md5(joined), guid);
  EXPECT_EQ(joined.find("<?xpacket"), std::string::npos);
  EXPECT_EQ(main_p.compare(0, 9, "<?xpacket"), 0);

  // And this reader puts it back together.
  Loaded l;
  load(file, &l, true);
  ASSERT_EQ(l.load, GIMG_OK);
  EXPECT_TRUE(l.said.empty());
  ASSERT_TRUE(l.has_extended);
  EXPECT_EQ(str(l.extended), joined);
  EXPECT_EQ(str(l.main).substr(29), main_p);
  EXPECT_EQ(l.unknown.size(), 0u) << "no extension segment left unknown";
  const std::string all = str(l.main) + str(l.extended);
  for (const std::string & value :
      {description, rights, history, std::string("a label")}) {
    EXPECT_EQ(count_of(all, value), 1u) << value.substr(0, 20);
  }
  // ExifTool's partitioning, which jpeg.md describes: the two Dublin Core
  // properties out, photoshop:History kept (Part 3's 1.1.3.2 would move
  // History first, and mandates nothing).
  EXPECT_EQ(count_of(str(l.extended), description), 1u);
  EXPECT_EQ(count_of(str(l.extended), rights), 1u);
  EXPECT_EQ(count_of(main_p, history), 1u);
}

// ---------------------------------------------------------------------------
// One packet: gimg_meta_raw_xmp(), and every writer that carries XMP
// ---------------------------------------------------------------------------

namespace {

/** gimg_meta_raw_xmp() of @p raw, or the empty string with *@p r set. */
std::string joined(const GIMG_Meta_Raw * raw, GIMG_Result * r) {
  size_t n = 0;
  *r = gimg_meta_raw_xmp(raw, nullptr, &n);
  if (*r != GIMG_OK) {
    return std::string();
  }
  std::string out(n, '\0');
  *r = gimg_meta_raw_xmp(raw, &out[0], &n);
  return *r == GIMG_OK ? out : std::string();
}

/** Save @p doc as @p format under PRESERVE_ALL, with what the report said. */
Bytes save_as(const GIMG_Doc * doc, const char * format,
    std::vector<std::string> * said = nullptr) {
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  GIMG_Diagnostics d = GIMG_DIAGNOSTICS_INIT;
  GIMG_Save_Report rep = GIMG_SAVE_REPORT_INIT;
  rep.diagnostics = &d;
  EXPECT_EQ(gimg_doc_save(doc, s, format, nullptr, &rep), GIMG_OK) << format;
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(s, &data, &size));
  Bytes out(static_cast<const uint8_t *>(data),
      static_cast<const uint8_t *>(data) + size);
  for (size_t i = 0; said && i < d.count; i++) {
    said->push_back(
        d.items[i].recommended_action ? d.items[i].recommended_action : "");
  }
  gimg_diagnostics_destroy(&d);
  gimg_stream_destroy(s);
  return out;
}

/** The document @p file loads to (any format), or NULL. */
GIMG_Doc * reload(const Bytes & file) {
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(file.data(), file.size(), &s), GIMG_OK);
  GIMG_Doc * doc = nullptr;
  EXPECT_EQ(gimg_doc_load(s, nullptr, nullptr, &doc), GIMG_OK);
  gimg_stream_destroy(s);
  return doc;
}

/** A raw container with a JPEG main packet and, when given, an extended part. */
GIMG_Meta_Raw * jpeg_raw(const std::string & main_packet, const std::string * ext) {
  GIMG_Meta_Raw * raw = nullptr;
  EXPECT_EQ(gimg_meta_raw_create(&raw), GIMG_OK);
  const Bytes m = main_segment(main_packet);
  EXPECT_EQ(gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP, m.data(),
                m.size()),
      GIMG_OK);
  if (ext) {
    EXPECT_EQ(gimg_meta_raw_attach(raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP_EXTENDED,
                  ext->data(), ext->size()),
        GIMG_OK);
  }
  return raw;
}

/** A main packet naming @p ext by its digest, with @p body inside rdf:RDF and
 * @p rdf_attrs on it. */
std::string main_naming(const std::string & ext, const std::string & body,
    const std::string & rdf_attrs = "") {
  char guid[33];
  gimg_md5_hex(ext.data(), ext.size(), guid);
  return kWrapBegin + "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"" +
      kRdf + "\"" + rdf_attrs +
      "><rdf:Description rdf:about=\"\" "
      "xmlns:xmpNote=\"http://ns.adobe.com/xmp/note/\" "
      "xmpNote:HasExtendedXMP=\"" +
      guid + "\"/>" + body + "</rdf:RDF></x:xmpmeta>" + kWrapEnd;
}

} // namespace

// The one packet a split JPEG's two parts make (Part 3, 1.1.3.1): every
// property of the packet the file was written from, each once and byte for
// byte, under one x:xmpmeta and one rdf:RDF, no HasExtendedXMP, a fresh
// wrapper, and a tree this library's reader takes (which fails if a
// Description of the extended part lost a declaration it relied on: the
// source declares dc, rdf and x only on the outer elements).
TEST(JpegExtendedXmp, TheJoinedPacketHoldsEveryPropertyOnceInOneTree) {
  for (size_t total : {size_t(200000), size_t(1000000)}) {
    SCOPED_TRACE(total);
    std::vector<std::string> props;
    const std::string src = big_packet(total, &props);
    GIMG_Doc * doc = doc_with_xmp(main_segment(src));
    Bytes jpeg;
    ASSERT_EQ(save(doc, &jpeg), GIMG_OK);
    gimg_doc_destroy(doc);
    Loaded l;
    load(jpeg, &l, true);
    ASSERT_EQ(l.load, GIMG_OK);
    ASSERT_TRUE(l.has_extended) << "the packet was not split";
    GIMG_Result r = GIMG_OK;
    const std::string m = joined(gimg_doc_meta_raw(l.doc), &r);
    ASSERT_EQ(r, GIMG_OK);
    for (const std::string & p : props) {
      ASSERT_EQ(count_of(m, p), 1u) << p.substr(0, 60);
    }
    EXPECT_EQ(count_of(m, "HasExtendedXMP"), 0u);
    EXPECT_EQ(count_of(m, "<x:xmpmeta"), 1u);
    EXPECT_EQ(count_of(m, "<rdf:RDF"), 1u);
    EXPECT_EQ(m.compare(0, kWrapBegin.size(), kWrapBegin), 0);
    EXPECT_EQ(m.compare(m.size() - kWrapEnd.size(), kWrapEnd.size(), kWrapEnd), 0);
    char guid[33];
    bool named = true;
    EXPECT_EQ(gimg_xmp_extended_guid((const unsigned char *)m.data(), m.size(),
                  guid, &named),
        GIMG_OK)
        << "the joined packet is not a tree this library reads";
    EXPECT_FALSE(named);
    // The size query, a buffer one byte short, and the copy.
    size_t n = 0;
    ASSERT_EQ(gimg_meta_raw_xmp(gimg_doc_meta_raw(l.doc), nullptr, &n), GIMG_OK);
    EXPECT_EQ(n, m.size());
    std::string small(n - 1u, '\0');
    size_t cap = n - 1u;
    EXPECT_EQ(gimg_meta_raw_xmp(gimg_doc_meta_raw(l.doc), &small[0], &cap),
        GIMG_ERR_LIMIT);
    EXPECT_EQ(cap, n);
  }
}

// What the reader refuses and what it leaves out. An extended part the main
// packet does not name by its digest is not part of the packet (Part 3: a
// reader incorporates only portions whose GUID matches), and the main packet
// alone comes back, without the APP1 signature; a property in both parts is
// two trees, refused; a document with no XMP has none; a NULL argument is the
// caller's.
TEST(JpegExtendedXmp, TheJoinedPacketIsRefusedOrLeftOutAsPartThreeSays) {
  const std::string ext = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
                          "xmlns:rdf=\"" + kRdf +
      "\"><rdf:Description rdf:about=\"\" xmlns:t=\"http://example.com/t/\" "
      "t:a=\"1\"/></rdf:RDF></x:xmpmeta>";
  GIMG_Result r = GIMG_OK;
  {
    // Named by another digest.
    std::string other = ext;
    other[other.size() - 20] = ' ';
    const std::string m = main_naming(other, "");
    GIMG_Meta_Raw * raw = jpeg_raw(m, &ext);
    EXPECT_EQ(joined(raw, &r), m);
    EXPECT_EQ(r, GIMG_OK);
    gimg_meta_raw_destroy(raw);
  }
  {
    // t:a in both.
    const std::string m = main_naming(ext,
        "<rdf:Description rdf:about=\"\" xmlns:t=\"http://example.com/t/\" "
        "t:a=\"2\"/>");
    GIMG_Meta_Raw * raw = jpeg_raw(m, &ext);
    EXPECT_EQ(joined(raw, &r), "");
    EXPECT_EQ(r, GIMG_ERR_CORRUPT);
    gimg_meta_raw_destroy(raw);
  }
  {
    // The same property name in another namespace is another property.
    const std::string m = main_naming(ext,
        "<rdf:Description rdf:about=\"\" xmlns:t=\"http://example.com/other/\" "
        "t:a=\"2\"/>");
    GIMG_Meta_Raw * raw = jpeg_raw(m, &ext);
    const std::string j = joined(raw, &r);
    EXPECT_EQ(r, GIMG_OK);
    EXPECT_EQ(count_of(j, "t:a="), 2u);
    gimg_meta_raw_destroy(raw);
  }
  {
    // An extended part that is not a tree.
    const std::string bad = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF";
    GIMG_Meta_Raw * raw = jpeg_raw(main_naming(bad, ""), &bad);
    EXPECT_EQ(joined(raw, &r), "");
    EXPECT_EQ(r, GIMG_ERR_CORRUPT);
    gimg_meta_raw_destroy(raw);
  }
  GIMG_Meta_Raw * empty = nullptr;
  ASSERT_EQ(gimg_meta_raw_create(&empty), GIMG_OK);
  size_t n = 0;
  EXPECT_EQ(gimg_meta_raw_xmp(empty, nullptr, &n), GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(gimg_meta_raw_xmp(nullptr, nullptr, &n), GIMG_ERR_INVALID);
  EXPECT_EQ(gimg_meta_raw_xmp(empty, nullptr, nullptr), GIMG_ERR_INVALID);
  gimg_meta_raw_destroy(empty);
}

// A Description of the extended part means what it meant: it is given the
// declarations its own rdf:RDF and x:xmpmeta made (here a prefix and xml:lang
// on its rdf:RDF only), and where the main packet's rdf:RDF declares a default
// namespace its own did not, an empty one, so that an unprefixed name inside
// a property stays in no namespace.
TEST(JpegExtendedXmp, AnExtendedDescriptionKeepsTheDeclarationsItsPacketGaveIt) {
  const std::string ext = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" "
                          "xmlns:q=\"http://example.com/q/\"><rdf:RDF xmlns:rdf=\"" +
      kRdf +
      "\" xmlns:v=\"http://example.com/v/\" xml:lang=\"fr\">"
      "<rdf:Description rdf:about=\"\"><v:p><inner>text</inner></v:p>"
      "<q:r>x</q:r></rdf:Description></rdf:RDF></x:xmpmeta>";
  const std::string m = main_naming(ext,
      "<rdf:Description rdf:about=\"\" xmlns:w=\"http://example.com/w/\" "
      "w:a=\"1\"/>",
      " xmlns=\"http://example.com/default/\"");
  GIMG_Meta_Raw * raw = jpeg_raw(m, &ext);
  GIMG_Result r = GIMG_OK;
  const std::string j = joined(raw, &r);
  ASSERT_EQ(r, GIMG_OK);
  const size_t at = j.find("<rdf:Description rdf:about=\"\" xmlns:rdf=");
  ASSERT_NE(at, std::string::npos) << j;
  const std::string tag = j.substr(at, j.find('>', at) - at);
  EXPECT_NE(tag.find("xmlns:v=\"http://example.com/v/\""), std::string::npos) << tag;
  EXPECT_NE(tag.find("xmlns:q=\"http://example.com/q/\""), std::string::npos) << tag;
  EXPECT_NE(tag.find("xml:lang=\"fr\""), std::string::npos) << tag;
  EXPECT_NE(tag.find("xmlns=\"\""), std::string::npos) << tag;
  EXPECT_EQ(count_of(j, "HasExtendedXMP"), 0u);
  EXPECT_EQ(count_of(j, "w:a=\"1\""), 1u);
  gimg_meta_raw_destroy(raw);
}

// HasExtendedXMP goes wherever it stands: beside other properties of its
// Description, as an attribute or as an element, the others stay and it does
// not (Part 3: the reader "must ... remove the xmpNote:HasExtendedXMP
// property").
TEST(JpegExtendedXmp, TheJoinedPacketDropsHasExtendedXmpInEitherForm) {
  const std::string ext = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
                          "xmlns:rdf=\"" + kRdf +
      "\"><rdf:Description rdf:about=\"\" xmlns:t=\"http://example.com/t/\" "
      "t:e=\"1\"/></rdf:RDF></x:xmpmeta>";
  char guid[33];
  gimg_md5_hex(ext.data(), ext.size(), guid);
  const std::string head = kWrapBegin +
      "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"" + kRdf +
      "\"><rdf:Description rdf:about=\"\" "
      "xmlns:xmpNote=\"http://ns.adobe.com/xmp/note/\" "
      "xmlns:w=\"http://example.com/w/\" w:a=\"1\"";
  const std::string tail = "</rdf:RDF></x:xmpmeta>" + kWrapEnd;
  for (const std::string & m :
      {head + " xmpNote:HasExtendedXMP=\"" + guid + "\"><w:b>2</w:b></rdf:Description>" + tail,
          head + "><xmpNote:HasExtendedXMP>" + guid +
              "</xmpNote:HasExtendedXMP><w:b>2</w:b></rdf:Description>" + tail}) {
    GIMG_Meta_Raw * raw = jpeg_raw(m, &ext);
    GIMG_Result r = GIMG_OK;
    const std::string j = joined(raw, &r);
    ASSERT_EQ(r, GIMG_OK);
    EXPECT_EQ(count_of(j, "HasExtendedXMP"), 0u) << j;
    EXPECT_EQ(count_of(j, "w:a=\"1\""), 1u) << j;
    EXPECT_EQ(count_of(j, "<w:b>2</w:b>"), 1u) << j;
    EXPECT_EQ(count_of(j, "t:e=\"1\""), 1u) << j;
    gimg_meta_raw_destroy(raw);
  }
}

// Every writer that carries XMP writes the one packet: a split JPEG's XMP,
// saved as PNG, TIFF and WebP, comes back from each as the same packet,
// and as a JPEG again as the same main and extended parts. They used to drop
// it with a warning that each carried only XMP that had arrived in its own
// form. A packet that arrived in another format goes into a JPEG too, split
// when it is past one APP1; and a pair that cannot be joined is reported and
// left out, not written as half a packet.
TEST(JpegExtendedXmp, EveryWriterThatCarriesXmpWritesTheJoinedPacket) {
  std::vector<std::string> props;
  const std::string src = big_packet(200000, &props);
  GIMG_Doc * doc = doc_with_xmp(main_segment(src));
  Bytes jpeg;
  ASSERT_EQ(save(doc, &jpeg), GIMG_OK);
  gimg_doc_destroy(doc);
  GIMG_Doc * split = reload(jpeg);
  ASSERT_NE(split, nullptr);
  GIMG_Result r = GIMG_OK;
  const std::string m = joined(gimg_doc_meta_raw(split), &r);
  ASSERT_EQ(r, GIMG_OK);
  for (const char * format : {"png", "tiff", "webp"}) {
    SCOPED_TRACE(format);
    std::vector<std::string> said;
    const Bytes file = save_as(split, format, &said);
    for (const std::string & w : said) {
      EXPECT_EQ(w.find("XMP"), std::string::npos) << w;
    }
    GIMG_Doc * back = reload(file);
    ASSERT_NE(back, nullptr);
    EXPECT_EQ(joined(gimg_doc_meta_raw(back), &r), m);
    EXPECT_EQ(r, GIMG_OK);
    // And into a JPEG from there: split again, joined to the same set.
    const Bytes again = save_as(back, "jpeg");
    GIMG_Doc * j = reload(again);
    ASSERT_NE(j, nullptr);
    const std::string mj = joined(gimg_doc_meta_raw(j), &r);
    ASSERT_EQ(r, GIMG_OK);
    for (const std::string & p : props) {
      ASSERT_EQ(count_of(mj, p), 1u) << p.substr(0, 60);
    }
    Bytes ext;
    EXPECT_TRUE(block(j, GIMG_JPEG_RAW_APP1_XMP_EXTENDED, &ext))
        << "a packet past one APP1 was not split";
    gimg_doc_destroy(j);
    gimg_doc_destroy(back);
  }
  gimg_doc_destroy(split);

  // Two parts that do not make one packet: reported, and no XMP written.
  const std::string ext = "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF "
                          "xmlns:rdf=\"" + kRdf +
      "\"><rdf:Description rdf:about=\"\" xmlns:t=\"http://example.com/t/\" "
      "t:a=\"1\"/></rdf:RDF></x:xmpmeta>";
  const std::string twice = main_naming(ext,
      "<rdf:Description rdf:about=\"\" xmlns:t=\"http://example.com/t/\" "
      "t:a=\"2\"/>");
  const Bytes main_bytes = main_segment(twice), ext_bytes = bytes_of(ext);
  GIMG_Doc * bad = doc_with_xmp(main_bytes, &ext_bytes);
  for (const char * format : {"png", "tiff", "webp"}) {
    SCOPED_TRACE(format);
    std::vector<std::string> said;
    const Bytes file = save_as(bad, format, &said);
    EXPECT_NE(std::find(said.begin(), said.end(), GIMG_XMP_UNJOINABLE), said.end());
    GIMG_Doc * back = reload(file);
    ASSERT_NE(back, nullptr);
    size_t n = 0;
    EXPECT_EQ(gimg_meta_raw_xmp(gimg_doc_meta_raw(back), nullptr, &n),
        gimg_doc_meta_raw(back) ? GIMG_ERR_UNSUPPORTED : GIMG_ERR_INVALID);
    gimg_doc_destroy(back);
  }
  gimg_doc_destroy(bad);
}

// ExifTool, a reader that is not this library, reads the packet each writer
// wrote from a split JPEG as the packet the JPEG was written from: every
// property a tag with the source's value. The control is the same document
// with its extended part taken away, whose PNG ExifTool must not call whole.
TEST(JpegExtendedXmp, ExifToolReadsTheJoinedPacketInEveryFormat) {
  if (!oracle_gate::reachable("exiftool")) {
    GTEST_SKIP() << "the sentinel above has already failed the run";
  }
  const Written w = write_split("joined_xmp", 200000);
  GIMG_Doc * split = reload(w.jpeg);
  ASSERT_NE(split, nullptr);
  std::vector<std::string> files;
  for (const char * format : {"png", "tiff", "webp"}) {
    const std::string path = out_dir() + "/joined_xmp." + format;
    write_file(path, str(save_as(split, format)));
    files.push_back(path);
  }
  GIMG_Meta_Raw * raw = gimg_doc_meta_raw(split);
  ASSERT_EQ(gimg_meta_raw_remove(raw, "jpeg", GIMG_JPEG_RAW_APP1_XMP_EXTENDED),
      GIMG_OK);
  const std::string control = out_dir() + "/joined_xmp_control.png";
  write_file(control, str(save_as(split, "png")));
  files.push_back(control);
  gimg_doc_destroy(split);
  std::string raw_out;
  std::map<std::string, std::string> v =
      exiftool_verdicts(w.source_path, files, &raw_out);
  for (const char * name : {"joined_xmp.png", "joined_xmp.tiff", "joined_xmp.webp"}) {
    EXPECT_EQ(v[name], "merged") << name << "\n" << raw_out;
  }
  EXPECT_EQ(v["joined_xmp_control.png"].compare(0, 12, "not merged: "), 0) << raw_out;
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
