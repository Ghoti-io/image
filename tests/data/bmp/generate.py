#!/usr/bin/env python3
"""Generate the BMP test fixtures.

Pillow covers the variants it can write; everything else is assembled byte by
byte here, because the interesting cases for a decoder are exactly the ones
common writers never produce: 16-bit 5-5-5 versus 5-6-5, top-down rows,
BITMAPCOREHEADER, the RLE encodings, and deliberately malformed files.

Run from this directory:  python3 generate.py
"""

import io
import struct
from pathlib import Path
# A fixture generator is pinned for the same reason a comparison oracle is:
# a fixture's bytes are part of what it means, and "whatever Pillow this
# machine has" is not a version anything records. `font` pins its fontTools
# the same way, and the fixtures
# under this directory are committed, so the version that wrote them outlives
# the machine that ran it.
#
# The one directory this script writes is declared read-write; the rest of the
# tree stays read-only, which is the same rule a comparison runs under and the
# reason a generator has to name its output rather than have it assumed.
import os as _os
import sys as _sys
_sys.path.insert(0, _os.path.join(
    _os.path.dirname(_os.path.dirname(_os.path.abspath(__file__)))))
from oracle_reexec import inside_or_reexec  # noqa: E402

inside_or_reexec("pillow",
    scratch=[_os.path.dirname(_os.path.abspath(__file__))])


from PIL import Image

HERE = Path(__file__).parent

# A 4x4 test pattern.  Distinct, non-symmetric, and every component differs so
# a channel swap or a row flip cannot go unnoticed.
PATTERN = [
    [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0)],
    [(255, 0, 255), (0, 255, 255), (255, 255, 255), (0, 0, 0)],
    [(128, 0, 0), (0, 128, 0), (0, 0, 128), (128, 128, 0)],
    [(64, 32, 16), (16, 32, 64), (200, 100, 50), (50, 100, 200)],
]


def write(name: str, data: bytes) -> None:
    (HERE / name).write_bytes(data)
    print(f"  {name} ({len(data)} bytes)")


# ---------------------------------------------------------------------------
# Byte-level BMP assembly
# ---------------------------------------------------------------------------

def file_header(file_size: int, data_offset: int) -> bytes:
    return struct.pack("<2sIHHI", b"BM", file_size, 0, 0, data_offset)


def info_header(width, height, bit_count, compression=0, image_size=0,
                clr_used=0, extra=b"") -> bytes:
    size = 40 + len(extra)
    return struct.pack("<IiiHHIIiiII", size, width, height, 1, bit_count,
                       compression, image_size, 2835, 2835, clr_used, 0) + extra


def os2v2_header(size, width, height, bit_count, compression=0,
                 clr_used=0) -> bytes:
    """A BITMAPCOREHEADER2 truncated to `size` bytes.

    Its first 40 bytes are byte-for-byte a BITMAPINFOHEADER; every field the
    header stops short of reads as zero.
    """
    full = struct.pack("<IiiHHIIiiII", size, width, height, 1, bit_count,
                       compression, 0, 0, 0, clr_used, 0)
    full += struct.pack("<HHHHIIII", 0, 0, 0, 0, 0, 0, 0, 0)
    assert len(full) == 64
    return full[:size]


def assemble(dib: bytes, palette: bytes, pixels: bytes) -> bytes:
    offset = 14 + len(dib) + len(palette)
    return (file_header(offset + len(pixels), offset) + dib + palette + pixels)


def pad_row(row: bytes) -> bytes:
    """Pad a row of pixel bytes up to a 4-byte boundary."""
    return row + b"\x00" * ((-len(row)) % 4)


def bottom_up(rows):
    """BMP stores the last row first unless the height is negative."""
    return list(reversed(rows))


# ---------------------------------------------------------------------------
# Pillow-written fixtures
# ---------------------------------------------------------------------------

def pillow_fixtures() -> None:
    img = Image.new("RGB", (4, 4))
    for y, row in enumerate(PATTERN):
        for x, rgb in enumerate(row):
            img.putpixel((x, y), rgb)
    img.save(HERE / "bmp_4x4_24bit.bmp")
    print("  bmp_4x4_24bit.bmp")

    img.convert("P", palette=Image.ADAPTIVE, colors=16).save(
        HERE / "bmp_4x4_8bit_palette.bmp")
    print("  bmp_4x4_8bit_palette.bmp")

    Image.new("RGB", (1, 1), (17, 34, 51)).save(HERE / "bmp_1x1_24bit.bmp")
    print("  bmp_1x1_24bit.bmp")

    # 1-bit: a checkerboard, so a shift in the bit unpacking is visible.
    mono = Image.new("1", (8, 4))
    for y in range(4):
        for x in range(8):
            mono.putpixel((x, y), 255 if (x + y) % 2 == 0 else 0)
    mono.save(HERE / "bmp_8x4_1bit.bmp")
    print("  bmp_8x4_1bit.bmp")


# ---------------------------------------------------------------------------
# Hand-assembled fixtures
# ---------------------------------------------------------------------------

