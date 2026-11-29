#!/usr/bin/env python3
"""Generate the GIF fixtures whose expected pixels come from the specification.

Every `spec_*.gif` here is assembled byte by byte from index arrays chosen in
this script, with an LZW encoder written out below from GIF89a section 22 and
Appendix F, and every `spec_*.expect` beside it holds what each frame must
decode to: the canvas after that frame, composed from the same index arrays by
the rules of sections 18, 20 and 23, worked out here and not by any decoder.
Nothing in this script imports an image library, so neither the files nor the
expectations depend on the code they are used to check.

The expectations are given twice, for the two settings of
GIMG_Decode_Options.gif_background:

- TRANSPARENT (the default): the screen before any frame, and what disposal
  2 restores, are transparent black (0, 0, 0, 0), as the library documents;
- PAINT: both are the colour the Background Color Index names (89a 18, 23),
  when there is a Global Color Table to name it from, and transparent black
  otherwise (89a 18 says the index is then to be ignored).

Everything else is the specification's: a frame is drawn at its position
through its Local Color Table when it has one and the Global one otherwise
(89a 20); a pixel whose index is the Graphic Control Extension's transparent
index is not drawn (89a 23); disposal 0 (none specified) and 1 leave the frame
in place, 2 restores its rectangle to the background, and 3 restores the
canvas to what it was before the frame was drawn (89a 23); an interlaced
frame's rows arrive in the four passes of 89a 20 and Appendix E; and the
canvas a frame's item decodes to is the one after the frame is drawn and
before its own disposal, which applies to the next frame.

`spec_manifest.tsv` lists every fixture with what it covers; the test that
reads them (tests/codec/gif/test_gif_spec_fixtures.cpp) refuses a directory
whose fixtures and manifest disagree. `--check` regenerates everything in
memory and fails if any committed byte differs.

Run from anywhere:  python3 -I tests/data/gif/generate_spec.py [--check]
"""

import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent

# ---------------------------------------------------------------------------
# Blocks (89a 17 - 27)
# ---------------------------------------------------------------------------


def header(version=b"89a"):
    return b"GIF" + version


def lsd(width, height, gct_bits=None, background=0, aspect=0):
    """Logical Screen Descriptor (89a 18); a table of 2**(gct_bits+1)."""
    packed = 0
    if gct_bits is not None:
        packed = 0x80 | 0x70 | (gct_bits & 7)
    return struct.pack("<HHBBB", width, height, packed, background, aspect)


def table_bytes(colors, bits):
    """A colour table of exactly 2**(bits+1) entries (89a 19, 21)."""
    assert len(colors) == 1 << (bits + 1), (len(colors), bits)
    return b"".join(bytes(c) for c in colors)


def bits_for(n):
    """The size field for a table of n entries, n a power of two from 2."""
    b = 0
    while (1 << (b + 1)) < n:
        b += 1
    assert 1 << (b + 1) == n, n
    return b


def descriptor(left, top, width, height, lct_bits=None, interlaced=False):
    """Image Descriptor (89a 20)."""
    packed = 0
    if lct_bits is not None:
        packed |= 0x80 | (lct_bits & 7)
    if interlaced:
        packed |= 0x40
    return b"\x2C" + struct.pack("<HHHHB", left, top, width, height, packed)


def gce(disposal=0, transparent=None, delay=0, index_without_flag=None):
    """Graphic Control Extension (89a 23)."""
    packed = (disposal & 7) << 2
    if transparent is not None:
        packed |= 1
        index = transparent
    else:
        index = index_without_flag or 0
    return (b"\x21\xF9\x04" + bytes((packed,)) + struct.pack("<H", delay)
            + bytes((index,)) + b"\x00")


def chain(data, sizes=(255,)):
    """Data sub-blocks (89a 15): the payload cut into blocks whose sizes cycle
    through `sizes`, then the terminator."""
    out = bytearray()
    i = 0
    k = 0
    while i < len(data):
        n = min(sizes[k % len(sizes)], len(data) - i)
        assert 1 <= n <= 255
        out += bytes((n,)) + data[i:i + n]
        i += n
        k += 1
    out += b"\x00"
    return bytes(out)


