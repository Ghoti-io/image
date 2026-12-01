#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Image.
#
# Ghoti.io Image is free software: you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 3 as
# published by the Free Software Foundation.
"""Check every PNG and APNG the tests wrote with pngcheck.

    verify_png_pngcheck.py DIR [DIR...]

Every *.png and *.apng under each DIR (recursively) that is not a byte-for-byte
copy of a fixture under tests/data (a test hands those to references as
inputs; some are damaged on purpose) must pass the pinned
pngcheck (tools/oracle/containers/IMAGES) with no errors. pngcheck shares no
code with this library: it walks the chunks, checks every CRC, the chunk order
and the rules between chunks, and inflates the image data and checks the
filter byte of every row. Pillow's verify(), which verify_png_output.py runs,
does not inflate anything.

pngcheck 3.0.3 is older than two things this library writes, and the gate does
this about each:

  APNG     pngcheck knows no acTL, fcTL or fdAT; it checks their CRCs and
           passes them as private ancillary chunks, so the frames carried in
           fdAT are never inflated. Each such frame is therefore also written
           out as a PNG of its own - the file's IHDR with the frame's width
           and height, its PLTE and tRNS, the fdAT data (less each sequence
           number) as IDAT - and that PNG must pass too.
  PNG 3    pngcheck refuses cICP, mDCV and cLLI (and the draft spellings
           mDCv and cLLi, which a save preserves from a file that has them)
           as "unknown, public" chunks. When that is the only thing
           it says about a file, the file is checked again with those chunks
           cut out, and their own CRCs are checked here with zlib.crc32. That
           CRC check is the one judgement in this script that is not
           pngcheck's.

Controls, run every time from files in DIR, each of which must be refused, so
that a run that cannot fail cannot pass: an IDAT whose CRC is wrong; image data
whose first filter byte is 5 (deflated again, CRCs right); a file with a cICP
chunk and a wrong IDAT CRC; a cICP chunk with a wrong CRC; and an APNG with a
fdAT frame whose first filter byte is 5. A DIR that holds no file a control
needs (no APNG with an fdAT frame, say) fails the run rather than skipping it.

Exit: 0 when every file passes and every control is refused; 1 otherwise; 2
when pngcheck cannot be reached (oracle-exec's own refusal included). The one
lenient case is the gtest sentinels' opt-out: when this script runs outside
the image with GIMG_ORACLE_REQUIRED=0 and finds no pngcheck, it says SKIPPED
and exits 0.
"""

import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

# pngcheck is this script's oracle, so it must be the pinned one; this
# re-execs the whole script into the image (tests/data/oracle_reexec.py).
sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from oracle_reexec import inside_or_reexec  # noqa: E402

inside_or_reexec("pngcheck")

SIG = b"\x89PNG\r\n\x1a\n"

# Chunks the PNG Third Edition defines and pngcheck 3.0.3 does not know.
PNG3_CHUNKS = (b"cICP", b"mDCV", b"cLLI", b"mDCv", b"cLLi")
PNG3_REFUSAL = "illegal (unless recently approved) unknown, public chunk "

# What Debian's build prints to stderr on every run: built against zlib
# 1.2.13, running 1.3.1. Not about the file.
ZLIB_NOTICE = "zlib warning:  different version"

# What the files (not the controls) needed: counted for the summary line.
STATS = {"png3": 0, "frames": 0}


def chunks(data):
    """[(type, payload, stored crc)] after the signature, or None if torn."""
    if data[:8] != SIG:
        return None
    out = []
    pos = 8
    while pos + 12 <= len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        end = pos + 12 + length
        if end > len(data):
            return None
        ctype = data[pos + 4:pos + 8]
        out.append((ctype, data[pos + 8:pos + 8 + length],
                    struct.unpack(">I", data[end - 4:end])[0]))
        pos = end
    return out if pos == len(data) else None


def chunk(ctype, payload, crc=None):
    """One chunk, with its CRC computed unless one is given."""
    if crc is None:
        crc = zlib.crc32(ctype + payload) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)


def assemble(parts):
    return SIG + b"".join(chunk(t, p, c) for t, p, c in parts)


def pngcheck(path):
    """(passed, what pngcheck said). Passed means exit 0, nothing on stdout
    (-q prints only errors), and nothing on stderr but the zlib notice."""
    proc = subprocess.run(["pngcheck", "-q", path], stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, stdin=subprocess.DEVNULL)
    out = proc.stdout.decode("latin-1").strip()
    err = "\n".join(line for line in proc.stderr.decode("latin-1").splitlines()
                    if line.strip() and not line.startswith(ZLIB_NOTICE))
    said = "\n".join(s for s in (out, err) if s)
    if proc.returncode < 0 or proc.returncode >= 126:
        raise RuntimeError("pngcheck did not run on %s (status %d): %s"
                           % (path, proc.returncode, said))
    return proc.returncode == 0 and not out and not err, \
        "exit %d: %s" % (proc.returncode, said or "(nothing)")