def bgr24(rows) -> bytes:
    out = b""
    for row in rows:
        out += pad_row(b"".join(bytes([b, g, r]) for (r, g, b) in row))
    return out


def true_color_fixtures() -> None:
    # 24-bit, top-down (negative height).  Same pixels as the Pillow file, so
    # a decoder that ignores the sign produces a visibly flipped image.
    pixels = bgr24(PATTERN)  # Already top-down order.
    write("bmp_4x4_24bit_topdown.bmp",
          assemble(info_header(4, -4, 24), b"", pixels))

    # 16-bit BI_RGB: 5-5-5 with the top bit unused.  A decoder that assumes
    # 5-6-5 reads green and red from the wrong bit positions.
    def rgb555(r, g, b):
        return ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3)

    rows = []
    for row in bottom_up(PATTERN):
        rows.append(pad_row(b"".join(
            struct.pack("<H", rgb555(r, g, b)) for (r, g, b) in row)))
    write("bmp_4x4_16bit_555.bmp",
          assemble(info_header(4, 4, 16), b"", b"".join(rows)))

    # 16-bit BI_BITFIELDS declaring 5-6-5.
    def rgb565(r, g, b):
        return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)

    masks = struct.pack("<III", 0xF800, 0x07E0, 0x001F)
    rows = []
    for row in bottom_up(PATTERN):
        rows.append(pad_row(b"".join(
            struct.pack("<H", rgb565(r, g, b)) for (r, g, b) in row)))
    write("bmp_4x4_16bit_565.bmp",
          assemble(info_header(4, 4, 16, compression=3) + masks, b"",
                   b"".join(rows)))

    # 32-bit BI_RGB with every high byte zero: must decode fully opaque, not
    # fully transparent.
    rows = []
    for row in bottom_up(PATTERN):
        rows.append(b"".join(bytes([b, g, r, 0]) for (r, g, b) in row))
    write("bmp_4x4_32bit_zero_high_byte.bmp",
          assemble(info_header(4, 4, 32), b"", b"".join(rows)))

    # 32-bit BI_RGB whose spare high bytes are *not* all zero.  BI_RGB does
    # not define that byte, so this must still decode opaque by default; with
    # GIMG_BMP_RGB32_ALPHA_HEURISTIC it becomes an alpha ramp instead.  This
    # is bmpsuite's q/rgb32fakealpha.bmp in miniature.
    rows = []
    for y, row in enumerate(bottom_up(PATTERN)):
        spare = [0, 85, 170, 255][y]
        rows.append(b"".join(bytes([b, g, r, spare]) for (r, g, b) in row))
    write("bmp_4x4_32bit_dirty_high_byte.bmp",
          assemble(info_header(4, 4, 32), b"", b"".join(rows)))

    # 32-bit BI_BITFIELDS with an explicit alpha mask and a real alpha ramp.
    # The four masks live inside the header, which makes it a 56-byte
    # BITMAPV3INFOHEADER; a plain 40-byte header with BI_BITFIELDS carries
    # only the three color masks.
    masks = struct.pack("<IIII", 0x00FF0000, 0x0000FF00, 0x000000FF,
                        0xFF000000)
    rows = []
    for y, row in enumerate(bottom_up(PATTERN)):
        # Iterating bottom-up, so index y here is image row 3 - y.  The result
        # is an alpha ramp of 255, 170, 85, 0 reading down from the top.
        alpha = [0, 85, 170, 255][y]
        rows.append(b"".join(bytes([b, g, r, alpha]) for (r, g, b) in row))
    write("bmp_4x4_32bit_alpha.bmp",
          assemble(info_header(4, 4, 32, compression=3, extra=masks), b"",
                   b"".join(rows)))


def alphabitfields_fixture() -> None:
    """BI_ALPHABITFIELDS: four masks in the words after a 40-byte header.

    A V3 header carries its four masks inside itself; compression 6 puts them
    after a plain BITMAPINFOHEADER instead, where the palette would otherwise
    begin.  bmpsuite's q/rgba32abf.bmp is the same case, and nothing else
    installed here decodes one.
    """
    masks = struct.pack("<IIII", 0x00FF0000, 0x0000FF00, 0x000000FF,
                        0xFF000000)
    rows = []
    for y, row in enumerate(bottom_up(PATTERN)):
        alpha = [0, 85, 170, 255][y]
        rows.append(b"".join(bytes([b, g, r, alpha]) for (r, g, b) in row))
    # compression 6, and the masks follow the 40-byte header rather than
    # living inside it.
    write("bmp_4x4_alphabitfields.bmp",
          assemble(info_header(4, 4, 32, compression=6), masks,
                   b"".join(rows)))


