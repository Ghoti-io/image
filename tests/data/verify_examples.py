#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Image.
"""Check what the example programs printed and wrote.

    verify_examples.py OUT_DIR VERSION

OUT_DIR is where the examples ran (tests/out/examples): each one's standard
output is in NAME.out there. VERSION is the version string the library was
built with.

- example: prints exactly "Ghoti.io Image version: VERSION".
- apng_white_block: says it wrote apng_white_block.png, of the size it names,
  and that file is an APNG of 12 frames, 100 x 100, each shown for 10/100 s,
  played forever, whose frame i, composited as the APNG specification says, is
  opaque black with a 15 x 15 opaque white block at
  (i * 85 / 11, (11 - i) * 85 / 11) - the animation the example's comment
  describes.

The PNG is read here with nothing but zlib: the chunk layout, the CRCs, the
sequence numbers, the filters and the composition (dispose and blend ops) are
this script's own reading of the PNG and APNG specifications, so a writer
defect that this library's own reader shares cannot hide here. Exit 0 when
everything matches, 1 with a line naming each difference otherwise.
"""

import struct
import sys
import zlib

IMG = 100
BLOCK = 15
FRAMES = 12

errors = []


def fail(msg):
    errors.append(msg)


def read_out(out_dir, name):
    try:
        with open(f"{out_dir}/{name}.out", "rb") as f:
            text = f.read().decode("utf-8", "replace")
    except OSError as e:
        fail(f"{name}: no output to read ({e})")
        return None
    return text.replace("\r\n", "\n")


def chunks(data):
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("no PNG signature")
    i = 8
    out = []
    while i < len(data):
        if i + 12 > len(data):
            raise ValueError(f"a chunk header runs past the end at {i}")
        n, = struct.unpack(">I", data[i:i + 4])
        kind = data[i + 4:i + 8]
        body = data[i + 8:i + 8 + n]
        if len(body) != n or i + 12 + n > len(data):
            raise ValueError(f"chunk {kind!r} at {i} runs past the end")
        crc, = struct.unpack(">I", data[i + 8 + n:i + 12 + n])
        if zlib.crc32(kind + body) & 0xFFFFFFFF != crc:
            raise ValueError(f"chunk {kind!r} at {i} has a bad CRC")
        out.append((kind, body))
        i += 12 + n
        if kind == b"IEND":
            break
    if i != len(data):
        raise ValueError(f"{len(data) - i} bytes after IEND")
    return out


