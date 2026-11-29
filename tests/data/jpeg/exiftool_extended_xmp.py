#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""
Ask ExifTool whether it merges a JPEG's extended XMP (Adobe XMP Specification
Part 3) into one tree, and whether what it merged is the packet the file was
written from.

Usage: exiftool_extended_xmp.py <source-packet> <file.jpg>...

ExifTool is the reader: it walks the segments, matches each extension
segment's GUID to the main packet's xmpNote:HasExtendedXMP, puts the portions
together and reads the result into the same tag table as the main packet.
This script only says what it read. For each file it prints one line:

    <file>: merged
    <file>: not merged: <why>

"merged" means ExifTool's -validate says OK, it gives no warning, and every
property of the source packet's rdf:Description elements is a tag with the
source's value (and no other tag of those namespaces is there). Then, for
each warning ExifTool gave, a line "<file>: warning: <text>".

The source's properties are named the way ExifTool names XMP it has no table
for: the group is "XMP-" and the prefix, the tag the local name with its
first letter upper-cased, and a field of an rdf:parseType="Resource" property
the property's tag followed by the field's. A property of another shape
(rdf:Alt, rdf:Seq, nested deeper) is not something this mapping can name, and
the script stops with status 2 rather than compare it wrongly.

Exits 0 when ExifTool answered for every file, whatever it answered; 2 on a
usage error or a source it cannot map; 3 when ExifTool fails.
"""
from __future__ import annotations

import json
import os
import subprocess
import sys
import xml.parsers.expat

RDF = "http://www.w3.org/1999/02/22-rdf-syntax-ns#"
XMLNS = "http://www.w3.org/XML/1998/namespace"


def tag_of(qname: str) -> tuple:
    prefix, _, local = qname.rpartition(":")
    if not prefix or not local:
        raise ValueError("a property in no namespace: %r" % qname)
    return "XMP-" + prefix, local[0].upper() + local[1:]


def expected(source: bytes) -> dict:
    """The tags ExifTool should report for the source packet: {key: value}."""
    out = {}
    stack = []  # (qname, attrs, text pieces, children)

    def start(name, attrs):
        stack.append([name, attrs, [], []])

    def chars(data):
        if stack:
            stack[-1][2].append(data)

    def end(name):
        node = stack.pop()
        if stack:
            stack[-1][3].append(node)
        else:
            stack.append(node)  # the root, kept

    p = xml.parsers.expat.ParserCreate()
    p.StartElementHandler = start
    p.EndElementHandler = end
    p.CharacterDataHandler = chars
    # The wrapper's processing instructions are not elements; expat skips
    # them without a handler.
    p.Parse(source, True)
    root = stack[0]
    rdf = root if root[0] == "rdf:RDF" else next(
        (c for c in root[3] if c[0] == "rdf:RDF"), None)
    if rdf is None:
        raise ValueError("no rdf:RDF")

    def put(key, value):
        if key in out:
            raise ValueError("two properties ExifTool would give one tag: %r" %
                             (key,))
        out[key] = value

    for desc in rdf[3]:
        if desc[0] != "rdf:Description":
            raise ValueError("a top-level element that is not rdf:Description")
        for name, value in desc[1].items():
            if name.startswith("xmlns") or name.startswith("rdf:") or \
                    name.startswith("xml:"):
                continue
            if name == "xmpNote:HasExtendedXMP":
                continue
            g, t = tag_of(name)
            put(g + ":" + t, value)
        for child in desc[3]:
            if child[0] == "xmpNote:HasExtendedXMP":
                continue
            g, t = tag_of(child[0])
            if child[1].get("rdf:parseType") == "Resource":
                for field in child[3]:
                    if field[3]:
                        raise ValueError("a field nested deeper: %r" %
                                         field[0])
                    _, ft = tag_of(field[0])
                    put(g + ":" + t + ft, "".join(field[2]))
                continue
            if child[3] or child[1]:
                raise ValueError("a property of a shape this cannot name: %r"
                                 % child[0])
            put(g + ":" + t, "".join(child[2]))
    return out


def main(argv: list) -> int:
    if len(argv) < 3:
        print(__doc__.strip().splitlines()[3], file=sys.stderr)
        return 2
    with open(argv[1], "rb") as f:
        source = f.read()
    try:
        want = expected(source)
    except (ValueError, xml.parsers.expat.ExpatError) as e:
        print("the source packet cannot be mapped to ExifTool's tags: %s" % e,
              file=sys.stderr)
        return 2
    groups = {k.split(":", 1)[0] for k in want}
    files = argv[2:]
    run = subprocess.run(
        ["exiftool", "-j", "-G1", "-validate", "-warning", "-XMP:all"] + files,
        capture_output=True, stdin=subprocess.DEVNULL)
    try:
        answers = json.loads(run.stdout.decode("utf-8"))
    except ValueError:
        print("exiftool answered no JSON (exit %d): %s" %
              (run.returncode, run.stderr.decode("utf-8", "replace")),
              file=sys.stderr)
        return 3
    by_file = {a.get("SourceFile"): a for a in answers}
    for path in files:
        a = by_file.get(path)
        name = os.path.basename(path)
        if a is None:
            print("%s: not merged: ExifTool did not answer for it" % name)
            continue
        warnings = [v for k, v in a.items() if k.endswith(":Warning")]
        why = []
        if str(a.get("ExifTool:Validate")) != "OK":
            why.append("-validate says %r" % a.get("ExifTool:Validate"))
        if warnings:
            why.append("%d warning(s)" % len(warnings))
        missing = [k for k in want if k not in a]
        differ = [k for k in want if k in a and str(a[k]) != want[k]]
        extra = [k for k in a if k.split(":", 1)[0] in groups and
                 k not in want]
        if missing:
            why.append("%d of %d properties missing (first %s)" %
                       (len(missing), len(want), missing[0]))
        if differ:
            why.append("%d properties differ (first %s)" %
                       (len(differ), differ[0]))
        if extra:
            why.append("%d tags the source does not hold (first %s)" %
                       (len(extra), extra[0]))
        print("%s: %s" % (name, "not merged: " + "; ".join(why) if why
                          else "merged"))
        for w in warnings:
            print("%s: warning: %s" % (name, w))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