def palette_fixtures() -> None:
    # A 6-entry palette; indices 0..5 only.
    colors = [(255, 0, 0), (0, 255, 0), (0, 0, 255),
              (255, 255, 0), (255, 0, 255), (0, 255, 255)]
    palette = b"".join(bytes([b, g, r, 0]) for (r, g, b) in colors)

    # 4-bit, 8x2: two indices per byte.
    indices = [
        [0, 1, 2, 3, 4, 5, 0, 1],
        [5, 4, 3, 2, 1, 0, 5, 4],
    ]
    rows = []
    for row in bottom_up(indices):
        packed = bytearray()
        for i in range(0, len(row), 2):
            packed.append((row[i] << 4) | row[i + 1])
        rows.append(pad_row(bytes(packed)))
    write("bmp_8x2_4bit.bmp",
          assemble(info_header(8, 2, 4, clr_used=6), palette, b"".join(rows)))

    # 8-bit with the same palette.
    rows = [pad_row(bytes(row)) for row in bottom_up(indices)]
    write("bmp_8x2_8bit.bmp",
          assemble(info_header(8, 2, 8, clr_used=6), palette, b"".join(rows)))

    # 2 bits per pixel: four indices, four to a byte.  A Windows CE addition
    # that the desktop API never accepted, so it is read and never written -
    # and until this fixture existed nothing here decoded one at all.
    two_bit = [
        [0, 1, 2, 3, 3, 2, 1, 0],
        [3, 2, 1, 0, 0, 1, 2, 3],
    ]
    rows = []
    for row in bottom_up(two_bit):
        packed = bytearray()
        for i in range(0, len(row), 4):
            packed.append((row[i] << 6) | (row[i + 1] << 4) |
                          (row[i + 2] << 2) | row[i + 3])
        rows.append(pad_row(bytes(packed)))
    write("bmp_8x2_2bit.bmp",
          assemble(info_header(8, 2, 2, clr_used=4), palette, b"".join(rows)))

    # BITMAPCOREHEADER: 12-byte header, 16-bit dimensions, 3-byte palette
    # entries, and no biClrUsed field (so the palette is the full 2^bpp).
    core = struct.pack("<IHHHH", 12, 8, 2, 1, 4)
    core_palette = b"".join(bytes([b, g, r]) for (r, g, b) in colors)
    core_palette += b"\x00" * 3 * (16 - len(colors))
    rows = []
    for row in bottom_up(indices):
        packed = bytearray()
        for i in range(0, len(row), 2):
            packed.append((row[i] << 4) | row[i + 1])
        rows.append(pad_row(bytes(packed)))
    write("bmp_8x2_core.bmp", assemble(core, core_palette, b"".join(rows)))