TRAILER = b"\x3B"

# ---------------------------------------------------------------------------
# LZW (89a 22, Appendix F)
# ---------------------------------------------------------------------------


def lzw(indices, min_code_size, full="clear", clear_every=None,
        double_clear=False, padding_codes=0, after_end=b"", must_fill=False):
    """Encode `indices` to the variable-length LZW of 89a 22.

    Codes are packed least significant bit first. The first code is a Clear;
    the table starts at Clear + 2; the code width starts at min_code_size + 1
    and grows by one when the entry just added is 2**width (the decoder adds
    each entry one code later than the encoder, which is why the encoder
    widens one entry late), up to 12 bits. When the table is full (its last
    entry, 4095, is in it):

    - full="clear": a Clear is sent at once and the table starts again;
    - full="deferred": nothing more is added and every later code is sent at
      12 bits, with no Clear at all (Appendix F allows an encoder to defer
      the Clear, and the decoder may not add an entry past 4095);
    - full=("deferred", n): as deferred for n more codes, then a Clear.

    clear_every=n also sends a Clear after every n codes since the last one;
    double_clear sends two Clears at the start; padding_codes sends that many
    codes for index 0 after the last pixel (padding a decoder must ignore,
    since the image already holds every pixel); after_end is appended after
    the End of Information code, inside the data, where nothing may be read.
    must_fill asserts that the table did fill, so a fixture about a full table
    cannot quietly stop reaching one.
    """
    clear = 1 << min_code_size
    end = clear + 1
    out = bytearray()
    acc = 0
    nbits = 0

    def emit(code, width):
        nonlocal acc, nbits
        assert 0 <= code < (1 << width), (code, width)
        acc |= code << nbits
        nbits += width
        while nbits >= 8:
            out.append(acc & 0xFF)
            acc >>= 8
            nbits -= 8

    state = {}

    def reset():
        state["dict"] = {bytes((i,)): i for i in range(clear)}
        state["next"] = end + 1
        state["width"] = min_code_size + 1
        state["since_clear"] = 0
        state["deferred"] = None

    reset()
    emit(clear, state["width"])
    if double_clear:
        emit(clear, state["width"])
    counted = {"codes": 0, "filled": False}

    def send(code):
        emit(code, state["width"])
        state["since_clear"] += 1
        counted["codes"] += 1

    current = b""
    for value in indices:
        assert value < clear, (value, clear)
        candidate = current + bytes((value,))
        if candidate in state["dict"]:
            current = candidate
            continue
        send(state["dict"][current])
        if clear_every is not None and state["since_clear"] >= clear_every:
            emit(clear, state["width"])
            reset()
        elif state["next"] < 4096:
            state["dict"][candidate] = state["next"]
            state["next"] += 1
            if state["next"] - 1 == (1 << state["width"]) and state["width"] < 12:
                state["width"] += 1
        else:
            # The table is full.
            counted["filled"] = True
            if full == "clear":
                emit(clear, state["width"])
                reset()
            elif full == "deferred":
                pass
            else:
                kind, n = full
                assert kind == "deferred"
                if state["deferred"] is None:
                    state["deferred"] = 0
                state["deferred"] += 1
                if state["deferred"] >= n:
                    emit(clear, state["width"])
                    reset()
        current = bytes((value,))
    if current:
        send(state["dict"][current])
    for _ in range(padding_codes):
        # The decoder adds an entry for each code it reads after the first, so
        # the encoder counts one for each padding code too, to widen in step.
        send(0)
        if state["next"] < 4096:
            state["next"] += 1
            if state["next"] - 1 == (1 << state["width"]) and state["width"] < 12:
                state["width"] += 1
    emit(end, state["width"])
    if nbits:
        out.append(acc & 0xFF)
    assert counted["filled"] or not must_fill, "the code table never filled"
    return bytes(out) + after_end, counted["codes"]


