#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""
Read a JPEG's XMP with references other than this library: Pillow for the
main packet (info["xmp"]), a marker walk of its own for the extended XMP
segments (Adobe XMP Specification Part 3), hashlib for the MD5 digest, and
expat (xml.etree.ElementTree) for the XML. Then compare what the file holds
with the packet it was written from.

Usage: check_extended_xmp.py <file.jpg> <source-packet> [--expect-extended]

Prints one line per finding and exits 0 only when:
  - Pillow decodes the image and reads a main packet that expat parses;
  - with --expect-extended, the main packet names a GUID through
    {http://ns.adobe.com/xmp/note/}HasExtendedXMP, every extended segment of
    that GUID states the same full length, the portions cover it exactly once
    in order, its MD5 is the GUID, and expat parses it;
  - the properties of the source packet's rdf:Description elements (each as
    its expanded name and its serialization) are exactly those of the main
    packet and the extended XMP together, the main packet's
    HasExtendedXMP excepted.
"""
from __future__ import annotations

import hashlib
import struct
import sys
import xml.etree.ElementTree as ET

from PIL import Image

RDF = "{http://www.w3.org/1999/02/22-rdf-syntax-ns#}"
NOTE = "{http://ns.adobe.com/xmp/note/}HasExtendedXMP"
EXT_SIG = b"http://ns.adobe.com/xmp/extension/\x00"


def properties(tree: ET.Element) -> list:
    """Every property of every top-level rdf:Description, as text."""
    rdf = tree if tree.tag == RDF + "RDF" else tree.find(RDF + "RDF")
    if rdf is None:
        raise ValueError("no rdf:RDF")
    out = []
    for desc in rdf:
        if desc.tag != RDF + "Description":
            raise ValueError("a top-level element that is not rdf:Description")
        for name, value in desc.attrib.items():
            if name.startswith(RDF) or name.startswith("{http://www.w3.org/XML/1998/namespace}"):
                continue
            out.append(("attr", name, value))
        for child in desc:
            # Its own text, not the white space after it.
            tail, child.tail = child.tail, None
            out.append(("elem", child.tag, ET.tostring(child, encoding="unicode")))
            child.tail = tail
    return out


def guid_of(tree: ET.Element):
    rdf = tree if tree.tag == RDF + "RDF" else tree.find(RDF + "RDF")
    for desc in rdf:
        if NOTE in desc.attrib:
            return desc.attrib[NOTE]
        child = desc.find(NOTE)
        if child is not None and child.text:
            return child.text.strip()
    return None


def main() -> int:
    path, source = sys.argv[1], sys.argv[2]
    expect_ext = "--expect-extended" in sys.argv[3:]
    bad = 0
    with Image.open(path) as im:
        im.load()
        main_packet = im.info.get("xmp")
    if not main_packet:
        print("FAIL Pillow reads no XMP")
        return 1
    print(f"main packet {len(main_packet)} bytes (Pillow)")
    # Part 3, 1.1.3.1 and Table 6: at most 65,502 bytes, two fewer than one
    # APP1 has room for.
    if len(main_packet) > 65502:
        print("FAIL the main packet is larger than Part 3's 65,502 bytes")
        bad = 1
    main_tree = ET.fromstring(main_packet)
    print("main packet parsed (expat)")

    data = open(path, "rb").read()
    portions = []
    i = 2
    while i + 4 <= len(data) and data[i] == 0xFF and data[i + 1] not in (0xDA, 0xD9):
        marker = data[i + 1]
        length = struct.unpack(">H", data[i + 2:i + 4])[0]
        payload = data[i + 4:i + 2 + length]
        if marker == 0xE1 and payload.startswith(EXT_SIG):
            portions.append(payload[len(EXT_SIG):])
        i += 2 + length
    guid = guid_of(main_tree)
    props = [p for p in properties(main_tree) if p[1] != NOTE]
    if expect_ext:
        if not guid:
            print("FAIL the main packet names no extended XMP")
            return 1
        mine = [p for p in portions if p[:32] == guid.encode("ascii")]
        print(f"guid {guid}; {len(portions)} extended segments, {len(mine)} of it")
        if not mine or len(mine) != len(portions):
            print("FAIL extended segments missing, or of another GUID")
            return 1
        full = {struct.unpack(">I", p[32:36])[0] for p in mine}
        if len(full) != 1:
            print("FAIL the segments state different lengths")
            return 1
        full = full.pop()
        ext = b""
        for p in mine:
            off = struct.unpack(">I", p[36:40])[0]
            if off != len(ext):
                print(f"FAIL a portion at {off} where {len(ext)} was expected")
                return 1
            ext += p[40:]
        if len(ext) != full:
            print(f"FAIL {len(ext)} bytes of a stated {full}")
            return 1
        digest = hashlib.md5(ext).hexdigest().upper()
        if digest != guid.upper():
            print(f"FAIL MD5 {digest} is not the GUID")
            return 1
        print(f"extended XMP {full} bytes, MD5 matches the GUID (hashlib)")
        ext_tree = ET.fromstring(ext)
        print("extended XMP parsed (expat)")
        props += properties(ext_tree)
    elif guid or portions:
        print("FAIL extended XMP where none was expected")
        bad = 1
    want = [p for p in properties(ET.fromstring(open(source, "rb").read())) if p[1] != NOTE]
    if sorted(props) != sorted(want):
        print(f"FAIL {len(props)} properties where the source has {len(want)}, or different ones")
        return 1
    print(f"properties: the {len(want)} of the source, each once")
    if not bad:
        print("OK")
    return bad


if __name__ == "__main__":
    sys.exit(main())