def os2_fixtures() -> None:
    """OS/2 2.x BITMAPCOREHEADER2 forms, and the RLE24 only OS/2 has.

    The header may stop at any multiple of 4 from 16 to 64, and every field it
    stops short of reads as zero.  Its first 40 bytes are byte-for-byte a
    BITMAPINFOHEADER, so the same picture written at 16, 40 and 64 bytes must
    decode identically - which is a property, and needs no reference decoder
    to check.
    """
    colors = [(255, 0, 0), (0, 255, 0), (0, 0, 255),
              (255, 255, 0), (255, 0, 255), (0, 255, 255)]
    palette = b"".join(bytes([b, g, r, 0]) for (r, g, b) in colors)
    indices = [
        [0, 1, 2, 3, 4, 5, 0, 1],
        [5, 4, 3, 2, 1, 0, 5, 4],
    ]
    rows = b"".join(pad_row(bytes(row)) for row in bottom_up(indices))

    # The full 64-byte form, and the smallest one there is.  A 16-byte header
    # stops before biCompression and biClrUsed, so the palette is the depth's
    # full 256 entries.
    write("bmp_8x2_os2v2_64.bmp",
          assemble(os2v2_header(64, 8, 2, 8, clr_used=6), palette, rows))
    full_palette = palette + b"\x00" * 4 * (256 - len(colors))
    write("bmp_8x2_os2v2_16.bmp",
          assemble(os2v2_header(16, 8, 2, 8), full_palette, rows))

    # ulCompression 3 is Huffman 1D to OS/2, not BI_BITFIELDS.  Reading it as
    # bitfields would look for masks that are not there.
    write("bmp_8x2_os2v2_huffman.bmp",
          assemble(os2v2_header(64, 8, 2, 1, compression=3), palette,
                   b"\x00" * 8))

    # ulCompression 4 is RLE24: an escape structure like RLE8's, but each
    # pixel is a BGR triple and there is no palette at all.  The fixture runs
    # every form through in one 8x2 image - encoded run, absolute run, delta,
    # end of line, end of bitmap - and the expected pixels are spelled out in
    # the test rather than derived from PATTERN.
    def rle24_run(count, rgb):
        r, g, b = rgb
        return bytes([count, b, g, r])

    def rle24_absolute(pixels):
        assert len(pixels) >= 3, "counts below 3 are escapes, not runs"
        body = b"".join(bytes([b, g, r]) for (r, g, b) in pixels)
        return bytes([0, len(pixels)]) + body + (b"\x00" * (len(body) & 1))

    red, green, blue = (255, 0, 0), (0, 255, 0), (0, 0, 255)
    yellow, magenta, cyan = (255, 255, 0), (255, 0, 255), (0, 255, 255)
    white = (255, 255, 255)

    # Rows are emitted bottom-up, so the image's last row is encoded first.
    #   row 1: R R R | G B Y | M M
    #   row 0: C C | skip 2 | W W | (the rest never reached, so black)
    rle24 = (rle24_run(3, red)
             + rle24_absolute([green, blue, yellow])
             + rle24_run(2, magenta)
             + bytes([0, 0])                  # End of line.
             + rle24_run(2, cyan)
             + bytes([0, 2, 2, 0])            # Delta: +2 columns, +0 rows.
             + rle24_run(2, white)
             + bytes([0, 1]))                 # End of bitmap.
    write("bmp_8x2_rle24.bmp",
          assemble(os2v2_header(64, 8, 2, 24, compression=4), b"", rle24))

    # ulCompression 1 and 2 mean RLE8 and RLE4 to OS/2 exactly as they do to
    # Windows, and that shared half of the vocabulary had no fixture: every
    # RLE8 and RLE4 file here carried a BITMAPINFOHEADER, so the arms that
    # resolve those two numbers in an OS/2 header were never taken. The same
    # picture in both headers must decode the same way, which is the property
    # the rest of this function is built on.
    rle8_indices = [
        [0, 0, 0, 1, 1, 1, 2, 2],
        [3, 3, 4, 4, 5, 5, 0, 0],
    ]

    def rle8_encode(index_rows):
        out = bytearray()
        for row in bottom_up(index_rows):
            i = 0
            while i < len(row):
                j = i
                while j < len(row) and row[j] == row[i]:
                    j += 1
                out += bytes([j - i, row[i]])
                i = j
            out += bytes([0, 0])       # End of line.
        out += bytes([0, 1])           # End of bitmap.
        return bytes(out)

    def rle4_encode(index_rows):
        out = bytearray()
        for row in bottom_up(index_rows):
            for i in range(0, len(row), 2):
                pair = (row[i] << 4) | row[i + 1]
                out += bytes([2, pair])
            out += bytes([0, 0])
        out += bytes([0, 1])
        return bytes(out)

    rle8_stream = rle8_encode(rle8_indices)
    write("bmp_8x2_os2v2_rle8.bmp",
          assemble(os2v2_header(64, 8, 2, 8, compression=1, clr_used=6),
                   palette, rle8_stream))
    write("bmp_8x2_win_rle8.bmp",
          assemble(info_header(8, 2, 8, compression=1, clr_used=6),
                   palette, rle8_stream))

    rle4_stream = rle4_encode(rle8_indices)
    write("bmp_8x2_os2v2_rle4.bmp",
          assemble(os2v2_header(64, 8, 2, 4, compression=2, clr_used=6),
                   palette, rle4_stream))
    write("bmp_8x2_win_rle4.bmp",
          assemble(info_header(8, 2, 4, compression=2, clr_used=6),
                   palette, rle4_stream))


def oversize_palette_fixture() -> None:
    """A biClrUsed larger than the indices can address.

    Clamped to 2^bpp rather than rejected: the surplus entries are
    unreachable, not wrong.  The file still has to carry the 256 entries the
    clamp will read, which is what makes this different from a truncated
    palette.
    """
    palette = b"".join(bytes([(i * 5) & 0xFF, (i * 3) & 0xFF, i, 0])
                       for i in range(256))
    rows = [pad_row(bytes([0, 1, 2, 255]))]
    write("bmp_4x1_oversize_palette.bmp",
          assemble(info_header(4, 1, 8, clr_used=1000), palette,
                   b"".join(rows)))


def rle_fixtures() -> None:
    colors = [(255, 0, 0), (0, 255, 0), (0, 0, 255),
              (255, 255, 0), (255, 0, 255), (0, 255, 255)]
    palette = b"".join(bytes([b, g, r, 0]) for (r, g, b) in colors)

    # RLE8 over an 8x2 image.  Rows are emitted bottom-up, so the first
    # encoded row is the image's last row.
    #   row 1 (bottom): 4 x index 2, then an absolute run of 1,2,3,4
    #   row 0 (top):    8 x index 0
    rle8 = bytes([
        4, 2,                       # Encoded run.
        0, 4, 1, 2, 3, 4,           # Absolute run of 4 (even, no padding).
        0, 0,                       # End of line.
        8, 0,                       # Encoded run.
        0, 1,                       # End of bitmap.
    ])
    write("bmp_8x2_rle8.bmp",
          assemble(info_header(8, 2, 8, compression=1, clr_used=6),
                   palette, rle8))

    # RLE4 over the same shape.  An encoded run alternates the two nibbles of
    # the value byte, so 0x12 means 1,2,1,2,...
    rle4 = bytes([
        4, 0x12,                    # 1,2,1,2
        0, 4, 0x34, 0x50,           # Absolute run of 4 nibbles: 3,4,5,0
        0, 0,                       # End of line.
        8, 0x00,                    # 0,0,0,0,0,0,0,0
        0, 1,                       # End of bitmap.
    ])
    write("bmp_8x2_rle4.bmp",
          assemble(info_header(8, 2, 4, compression=2, clr_used=6),
                   palette, rle4))

    # RLE8 with a delta that skips the rest of a row.  Skipped pixels must be
    # left at the zeroed initial value rather than filled or read past.
    rle_delta = bytes([
        2, 1,                       # Two pixels of index 1.
        0, 2, 3, 0,                 # Delta: +3 columns, +0 rows.
        3, 2,                       # Three pixels of index 2.
        0, 0,                       # End of line.
        8, 5,
        0, 1,                       # End of bitmap.
    ])
    write("bmp_8x2_rle8_delta.bmp",
          assemble(info_header(8, 2, 8, compression=1, clr_used=6),
                   palette, rle_delta))