# ---------------------------------------------------------------------------
# What a decoder must show (89a 18, 20, 23)
# ---------------------------------------------------------------------------

INTERLACE_PASSES = ((0, 8), (4, 8), (2, 4), (1, 2))


def stored_row_order(height):
    """The row each stored row of an interlaced image lands on (89a 20)."""
    rows = []
    for start, step in INTERLACE_PASSES:
        rows.extend(range(start, height, step))
    assert sorted(rows) == list(range(height))
    return rows


class Frame:
    def __init__(self, w, h, indices, left=0, top=0, lct=None, disposal=None,
                 transparent=None, interlaced=False, min_code_size=None,
                 lzw_options=None, sizes=(255,), gce_index_without_flag=None):
        assert len(indices) == w * h
        self.w, self.h, self.indices = w, h, list(indices)
        self.left, self.top = left, top
        self.lct = lct
        self.disposal = disposal          # None: no Graphic Control Extension
        self.transparent = transparent
        self.interlaced = interlaced
        self.min_code_size = min_code_size
        self.lzw_options = lzw_options or {}
        self.sizes = sizes
        self.gce_index_without_flag = gce_index_without_flag


class Gif:
    def __init__(self, name, what, clause, w, h, frames, gct=None,
                 background=0, version=b"89a"):
        self.name, self.what, self.clause = name, what, clause
        self.w, self.h, self.frames = w, h, frames
        self.gct, self.background, self.version = gct, background, version

    def encode(self):
        out = bytearray(header(self.version))
        gct_bits = bits_for(len(self.gct)) if self.gct is not None else None
        out += lsd(self.w, self.h, gct_bits, self.background)
        if self.gct is not None:
            out += table_bytes(self.gct, gct_bits)
        for f in self.frames:
            assert f.left + f.w <= self.w and f.top + f.h <= self.h
            if f.disposal is not None or f.transparent is not None:
                out += gce(f.disposal or 0, f.transparent,
                           index_without_flag=f.gce_index_without_flag)
            lct_bits = bits_for(len(f.lct)) if f.lct is not None else None
            out += descriptor(f.left, f.top, f.w, f.h, lct_bits, f.interlaced)
            if f.lct is not None:
                out += table_bytes(f.lct, lct_bits)
            table = f.lct if f.lct is not None else self.gct
            mcs = f.min_code_size
            if mcs is None:
                mcs = max(2, bits_for(len(table)) + 1)
            stored = f.indices
            if f.interlaced:
                order = stored_row_order(f.h)
                stored = []
                for y in order:
                    stored.extend(f.indices[y * f.w:(y + 1) * f.w])
            data, _ = lzw(stored, mcs, **f.lzw_options)
            out += bytes((mcs,)) + chain(data, f.sizes)
        out += TRAILER
        return bytes(out)

    def expect(self, paint):
        blank = (0, 0, 0, 0)
        if paint and self.gct is not None and self.background < len(self.gct):
            blank = tuple(self.gct[self.background]) + (255,)
        canvas = [blank] * (self.w * self.h)
        shown = []
        for f in self.frames:
            before = list(canvas)
            table = f.lct if f.lct is not None else self.gct
            for y in range(f.h):
                for x in range(f.w):
                    idx = f.indices[y * f.w + x]
                    if f.transparent is not None and idx == f.transparent:
                        continue
                    assert idx < len(table), "a fixture here never addresses past its table"
                    canvas[(f.top + y) * self.w + f.left + x] = tuple(table[idx]) + (255,)
            shown.append(list(canvas))
            if f.disposal == 2:
                for y in range(f.h):
                    for x in range(f.w):
                        canvas[(f.top + y) * self.w + f.left + x] = blank
            elif f.disposal == 3:
                canvas = before
        return shown

    def expect_bytes(self):
        out = bytearray(b"GSPX")
        out += struct.pack("<III", len(self.frames), self.w, self.h)
        for paint in (False, True):
            for canvas in self.expect(paint):
                for px in canvas:
                    out += bytes(px)
        return bytes(out)