def frames(parts):
    """Each frame carried in fdAT, as a standalone PNG's parts."""
    ihdr = next((p for t, p, _ in parts if t == b"IHDR"), None)
    if ihdr is None or len(ihdr) != 13:
        return []
    shared = [(t, p, None) for t, p, _ in parts if t in (b"PLTE", b"tRNS")]
    out = []
    current = None
    for t, p, _ in parts:
        if t == b"fcTL" and len(p) >= 12:
            current = {"size": p[4:12], "data": []}
            out.append(current)
        elif t == b"fdAT" and current is not None and len(p) >= 4:
            current["data"].append(p[4:])
    built = []
    for k, f in enumerate(out):
        if not f["data"]:
            continue  # the default image (IDAT) or an empty frame
        head = [(b"IHDR", f["size"] + ihdr[8:], None)] + shared
        built.append((k, head + [(b"IDAT", d, None) for d in f["data"]]
                      + [(b"IEND", b"", None)]))
    return built


def check_bytes(data, path, scratch, stats=None):
    """Every complaint about one file's bytes; [] when it passes. `stats`,
    when given, counts the PNG 3 re-checks and the APNG frames checked."""
    passed, said = pngcheck(path)
    parts = chunks(data)
    problems = []
    if not passed:
        png3 = [t for t, _, _ in parts or [] if t in PNG3_CHUNKS]
        lines = [l for l in said.split(": ", 1)[-1].splitlines() if l.strip()]
        only_png3 = (png3 and lines and all(
            PNG3_REFUSAL in l or l.startswith("ERROR: ") for l in lines))
        if not only_png3:
            return ["pngcheck refused it (%s)" % said]
        for t, p, crc in parts:
            if t in PNG3_CHUNKS and crc != zlib.crc32(t + p) & 0xFFFFFFFF:
                problems.append("%s CRC is wrong (checked here; pngcheck "
                                "does not know the chunk)" % t.decode())
        if stats is not None:
            stats["png3"] += 1
        cut = os.path.join(scratch, "png3-cut.png")
        with open(cut, "wb") as f:
            f.write(assemble([c for c in parts if c[0] not in PNG3_CHUNKS]))
        passed, said = pngcheck(cut)
        if not passed:
            problems.append("pngcheck refused it with %s cut out (%s)"
                            % ("/".join(sorted({t.decode() for t in png3})), said))
    if parts is None:
        return problems + ["its chunks could not be walked to find APNG frames"]
    for k, frame in frames(parts):
        if stats is not None:
            stats["frames"] += 1
        fp = os.path.join(scratch, "frame-%d.png" % k)
        with open(fp, "wb") as f:
            f.write(assemble(frame))
        passed, said = pngcheck(fp)
        if not passed:
            problems.append("APNG frame %d (fdAT) as a PNG of its own: "
                            "pngcheck refused it (%s)" % (k, said))
    return problems


def check_file(path, scratch):
    with open(path, "rb") as f:
        return check_bytes(f.read(), path, scratch, STATS)


def refilter(parts, data_type):
    """The parts with the first filter byte of the first run of `data_type`
    chunks (IDAT, or the first frame's fdAT) set to 5, deflated again."""
    idx = [i for i, (t, _, _) in enumerate(parts) if t == data_type]
    if data_type == b"fdAT":
        # Only the first fdAT frame: up to the next fcTL.
        first, run = idx[0], []
        for i in range(first, len(parts)):
            if parts[i][0] == b"fcTL":
                break
            if parts[i][0] == b"fdAT":
                run.append(i)
        idx = run
    skip = 4 if data_type == b"fdAT" else 0
    raw = bytearray(zlib.decompress(b"".join(parts[i][1][skip:] for i in idx)))
    raw[0] = 5
    seq = parts[idx[0]][1][:skip]
    out = [(t, p, None) for t, p, _ in parts[:idx[0]]]
    out.append((data_type, seq + zlib.compress(bytes(raw)), None))
    out += [(t, p, None) for t, p, _ in parts[idx[-1] + 1:]]
    return out