def color_fixtures() -> None:
    """BITMAPV4HEADER and BITMAPV5HEADER color fields.

    bmpsuite carries these too - g/pal8v4.bmp, g/pal8v5.bmp, q/rgb24prof.bmp -
    but the suite is not vendored, and these pin the same behaviour with
    values chosen here rather than inherited.
    """
    def fxpt2dot30(value: float) -> int:
        return int(round(value * (1 << 30)))

    def fixed16(value: float) -> int:
        return int(round(value * 65536))

    # The ITU-R BT.709 primaries, which sRGB shares, written the way every
    # writer in reach writes them: xyY chromaticities normalized to sum to 1,
    # in fields the format declares as CIEXYZ.
    SRGB_ENDPOINTS = [0.6400, 0.3300, 0.0300,
                      0.3000, 0.6000, 0.1000,
                      0.1500, 0.0600, 0.7900]
    # Adobe RGB (1998): the same red and blue, a wider green.
    ADOBE_ENDPOINTS = [0.6400, 0.3300, 0.0300,
                       0.2100, 0.7100, 0.0800,
                       0.1500, 0.0600, 0.7900]

    def v4_tail(cs_type, endpoints, gamma):
        # A V4 header carries the four channel masks at offsets 40..55
        # whatever the compression is; they are simply zero for BI_RGB.  The
        # colour fields follow them, so leaving them out shifts everything
        # after and makes a 92-byte header no version defines.
        out = struct.pack("<4I", 0, 0, 0, 0)
        out += struct.pack("<I", cs_type)
        out += struct.pack("<9i", *[fxpt2dot30(v) for v in endpoints])
        out += struct.pack("<3I", *[fixed16(g) for g in gamma])
        return out

    def v5_tail(intent, profile_offset, profile_size):
        return struct.pack("<4I", intent, profile_offset, profile_size, 0)

    pixels = bgr24(bottom_up(PATTERN))

    # V4, LCS_CALIBRATED_RGB: the space is described by the endpoints and the
    # per-channel gammas rather than named.
    write("bmp_4x4_v4_calibrated.bmp",
          assemble(info_header(4, 4, 24,
                               extra=v4_tail(0, SRGB_ENDPOINTS, [2.2] * 3)),
                   b"", pixels))

    # The same, with Adobe RGB's green.
    write("bmp_4x4_v4_adobe.bmp",
          assemble(info_header(4, 4, 24,
                               extra=v4_tail(0, ADOBE_ENDPOINTS, [2.2] * 3)),
                   b"", pixels))

    # Three gammas that disagree describe a space one transfer function cannot
    # hold, so the transfer must be left unsaid rather than averaged.
    write("bmp_4x4_v4_split_gamma.bmp",
          assemble(info_header(4, 4, 24,
                               extra=v4_tail(0, SRGB_ENDPOINTS,
                                             [2.2, 1.8, 1.0])),
                   b"", pixels))

    # A V4 gamma at the top of what a 16.16 fixed-point field can hold.  PNG's
    # gAMA states gamma x 100000 in four bytes and cannot hold it, and the
    # conversion to uint32_t is undefined behaviour rather than a large
    # number - UBSan caught exactly that on a BMP-to-PNG conversion.  It is
    # past the 100 a transfer curve is applied with, so the loader leaves it
    # out with a recovery.
    write("bmp_4x4_v4_huge_gamma.bmp",
          assemble(info_header(4, 4, 24,
                               extra=v4_tail(0, SRGB_ENDPOINTS,
                                             [65535.9] * 3)),
                   b"", pixels))

    # V5 naming sRGB outright, with LCS_GM_GRAPHICS (relative colorimetric).
    write("bmp_4x4_v5_srgb.bmp",
          assemble(info_header(4, 4, 24,
                               extra=v4_tail(0x73524742, [0.0] * 9, [0.0] * 3)
                               + v5_tail(2, 0, 0)),
                   b"", pixels))

    # V5 with PROFILE_EMBEDDED.  The payload is shaped like the start of an
    # ICC profile and is not one - 128 bytes, too short for a tag table - so
    # a test can require the load to leave it out with a warning.
    profile = bytearray(128)
    profile[0:4] = struct.pack(">I", 128)      # Profile size, big-endian.
    profile[36:40] = b"acsp"                   # ICC file signature.
    for i in range(40, 128):
        profile[i] = (i * 7) & 0xFF
    dib = info_header(4, 4, 24,
                      extra=v4_tail(0x4D424544, [0.0] * 9, [0.0] * 3)
                      + v5_tail(4, 0, 0))
    # bV5ProfileData counts from the start of the DIB header, and the profile
    # is placed after the pixel data.
    offset = len(dib) + len(pixels)
    dib = dib[:108] + struct.pack("<4I", 4, offset, len(profile), 0)
    write("bmp_4x4_v5_icc.bmp",
          assemble(dib, b"", pixels + bytes(profile)))

    # The same V5 shape carrying a profile littleCMS parses and transforms
    # with, rather than the placeholder above.  The swap-red-and-green one:
    # a reader that applies it differs visibly from one that only carries it,
    # which is the distinction a corpus of plausible profiles cannot make.
    # See tests/data/icc/generate.py.
    import os as _os
    real_path = _os.path.join(
        _os.path.dirname(_os.path.dirname(_os.path.abspath(__file__))),
        "icc", "swap_rg.icc")
    if not _os.path.exists(real_path):
        raise SystemExit(
            "missing %s; run tests/data/icc/generate.py first" % real_path)
    with open(real_path, "rb") as f:
        real_profile = f.read()
    dib = info_header(4, 4, 24,
                      extra=v4_tail(0x4D424544, [0.0] * 9, [0.0] * 3)
                      + v5_tail(4, 0, 0))
    offset = len(dib) + len(pixels)
    dib = dib[:108] + struct.pack("<4I", 4, offset, len(real_profile), 0)
    write("bmp_4x4_v5_icc_swap_rg.bmp",
          assemble(dib, b"", pixels + real_profile))

    # PROFILE_LINKED: the "profile" is a file path.  It must not be followed -
    # opening a path an image names is acting on data.
    path = b"C:\\does\\not\\exist.icc\x00"
    dib = info_header(4, 4, 24,
                      extra=v4_tail(0x4C494E4B, [0.0] * 9, [0.0] * 3)
                      + v5_tail(4, 0, 0))
    offset = len(dib) + len(pixels)
    dib = dib[:108] + struct.pack("<4I", 4, offset, len(path), 0)
    write("bmp_4x4_v5_linked_profile.bmp",
          assemble(dib, b"", pixels + path))

    # A profile whose offset and size run off the end of the file.  The image
    # decodes untagged rather than being refused: a picture is not wrong
    # because its colour annotation is.
    dib = info_header(4, 4, 24,
                      extra=v4_tail(0x4D424544, [0.0] * 9, [0.0] * 3)
                      + v5_tail(4, 0, 0))
    dib = dib[:108] + struct.pack("<4I", 4, 100000, 4096, 0)
    write("bmp_4x4_v5_icc_past_eof.bmp", assemble(dib, b"", pixels))