def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def unfilter(raw, w, h, bpp):
    """Rows of w * bpp bytes from the inflated data (non-interlaced)."""
    stride = w * bpp
    if len(raw) != h * (stride + 1):
        raise ValueError(f"{len(raw)} inflated bytes for {w} x {h}")
    rows = []
    prev = bytearray(stride)
    for y in range(h):
        ft = raw[y * (stride + 1)]
        cur = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            a = cur[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if ft == 0:
                pass
            elif ft == 1:
                cur[x] = (cur[x] + a) & 0xFF
            elif ft == 2:
                cur[x] = (cur[x] + b) & 0xFF
            elif ft == 3:
                cur[x] = (cur[x] + ((a + b) >> 1)) & 0xFF
            elif ft == 4:
                cur[x] = (cur[x] + paeth(a, b, c)) & 0xFF
            else:
                raise ValueError(f"filter type {ft} in row {y}")
        rows.append(cur)
        prev = cur
    return rows


def to_rgba(rows, w, ctype, palette, trns):
    """Each row as RGBA 8-bit, for the 8-bit colour types."""
    out = []
    for row in rows:
        px = bytearray()
        for x in range(w):
            if ctype == 6:
                px += row[x * 4:x * 4 + 4]
            elif ctype == 2:
                rgb = bytes(row[x * 3:x * 3 + 3])
                key = trns is not None and len(trns) == 6 and \
                    rgb == bytes(trns[1::2])
                px += rgb + bytes([0 if key else 255])
            elif ctype == 0:
                g = row[x]
                key = trns is not None and len(trns) == 2 and g == trns[1]
                px += bytes([g, g, g, 0 if key else 255])
            elif ctype == 4:
                g, a = row[x * 2], row[x * 2 + 1]
                px += bytes([g, g, g, a])
            elif ctype == 3:
                k = row[x]
                if k * 3 + 3 > len(palette):
                    raise ValueError(f"palette index {k} past the palette")
                a = trns[k] if trns is not None and k < len(trns) else 255
                px += palette[k * 3:k * 3 + 3] + bytes([a])
        out.append(px)
    return out


def check_apng(path, said_bytes):
    try:
        with open(path, "rb") as f:
            data = f.read()
    except OSError as e:
        fail(f"apng_white_block: {e}")
        return
    if said_bytes is not None and said_bytes != len(data):
        fail(f"apng_white_block: said it wrote {said_bytes} bytes, the file "
             f"holds {len(data)}")
    try:
        cs = chunks(data)
    except ValueError as e:
        fail(f"apng_white_block: {e}")
        return
    if not cs or cs[0][0] != b"IHDR":
        fail("apng_white_block: IHDR is not the first chunk")
        return
    w, h, depth, ctype, comp, filt, inter = struct.unpack(">IIBBBBB", cs[0][1])
    if (w, h) != (IMG, IMG):
        fail(f"apng_white_block: {w} x {h}, not {IMG} x {IMG}")
        return
    bpp = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(ctype)
    if depth != 8 or bpp is None or comp or filt or inter:
        fail(f"apng_white_block: depth {depth}, colour type {ctype}, "
             f"interlace {inter}: not one this check reads")
        return
    palette = trns = actl = None
    frames = []   # [fcTL fields, [data bodies], from IDAT]
    seq_next = 0
    seen_idat = False
    for kind, body in cs[1:]:
        if kind == b"PLTE":
            palette = body
        elif kind == b"tRNS":
            trns = body
        elif kind == b"acTL":
            actl = struct.unpack(">II", body)
        elif kind == b"fcTL":
            f = struct.unpack(">IIIIIHHBB", body)
            if f[0] != seq_next:
                fail(f"apng_white_block: fcTL sequence {f[0]}, expected "
                     f"{seq_next}")
            seq_next = f[0] + 1
            frames.append([f, [], False])
        elif kind == b"IDAT":
            if frames and not seen_idat and len(frames) == 1:
                frames[0][2] = True
                frames[0][1].append(body)
            elif frames and frames[-1][2]:
                frames[-1][1].append(body)
            seen_idat = True
        elif kind == b"fdAT":
            s, = struct.unpack(">I", body[:4])
            if s != seq_next:
                fail(f"apng_white_block: fdAT sequence {s}, expected "
                     f"{seq_next}")
            seq_next = s + 1
            if not frames or frames[-1][2]:
                fail("apng_white_block: an fdAT with no fcTL of its own")
                return
            frames[-1][1].append(body[4:])
    if actl is None:
        fail("apng_white_block: no acTL (not an APNG)")
        return
    if actl != (FRAMES, 0):
        fail(f"apng_white_block: acTL says {actl[0]} frames, {actl[1]} plays;"
             f" expected {FRAMES}, 0 (forever)")
    if len(frames) != FRAMES:
        fail(f"apng_white_block: {len(frames)} frames, expected {FRAMES}")
        return
    if not frames[0][2]:
        fail("apng_white_block: the default image is not frame 0")
    canvas = [bytearray(w * 4) for _ in range(h)]
    for i, (f, bodies, _) in enumerate(frames):
        _, fw, fh, fx, fy, dn, dd, dispose, blend = f
        if (dn, dd) != (10, 100):
            fail(f"apng_white_block: frame {i} delay {dn}/{dd}, not 10/100")
        if fw == 0 or fh == 0 or fx + fw > w or fy + fh > h:
            fail(f"apng_white_block: frame {i} region {fw} x {fh} at "
                 f"({fx}, {fy}) is outside the canvas")
            return
        if dispose > 2 or blend > 1:
            fail(f"apng_white_block: frame {i} dispose {dispose}, blend "
                 f"{blend}: undefined")
            return
        try:
            rows = to_rgba(unfilter(zlib.decompress(b"".join(bodies)), fw, fh,
                                    bpp), fw, ctype, palette, trns)
        except (ValueError, zlib.error) as e:
            fail(f"apng_white_block: frame {i}: {e}")
            return
        if i == 0 and dispose == 2:
            dispose = 1   # APNG: PREVIOUS on the first frame is BACKGROUND
        saved = [bytearray(r) for r in canvas] if dispose == 2 else None
        for y in range(fh):
            for x in range(fw):
                src = rows[y][x * 4:x * 4 + 4]
                o = (fx + x) * 4
                dst = canvas[fy + y]
                if blend == 0 or src[3] == 255:
                    dst[o:o + 4] = src
                elif src[3] != 0:
                    # Not reached by an opaque animation; read as the spec's
                    # OVER on 8-bit samples, for completeness.
                    sa, da = src[3], dst[o + 3]
                    oa = sa + da * (255 - sa) // 255
                    for c in range(3):
                        dst[o + c] = (src[c] * sa + dst[o + c] * da *
                                      (255 - sa) // 255) // max(oa, 1)
                    dst[o + 3] = oa
        bx = i * (IMG - BLOCK) // (FRAMES - 1)
        by = (FRAMES - 1 - i) * (IMG - BLOCK) // (FRAMES - 1)
        wrong = 0
        first = None
        for y in range(h):
            for x in range(w):
                inside = bx <= x < bx + BLOCK and by <= y < by + BLOCK
                want = b"\xff\xff\xff\xff" if inside else b"\x00\x00\x00\xff"
                got = bytes(canvas[y][x * 4:x * 4 + 4])
                if got != want:
                    wrong += 1
                    if first is None:
                        first = (x, y, got.hex(), want.hex())
        if wrong:
            fail(f"apng_white_block: frame {i} has {wrong} wrong pixels "
                 f"(block expected at ({bx}, {by}); first at "
                 f"({first[0]}, {first[1]}): {first[2]}, expected {first[3]})")
        if dispose == 1:
            for y in range(fh):
                canvas[fy + y][fx * 4:(fx + fw) * 4] = bytes(fw * 4)
        elif dispose == 2:
            canvas = saved


def main():
    if len(sys.argv) != 3:
        print(__doc__, file=sys.stderr)
        return 2
    out_dir, version = sys.argv[1], sys.argv[2]

    text = read_out(out_dir, "example")
    if text is not None and text != f"Ghoti.io Image version: {version}\n":
        fail(f"example: printed {text!r}, expected "
             f"'Ghoti.io Image version: {version}'")

    text = read_out(out_dir, "apng_white_block")
    said = None
    if text is not None:
        if "SUCCESS: APNG created.\n" not in text:
            fail("apng_white_block: did not say it succeeded")
        if f"Library version: {version}\n" not in text:
            fail(f"apng_white_block: did not name library version {version}")
        for line in text.splitlines():
            if line.startswith("Wrote ") and \
                    line.endswith(" bytes to apng_white_block.png"):
                said = int(line.split()[1])
        if said is None:
            fail("apng_white_block: did not say what it wrote")
    check_apng(f"{out_dir}/apng_white_block.png", said)

    for e in errors:
        print(e, file=sys.stderr)
    if errors:
        print(f"Example output: {len(errors)} difference(s).", file=sys.stderr)
        return 1
    print(f"Example output verified: example printed version {version}; "
          f"apng_white_block wrote {FRAMES} frames, each the picture its "
          f"comment describes.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