# ---------------------------------------------------------------------------
# Colours and index patterns
# ---------------------------------------------------------------------------


def palette(n, salt=0):
    """n entries, every one distinct from every other in its first channel
    and none of them black, so a wrong entry or a channel swap cannot pass."""
    return [((i * 255 // max(1, n - 1)) if n > 1 else 128,
             (37 * i + 91 + salt) % 256,
             (255 - (11 * i + salt) % 256)) for i in range(n)]


def lcg(seed):
    """A fixed pseudo-random sequence (Numerical Recipes' constants)."""
    x = seed & 0xFFFFFFFF
    while True:
        x = (1664525 * x + 1013904223) & 0xFFFFFFFF
        yield x >> 16


def random_indices(n, colors, seed):
    g = lcg(seed)
    return [next(g) % colors for _ in range(n)]


def pattern(w, h, colors, a=3, b=5):
    return [(a * x + b * y + (x * y) % 7) % colors for y in range(h) for x in range(w)]


def rect(w, h, value_of):
    return [value_of(x, y) for y in range(h) for x in range(w)]


# ---------------------------------------------------------------------------
# The fixtures
# ---------------------------------------------------------------------------


def fixtures():
    out = []
    add = out.append

    # Every minimum code size, each with a table of exactly 2**size entries
    # and every index used.
    for s in range(2, 9):
        n = 1 << s
        g = palette(n, salt=s)
        # 7 is prime to every power of two, so the first n pixels are a
        # permutation of the table and every index is used.
        every = [(k * 7 + k // n) % n for k in range(32 * 16)]
        assert set(every) == set(range(n))
        add(Gif(f"spec_codesize_{s}", f"minimum code size {s}, a Global Color "
                f"Table of {n} entries, every index used",
                "89a 22", 32, 16, [Frame(32, 16, every)], gct=g))
    add(Gif("spec_codesize_8_small_table", "minimum code size 8 over a "
            "4-entry table: the code size is set independently of the table",
            "89a 22", 16, 8, [Frame(16, 8, pattern(16, 8, 4), min_code_size=8)],
            gct=palette(4, 3)))
    add(Gif("spec_codesize_2_two_colors", "a 2-entry table at minimum code "
            "size 2, the smallest the format allows", "89a 22",
            13, 7, [Frame(13, 7, pattern(13, 7, 2))], gct=palette(2, 9)))

    # The table filling up, and what follows.
    big = random_indices(128 * 96, 256, 1)
    g256 = palette(256, 1)
    add(Gif("spec_lzw_full_clear", "the code table fills (4096 entries) and a "
            "Clear follows at once, repeatedly", "89a 22, Appendix F",
            128, 96, [Frame(128, 96, big, lzw_options={"must_fill": True})],
            gct=g256))
    add(Gif("spec_lzw_full_deferred", "the code table fills and the encoder "
            "never sends a Clear: every later code is 12 bits and adds "
            "nothing", "89a 22, Appendix F", 128, 96,
            [Frame(128, 96, big, lzw_options={"full": "deferred", "must_fill": True})],
            gct=g256))
    add(Gif("spec_lzw_full_deferred_then_clear", "the table fills, 300 codes "
            "follow at 12 bits adding nothing, then a Clear", "89a 22, "
            "Appendix F", 128, 96,
            [Frame(128, 96, big, lzw_options={"full": ("deferred", 300),
                                               "must_fill": True})],
            gct=g256))
    four = random_indices(192 * 160, 4, 7)
    add(Gif("spec_lzw_full_deferred_code_size_2", "the table fills at "
            "minimum code size 2 (codes grow from 3 bits to 12) and the Clear "
            "is deferred", "89a 22, Appendix F", 192, 160,
            [Frame(192, 160, four, lzw_options={"full": "deferred", "must_fill": True})],
            gct=palette(4, 5)))
    add(Gif("spec_lzw_clear_every_50", "a Clear after every 50 codes, two at "
            "the start", "89a 22", 40, 30,
            [Frame(40, 30, random_indices(1200, 16, 3),
                   lzw_options={"clear_every": 50, "double_clear": True})],
            gct=palette(16, 2)))
    add(Gif("spec_lzw_clear_every_1", "a Clear after every code: no entry is "
            "ever used", "89a 22", 9, 5,
            [Frame(9, 5, pattern(9, 5, 8), lzw_options={"clear_every": 1})],
            gct=palette(8, 4)))
    add(Gif("spec_lzw_kwkwk", "long runs of one index, so codes name the entry "
            "being defined (the KwKwK case of Appendix F)", "89a 22, Appendix F",
            64, 16, [Frame(64, 16, rect(64, 16, lambda x, y: (y // 4) % 4 if x < 60 else x % 4))],
            gct=palette(4, 6)))
    add(Gif("spec_lzw_padding_codes", "codes past the last pixel before the "
            "end code: padding, as the image already holds every pixel",
            "89a 22", 10, 6,
            [Frame(10, 6, pattern(10, 6, 8), lzw_options={"padding_codes": 9})],
            gct=palette(8, 8)))
    add(Gif("spec_lzw_bytes_after_end", "bytes after the End of Information "
            "code, inside the data: nothing past it is read", "89a 22",
            10, 6, [Frame(10, 6, pattern(10, 6, 8),
                          lzw_options={"after_end": b"\xFF\x00\x5A\xA5\x13"})],
            gct=palette(8, 8)))
    for sizes in ((1,), (2,), (7,), (254,), (1, 255, 3, 128, 2, 64)):
        name = "_".join(str(s) for s in sizes)
        add(Gif(f"spec_subblocks_{name}", "the code stream cut into data "
                f"sub-blocks of {', '.join(str(s) for s in sizes)} bytes, so "
                "codes straddle the cuts", "89a 15, 22", 30, 20,
                [Frame(30, 20, random_indices(600, 32, 11), sizes=sizes)],
                gct=palette(32, 7)))

    # Interlacing: every height up to the one where all four passes are
    # non-empty, and a few past it.
    for h in (1, 2, 3, 4, 5, 6, 7, 8, 9, 17):
        add(Gif(f"spec_interlace_h{h}", f"an interlaced image {h} rows tall, "
                "each row its own", "89a 20, Appendix E", 5, h,
                [Frame(5, h, rect(5, h, lambda x, y: (y * 2 + (x % 2)) % 32),
                       interlaced=True)], gct=palette(32, h)))
    add(Gif("spec_interlace_in_animation", "an interlaced frame at an offset "
            "over a progressive one", "89a 20, 23", 12, 12,
            [Frame(12, 12, pattern(12, 12, 8), disposal=1),
             Frame(7, 9, rect(7, 9, lambda x, y: (x + 2 * y) % 8), left=3,
                   top=2, interlaced=True, disposal=1, transparent=5)],
            gct=palette(8, 12)))

    # Disposal: frame 0 covers the screen, frame 1 (a patch with transparent
    # pixels) carries the disposal under test, frame 2 is drawn after it.
    bg = palette(8, 20)
    base = Frame(10, 8, pattern(10, 8, 8), disposal=1)

    def patch(disposal):
        return Frame(5, 4, rect(5, 4, lambda x, y: 7 if (x + y) % 3 == 0 else (x + y) % 6),
                     left=2, top=1, disposal=disposal, transparent=7)

    after = Frame(4, 5, rect(4, 5, lambda x, y: 7 if x == y else 3), left=4,
                  top=2, disposal=1, transparent=7)
    for d in (0, 1, 2, 3):
        add(Gif(f"spec_disposal_{d}", f"a patch with transparent pixels "
                f"disposed of by method {d}, then another frame over it",
                "89a 23", 10, 8, [base, patch(d), after], gct=bg,
                background=4))
    add(Gif("spec_disposal_3_first_frame", "disposal 3 on the first frame: "
            "the canvas goes back to the screen before anything was drawn",
            "89a 23", 9, 7,
            [Frame(4, 3, pattern(4, 3, 8), left=1, top=1, disposal=3),
             Frame(3, 3, pattern(3, 3, 8, 1, 2), left=5, top=3, disposal=1)],
            gct=palette(8, 31), background=6))
    add(Gif("spec_disposal_3_chain", "three frames each disposed of by method "
            "3: each restores the canvas before itself", "89a 23", 8, 8,
            [Frame(8, 8, pattern(8, 8, 8), disposal=1),
             Frame(4, 4, pattern(4, 4, 8, 2, 1), left=0, top=0, disposal=3),
             Frame(4, 4, pattern(4, 4, 8, 1, 3), left=2, top=2, disposal=3),
             Frame(4, 4, pattern(4, 4, 8, 5, 1), left=4, top=4, disposal=3),
             Frame(2, 2, [1, 2, 3, 4], left=3, top=3, disposal=1)],
            gct=palette(8, 32), background=2))
    add(Gif("spec_disposal_2_then_transparent", "disposal 2, then a frame "
            "mostly transparent over the hole it left", "89a 23", 8, 6,
            [Frame(8, 6, pattern(8, 6, 8), disposal=1),
             Frame(6, 4, pattern(6, 4, 8, 1, 1), left=1, top=1, disposal=2),
             Frame(8, 6, rect(8, 6, lambda x, y: 0 if (x * y) % 5 else 7),
                   disposal=1, transparent=0)],
            gct=palette(8, 33), background=5))
    g = lcg(41)
    long_frames = []
    for k in range(24):
        fw = 2 + next(g) % 9
        fh = 2 + next(g) % 7
        left = next(g) % (12 - fw + 1)
        top = next(g) % (10 - fh + 1)
        long_frames.append(Frame(fw, fh, random_indices(fw * fh, 16, 100 + k),
                                 left=left, top=top, disposal=k % 4,
                                 transparent=(k * 5) % 16 if k % 3 else None))
    add(Gif("spec_disposal_mixed_24", "24 frames cycling through disposals "
            "0 to 3, at random places, most with a transparent index", "89a 23",
            12, 10, long_frames, gct=palette(16, 34), background=9))

    # Transparency.
    t = palette(256, 40)
    add(Gif("spec_transparent_index_0", "transparent index 0 over a frame "
            "below", "89a 23", 8, 8,
            [Frame(8, 8, pattern(8, 8, 256, 37, 11), disposal=1),
             Frame(8, 8, rect(8, 8, lambda x, y: 0 if (x + y) % 2 else 200 + x),
                   disposal=1, transparent=0)], gct=t))
    add(Gif("spec_transparent_index_255", "transparent index 255 in a 256-entry "
            "table", "89a 23", 8, 8,
            [Frame(8, 8, pattern(8, 8, 256, 13, 17), disposal=1),
             Frame(6, 6, rect(6, 6, lambda x, y: 255 if x < y else x * 40 + y),
                   left=1, top=1, disposal=1, transparent=255)], gct=t))
    add(Gif("spec_transparent_index_unused", "a transparent index no pixel "
            "uses: every pixel is drawn", "89a 23", 6, 4,
            [Frame(6, 4, pattern(6, 4, 8), disposal=1, transparent=99)],
            gct=palette(128, 41)))
    add(Gif("spec_transparent_on_empty_screen", "transparent pixels in the "
            "first frame show the screen: transparent, or painted", "89a 18, 23",
            6, 5, [Frame(6, 5, rect(6, 5, lambda x, y: 3 if (x ^ y) & 1 else x),
                         disposal=1, transparent=3)],
            gct=palette(8, 42), background=6))
    add(Gif("spec_gce_index_without_flag", "a control extension naming index "
            "2 with the transparency flag clear: index 2 is drawn", "89a 23",
            6, 4, [Frame(6, 4, pattern(6, 4, 4), disposal=1,
                         gce_index_without_flag=2)], gct=palette(4, 43)))

    # Colour tables.
    g = palette(16, 50)
    add(Gif("spec_local_tables", "frames alternating between the Global "
            "Color Table and Local ones of 4, 256 and 2 entries", "89a 18, 20",
            10, 10,
            [Frame(10, 10, pattern(10, 10, 16), disposal=1),
             Frame(6, 6, pattern(6, 6, 4, 1, 1), left=1, top=1, disposal=1,
                   lct=palette(4, 51)),
             Frame(5, 5, pattern(5, 5, 16, 2, 3), left=5, top=5, disposal=1),
             Frame(10, 3, pattern(10, 3, 256, 31, 7), left=0, top=7, disposal=1,
                   lct=palette(256, 52)),
             Frame(3, 10, pattern(3, 10, 2), left=7, top=0, disposal=1,
                   lct=palette(2, 53))],
            gct=g, background=3))
    add(Gif("spec_local_tables_no_global", "no Global Color Table, every "
            "frame its own, with disposal 2: no background to paint", "89a 18",
            8, 6,
            [Frame(8, 6, pattern(8, 6, 8), lct=palette(8, 54), disposal=2),
             Frame(4, 4, pattern(4, 4, 4), left=2, top=1, lct=palette(4, 55),
                   disposal=1)], gct=None, background=3))
    add(Gif("spec_background_disposal_2", "disposal 2 restores the "
            "background: transparent, or the colour index 5 names", "89a 18, 23",
            9, 9,
            [Frame(9, 9, pattern(9, 9, 8), disposal=1),
             Frame(5, 5, pattern(5, 5, 8, 1, 2), left=2, top=2, disposal=2),
             Frame(3, 3, pattern(3, 3, 8, 2, 2), left=0, top=6, disposal=1)],
            gct=palette(8, 60), background=5))
    add(Gif("spec_87a_two_images", "an 87a file of two images and no "
            "extensions, the second over the first", "87a, 89a 20", 7, 5,
            [Frame(7, 5, pattern(7, 5, 4)),
             Frame(3, 2, pattern(3, 2, 4, 1, 1), left=4, top=3)],
            gct=palette(4, 61), version=b"87a"))
    add(Gif("spec_frames_at_every_edge", "patches flush with each edge of the "
            "screen and one a single pixel", "89a 20", 11, 9,
            [Frame(11, 9, pattern(11, 9, 8), disposal=1),
             Frame(3, 9, pattern(3, 9, 8, 1, 1), left=8, top=0, disposal=1),
             Frame(11, 2, pattern(11, 2, 8, 2, 1), left=0, top=7, disposal=1),
             Frame(1, 1, [6], left=0, top=0, disposal=1),
             Frame(1, 1, [2], left=10, top=8, disposal=1)],
            gct=palette(8, 62)))
    return out


def main(argv):
    check = "--check" in argv
    gifs = fixtures()
    names = [g.name for g in gifs]
    assert len(names) == len(set(names))
    manifest = ["# name\tframes\twidth\theight\tclause\twhat"]
    produced = {}
    for g in gifs:
        produced[g.name + ".gif"] = g.encode()
        produced[g.name + ".expect"] = g.expect_bytes()
        manifest.append(f"{g.name}\t{len(g.frames)}\t{g.w}\t{g.h}\t{g.clause}\t{g.what}")
    produced["spec_manifest.tsv"] = ("\n".join(manifest) + "\n").encode()
    stale = sorted(p.name for p in HERE.glob("spec_*") if p.name not in produced)
    bad = []
    for name, data in produced.items():
        path = HERE / name
        if check:
            if not path.exists() or path.read_bytes() != data:
                bad.append(name)
        else:
            path.write_bytes(data)
    if check:
        if bad or stale:
            print("differs from the generator: " + ", ".join(bad + stale))
            return 1
        print(f"{len(gifs)} spec fixtures match the generator")
        return 0
    for name in stale:
        (HERE / name).unlink()
    print(f"wrote {len(gifs)} fixtures, their expectations and the manifest")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