def embedded_fixtures() -> None:
    """BI_JPEG and BI_PNG: the "pixel data" is a whole JPEG or PNG stream.

    The payloads are generated from PATTERN through Pillow, then wrapped, so
    a test can decode the wrapper and the payload separately and require the
    two to agree - which pins the wrapper without re-testing the JPEG and PNG
    codecs.
    """
    img = Image.new("RGB", (4, 4))
    for y, row in enumerate(PATTERN):
        for x, rgb in enumerate(row):
            img.putpixel((x, y), rgb)

    for name, fmt, compression in (("png", "PNG", 5), ("jpeg", "JPEG", 4)):
        buffer = io.BytesIO()
        img.save(buffer, format=fmt)
        payload = buffer.getvalue()
        # biSizeImage states the payload length, which is the only field that
        # does; the header's own width, height and depth describe the image
        # the wrapper stands in for.
        dib = info_header(4, 4, 24, compression=compression,
                          image_size=len(payload))
        write(f"bmp_4x4_embedded_{name}.bmp", assemble(dib, b"", payload))
        # The payload on its own, for the test to decode as a second opinion.
        write(f"bmp_4x4_embedded_{name}_payload.{name.replace('jpeg', 'jpg')}",
              payload)

    # A BI_PNG wrapper whose payload is not a PNG at all.  Refusing it is the
    # point: the inner stream is loaded through the codec the header named,
    # never through the prober, so this cannot become a BMP inside a BMP.
    dib = info_header(4, 4, 24, compression=5, image_size=16)
    write("bmp_embedded_png_not_a_png.bmp", assemble(dib, b"", b"not a png!!!!!!!"))

    # biBitCount says nothing about an embedded stream - the stream carries
    # its own depth - so the same payload must decode the same way whatever
    # the wrapper claims. A conformant BI_PNG file may leave the field at 0,
    # which is not a pixel depth at all; 64 is no less meaningless, and used
    # to be the one value that was refused, because the rule reserving 64 for
    # BI_RGB was about channel masks and byte-indexed encodings and caught
    # these in passing.
    buffer = io.BytesIO()
    img.save(buffer, format="PNG")
    png_payload = buffer.getvalue()
    for bit_count in (0, 32, 64):
        write(f"bmp_4x4_embedded_png_bpp{bit_count}.bmp",
              assemble(info_header(4, 4, bit_count, compression=5,
                                   image_size=len(png_payload)),
                       b"", png_payload))