def controls(files, scratch):
    """Run the controls, built from `files` (ones that passed); return the
    ones that were not refused (or could not be built), so an empty list means
    every control failed as it must."""
    loaded = []
    for path in files:
        with open(path, "rb") as f:
            data = f.read()
        parts = chunks(data)
        if parts is not None:
            loaded.append((path, data, parts))

    def first(pred):
        return next(((p, d, c) for p, d, c in loaded if pred(c)), None)

    def types(c):
        return [t for t, _, _ in c]

    plain = first(lambda c: b"IDAT" in types(c) and b"IHDR" in types(c)
                  and c[0][1][12] == 0 and not set(types(c)) & set(PNG3_CHUNKS)
                  and b"acTL" not in types(c))
    png3 = first(lambda c: b"cICP" in types(c) and b"IDAT" in types(c))
    apng = first(lambda c: b"fdAT" in types(c) and c[0][1][12] == 0)
    built = []
    missing = []
    if plain:
        path, data, parts = plain
        bad = [(t, p, (c ^ 1) if t == b"IDAT" else c) for t, p, c in parts]
        built.append(("IDAT CRC wrong, from " + os.path.basename(path), assemble(bad)))
        built.append(("first filter byte 5, from " + os.path.basename(path),
                      assemble(refilter(parts, b"IDAT"))))
    else:
        missing.append("no non-interlaced PNG without APNG or PNG 3 chunks")
    if png3:
        path, data, parts = png3
        bad = [(t, p, (c ^ 1) if t == b"IDAT" else c) for t, p, c in parts]
        built.append(("cICP file, IDAT CRC wrong, from " + os.path.basename(path),
                      assemble(bad)))
        bad = [(t, p, (c ^ 1) if t == b"cICP" else c) for t, p, c in parts]
        built.append(("cICP CRC wrong, from " + os.path.basename(path), assemble(bad)))
    else:
        missing.append("no PNG with a cICP chunk")
    if apng:
        path, data, parts = apng
        built.append(("fdAT frame's first filter byte 5, from " + os.path.basename(path),
                      assemble(refilter(parts, b"fdAT"))))
    else:
        missing.append("no non-interlaced APNG with an fdAT frame")
    passed = ["cannot build a control: %s" % m for m in missing]
    for name, data in built:
        cpath = os.path.join(scratch, "control.png")
        with open(cpath, "wb") as f:
            f.write(data)
        found = check_bytes(data, cpath, scratch)
        if found:
            print("  control refused: %s: %s" % (name, found[0]))
        else:
            passed.append("control passed: %s" % name)
    return passed


def main(argv):
    if len(argv) < 2:
        sys.stderr.write(__doc__)
        return 2
    if shutil.which("pngcheck") is None:
        # Reached only when oracle_reexec let this run outside the image:
        # host mode, or GIMG_ORACLE_REQUIRED=0 with the image unreachable.
        # The second is the one opt-out the gtest sentinels honour too, and
        # it is said, not passed.
        if os.environ.get("GIMG_ORACLE_REQUIRED") == "0":
            print("pngcheck: SKIPPED, GIMG_ORACLE_REQUIRED=0 and pngcheck is "
                  "not reachable; nothing was checked")
            return 0
        sys.stderr.write("pngcheck is not reachable here; it is pinned in "
                         "tools/oracle/containers/IMAGES\n")
        return 2
    # A test that asks a reference about one of the committed fixtures copies
    # it into tests/out (color-on-read does); those bytes are the reader's
    # input, some damaged on purpose, and not what the writer wrote. Known by
    # their content, not their name or directory.
    data_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    fixtures = set()
    for dirpath, _, names in os.walk(data_root):
        for name in names:
            if name.lower().endswith((".png", ".apng")):
                with open(os.path.join(dirpath, name), "rb") as f:
                    fixtures.add(hashlib.sha256(f.read()).digest())
    files = []
    copies = 0
    for top in argv[1:]:
        if not os.path.isdir(top):
            sys.stderr.write("not a directory: %s\n" % top)
            return 1
        for dirpath, dirnames, names in os.walk(top):
            dirnames.sort()
            for name in sorted(names):
                if name.lower().endswith((".png", ".apng")):
                    path = os.path.join(dirpath, name)
                    with open(path, "rb") as f:
                        if hashlib.sha256(f.read()).digest() in fixtures:
                            copies += 1
                            continue
                    files.append(path)
    failed = 0
    refused = set()
    apngs = 0
    with tempfile.TemporaryDirectory(prefix="verify-pngcheck-") as scratch:
        for path in files:
            with open(path, "rb") as f:
                head = f.read()
            if b"acTL" in head:
                apngs += 1
            problems = check_file(path, scratch)
            if problems:
                failed += 1
                refused.add(path)
                for p in problems:
                    print("%s: %s" % (path, p), file=sys.stderr)
        not_refused = controls([f for f in files if f not in refused], scratch)
    for p in not_refused:
        print("CONTROL: %s" % p, file=sys.stderr)
    print("pngcheck: %d of %d files passed (%d with acTL, %d fdAT frames "
          "checked as PNGs of their own, %d checked again with PNG 3 chunks "
          "cut out), %d copies of committed fixtures left out; %d controls "
          "not refused" % (len(files) - failed, len(files), apngs,
                           STATS["frames"], STATS["png3"], copies,
                           len(not_refused)))
    if not files:
        print("pngcheck: no PNG files to check", file=sys.stderr)
        return 1
    return 1 if failed or not_refused else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