def rgba64_fixture() -> None:
    """A 64-bit image, whose samples are s2.13 fixed point in linear light.

    8192 is 1.0.  The four pixels are chosen to pin the conversion rather than
    to look like anything: full red, then two values inside the sRGB curve's
    linear toe and above it, then a half-covered pixel.  A decoder that treats
    the samples as plain 16-bit integers, or that skips the transfer function,
    gets a visibly different answer for every one of them.
    """
    # (blue, green, red, alpha) as the file stores them.
    pixels = [
        (0, 0, 8192, 8192),      # red, opaque
        (20, 20, 8192, 8192),    # inside the linear toe: 12.92 * v
        (8192, 0, 0, 8192),      # blue, opaque
        (4096, 4096, 4096, 4096),  # mid grey, half covered
    ]
    body = b"".join(struct.pack("<4h", *px) for px in pixels)
    # One row of four pixels; 64 bits per pixel is already 4-byte aligned.
    dib = info_header(4, 1, 64)
    write("bmp_4x1_rgba64.bmp", assemble(dib, b"", body))


def bitmap_array_fixture() -> None:
    """An OS/2 'BA' container holding two bitmaps.

    bmpsuite's x/ba-bm.bmp holds exactly one entry, so nothing published
    exercises the chain.  Two entries, each a different colour, make a test
    able to say that entry 1 is reached and is not entry 0 again.

    Each entry's bfOffBits counts from the start of the *container*, which is
    what x/ba-bm.bmp does and what the OS/2 documentation means by a file
    offset.  Writing it relative to the entry would put the pixels 14 bytes
    early, so this fixture is only correct if that is respected.
    """
    def entry(pixels_bgr):
        dib = info_header(2, 1, 24)
        return dib, b"", pad_row(pixels_bgr)

    red_green = bytes([0, 0, 255, 0, 255, 0])
    blue_white = bytes([255, 0, 0, 255, 255, 255])
    parts = [entry(red_green), entry(blue_white)]

    # Two passes: the first to size everything, the second to write the
    # offsets, since each header names where the next one starts.
    ba_size = 14
    sizes = [ba_size + 14 + len(d) + len(p) + len(px) for d, p, px in parts]
    starts, at = [], 0
    for size in sizes:
        starts.append(at)
        at += size

    out = b""
    for i, (dib, palette, pixels) in enumerate(parts):
        nxt = starts[i + 1] if i + 1 < len(parts) else 0
        # usType 'BA', cbSize, offNext, cxDisplay, cyDisplay.
        out += struct.pack("<2sIIHH", b"BA", ba_size, nxt, 0, 0)
        data_offset = starts[i] + ba_size + 14 + len(dib) + len(palette)
        out += struct.pack("<2sIHHI", b"BM", 14 + len(dib) + len(palette) +
                           len(pixels), 0, 0, data_offset)
        out += dib + palette + pixels
    write("bmp_array_2_entries.bmp", out)


def huffman_fixture() -> None:
    """An OS/2 BMP compressed with CCITT Group 3 one-dimensional coding.

    bmpsuite's q/pal1huffmsb.bmp is the conformance case and is checked against
    g/pal1.bmp, the same picture stored plainly.  This one is small enough to
    reason about by hand and exists to pin two things that picture cannot say
    on its own: that a line beginning with black opens with a zero-length white
    run, and which palette index T.4's "black" means.

    The palette is deliberately not black-and-white - index 0 is red and index
    1 is blue - so that a decoder which inverted the two colours would produce
    a visibly different image rather than a plausible one.
    """
    # T.4 terminating codes, as (bits, length).
    W = {0: ("00110101", 8), 3: ("1000", 4), 6: ("1110", 4)}
    B = {2: ("11", 2), 5: ("0011", 4)}

    def encode(runs):
        """runs: alternating (white, black, white, ...) run lengths."""
        out = ""
        for i, n in enumerate(runs):
            table = W if i % 2 == 0 else B
            out += table[n][0]
            assert len(table[n][0]) == table[n][1]
        return out

    # Image rows, top to bottom: WWWBBBBB then BBWWWWWW.  The second opens with
    # a white run of zero, which is the case a line starting on black needs.
    top = encode([3, 5])
    bottom = encode([0, 2, 6])
    # BMP stores the last row first, so the bottom row is encoded first.
    stream = bottom + top
    stream += "0" * ((-len(stream)) % 8)
    data = bytes(int(stream[i:i + 8], 2) for i in range(0, len(stream), 8))

    # A 64-byte BITMAPCOREHEADER2 with ulCompression 3: Huffman 1D to OS/2,
    # which is BI_BITFIELDS to Windows at the same number.
    dib = struct.pack("<IiiHHIIiiII", 64, 8, 2, 1, 1, 3, len(data), 0, 0, 0, 0)
    dib += struct.pack("<HHHHIIII", 0, 0, 0, 0, 0, 0, 0, 0)
    palette = bytes([0, 0, 255, 0]) + bytes([255, 0, 0, 0])  # red, then blue
    write("bmp_8x2_huffman1d.bmp", assemble(dib, palette, data))


def malformed_fixtures() -> None:
    colors = [(255, 0, 0), (0, 255, 0)]
    palette = b"".join(bytes([b, g, r, 0]) for (r, g, b) in colors)

    # An 8-bit image whose pixel data references index 7 with only 2 palette
    # entries present.
    rows = [pad_row(bytes([0, 1, 7, 0]))]
    write("bmp_bad_palette_index.bmp",
          assemble(info_header(4, 1, 8, clr_used=2), palette, b"".join(rows)))

    # Declares 4x4 at 24bpp (48 bytes of pixel data) but supplies one row.
    write("bmp_truncated_pixels.bmp",
          assemble(info_header(4, 4, 24), b"", bgr24([PATTERN[0]])))

    # BI_BITFIELDS with a mask whose set bits are not contiguous.
    masks = struct.pack("<III", 0xF81F, 0x07E0, 0x001F)
    write("bmp_noncontiguous_mask.bmp",
          assemble(info_header(4, 4, 16, compression=3) + masks, b"",
                   b"\x00" * 32))

    # Zero width.
    write("bmp_zero_width.bmp", assemble(info_header(0, 4, 24), b"", b""))

    # A DIB header size no version uses.  It has to be outside 16..64 as well
    # as away from the Windows sizes: OS/2 2.x allows every multiple of 4 in
    # that range, so 44 - which this fixture used to carry - is legal there.
    bad = struct.pack("<IiiHHIIiiII", 100, 4, 4, 1, 24, 0, 0, 0, 0, 0, 0)
    bad += b"\x00" * 60
    write("bmp_unknown_header_size.bmp", assemble(bad, b"", b"\x00" * 48))

    # Correct header, wrong magic.
    data = bytearray(assemble(info_header(4, 4, 24), b"", bgr24(PATTERN)))
    data[0:2] = b"XY"
    write("bmp_bad_magic.bmp", bytes(data))

    # Pixel data offset pointing past the end of the file.
    body = assemble(info_header(4, 4, 24), b"", bgr24(PATTERN))
    data = bytearray(body)
    struct.pack_into("<I", data, 10, len(body) + 1000)
    write("bmp_offset_past_eof.bmp", bytes(data))

    # Each compression method is defined for exactly one bit depth (or, for
    # bitfields, two), and a header that disagrees with itself does not say
    # which half to believe. Every one of these rules had a refusal written
    # for it and no file that reached it.
    write("bmp_rle8_at_4bpp.bmp",
          assemble(info_header(4, 2, 4, compression=1, clr_used=2), palette,
                   bytes([2, 0, 0, 0, 2, 1, 0, 1])))
    write("bmp_huffman_at_8bpp.bmp",
          assemble(os2v2_header(64, 4, 2, 8, compression=3), palette,
                   b"\x00" * 8))
    write("bmp_rle24_at_8bpp.bmp",
          assemble(os2v2_header(64, 4, 2, 8, compression=4), palette,
                   b"\x00" * 8))
    write("bmp_bitfields_at_24bpp.bmp",
          assemble(info_header(4, 2, 24, compression=3) +
                   struct.pack("<III", 0xFF0000, 0x00FF00, 0x0000FF),
                   b"", b"\x00" * 24))

    # RLE with a negative height.  The two cannot be combined: an RLE stream's
    # "end of line" walks one way only, so a top-down RLE bitmap does not say
    # which way it walks.
    rle8 = bytes([4, 0, 0, 0, 4, 1, 0, 1])
    write("bmp_rle8_topdown.bmp",
          assemble(info_header(4, -2, 8, compression=1, clr_used=2),
                   palette, rle8))


if __name__ == "__main__":
    print("Pillow fixtures:")
    pillow_fixtures()
    print("True color fixtures:")
    true_color_fixtures()
    print("Palette fixtures:")
    alphabitfields_fixture()
    palette_fixtures()
    oversize_palette_fixture()
    print("OS/2 fixtures:")
    os2_fixtures()
    print("RLE fixtures:")
    rle_fixtures()
    print("Color fixtures:")
    color_fixtures()
    print("Embedded-stream fixtures:")
    embedded_fixtures()
    print("64-bit fixture:")
    rgba64_fixture()
    print("Bitmap array fixture:")
    bitmap_array_fixture()
    print("Huffman 1D fixture:")
    huffman_fixture()
    print("Malformed fixtures:")
    malformed_fixtures()
