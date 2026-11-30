#!/usr/bin/env python3
"""Generate the colour-description fixtures.

Each file states something about its colour that no colour transform can use
- a white point or a primary whose y is zero, three primaries on one line, a
white on the line through two primaries, a profile that is not one, a profile
whose red colorant is zero, a profile cut short, a gamma outside 0.01 to 100
- beside a control that states the same thing usably. tests/codec/test_color_description_load.cpp reads them: the decoders
leave the unusable part out with a recovery, which a strict load or decode
refuses, and keep the control's.

TIFF, PNG and BMP files are written whole here. The JPEG and WebP files are a
committed fixture with one segment or chunk added, because what is under test
is that segment, and an entropy coder in this script would only be a second
thing to get right. The good profile is tests/data/icc/srgb_g22.icc, and the
zero-red one is the same profile with its rXYZ tag's XYZ set to zero (its
white point alone will not do: libs/color names a profile whose colorants are
sRGB's by those, and reads no white from it).

Standard library only; rerun from anywhere and the files come out the same.
"""

import os
import struct
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.dirname(HERE)


def read(rel):
    with open(os.path.join(DATA, rel), "rb") as f:
        return f.read()


def write(name, data):
    with open(os.path.join(HERE, name), "wb") as f:
        f.write(data)


GOOD_ICC = read("icc/srgb_g22.icc")


def zero_tag(icc, tag):
    """The profile with the XYZ of its @p tag set to (0, 0, 0)."""
    out = bytearray(icc)
    (count,) = struct.unpack(">I", icc[128:132])
    for i in range(count):
        sig, off, size = struct.unpack(">4sII", icc[132 + 12 * i:144 + 12 * i])
        if sig == tag:
            assert icc[off:off + 4] == b"XYZ " and size == 20
            out[off + 8:off + 20] = bytes(12)
            return bytes(out)
    raise ValueError("no %r" % tag)


ZERO_RED_ICC = zero_tag(GOOD_ICC, b"rXYZ")
# 200 bytes that are not a profile: their own size where a profile states it,
# and no 'acsp' at offset 36.
JUNK_ICC = struct.pack(">I", 200) + bytes((i * 37 + 11) & 0xFF
                                          for i in range(4, 200))
assert JUNK_ICC[36:40] != b"acsp"
# A profile cut short: its header says 532 bytes and 300 are there.
CUT_ICC = GOOD_ICC[:300]

# Chromaticities as (x, y). Adobe RGB (1998) with D65.
D65 = (0.3127, 0.3290)
ADOBE = [(0.64, 0.33), (0.21, 0.71), (0.15, 0.06)]
# The three on one line: blue moved onto the line through red and green.
LINE = [(0.64, 0.33), (0.21, 0.71), (0.425, 0.52)]
# A red whose y is zero.
RED_Y0 = [(0.64, 0.0), (0.21, 0.71), (0.15, 0.06)]
# A white on the line through red and green.
WHITE_ON_EDGE = (0.425, 0.52)
WHITE_Y0 = (0.3127, 0.0)

# --- TIFF --------------------------------------------------------------------

SHORT, LONG, RATIONAL, UNDEFINED = 3, 4, 5, 7


def rational(v):
    return (int(round(v * 100000)), 100000)


def tiff(white=None, primaries=None, icc=None):
    """A 1x1 RGB 8-bit uncompressed little-endian TIFF."""
    fields = [
        (256, SHORT, [1]),
        (257, SHORT, [1]),
        (258, SHORT, [8, 8, 8]),
        (259, SHORT, [1]),
        (262, SHORT, [2]),
        (273, LONG, ["@data"]),
        (277, SHORT, [3]),
        (278, SHORT, [1]),
        (279, LONG, [3]),
        (284, SHORT, [1]),
    ]
    if white is not None:
        fields.append((318, RATIONAL, [rational(white[0]), rational(white[1])]))
    if primaries is not None:
        vals = []
        for x, y in primaries:
            vals += [rational(x), rational(y)]
        fields.append((319, RATIONAL, vals))
    if icc is not None:
        fields.append((34675, UNDEFINED, list(icc)))
    fields.sort(key=lambda f: f[0])

    pixels = bytes([200, 100, 50, 0])  # one pixel, padded to even
    pool = bytearray()
    base = 8
    data_at = base
    pool += pixels
    packed = []
    for tag, ftype, values in fields:
        if values == ["@data"]:
            values = [data_at]
        if ftype == SHORT:
            raw = b"".join(struct.pack("<H", v) for v in values)
        elif ftype == LONG:
            raw = b"".join(struct.pack("<I", v) for v in values)
        elif ftype == RATIONAL:
            raw = b"".join(struct.pack("<II", n, d) for n, d in values)
        else:
            raw = bytes(values)
        if len(raw) <= 4:
            value = raw.ljust(4, b"\0")
        else:
            at = base + len(pool)
            pool += raw
            if len(pool) % 2:
                pool += b"\0"
            value = struct.pack("<I", at)
        packed.append(struct.pack("<HHI", tag, ftype, len(values)) + value)
    ifd_at = base + len(pool)
    out = bytearray(b"II*\0" + struct.pack("<I", ifd_at))
    out += pool
    out += struct.pack("<H", len(packed))
    for p in packed:
        out += p
    out += struct.pack("<I", 0)
    return bytes(out)


# --- PNG ---------------------------------------------------------------------


def chunk(kind, payload):
    body = kind + payload
    return struct.pack(">I", len(payload)) + body + struct.pack(
        ">I", zlib.crc32(body) & 0xFFFFFFFF)


def chrm(white, primaries):
    vals = [white] + primaries
    return b"".join(struct.pack(">II", int(round(x * 100000)),
                                int(round(y * 100000))) for x, y in vals)


def png(extra):
    """A 1x1 RGB 8-bit PNG with @p extra chunks before IDAT."""
    ihdr = struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0)
    idat = zlib.compress(b"\0" + bytes([200, 100, 50]), 9)
    out = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr)
    for kind, payload in extra:
        out += chunk(kind, payload)
    return out + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def iccp(profile):
    return b"icc\0\0" + zlib.compress(profile, 9)


GAMA = struct.pack(">I", 45455)
# gAMA is the gamma x 100000, and a gamma from 0.01 to 100 is what a transform
# applies: 1000 to 10000000, each end kept, one past it left out. The range is
# symmetric under the reciprocal, so these hold whichever exponent gAMA names.
# gAMA is the encoding exponent, so "low" and "high" name the chunk's value:
# gAMA 1000 is a decoding gamma of 100, and 10000000 one of 0.01.
GAMA_LOW, GAMA_TOO_LOW = struct.pack(">I", 1000), struct.pack(">I", 999)
GAMA_HIGH, GAMA_TOO_HIGH = (struct.pack(">I", 10000000),
                            struct.pack(">I", 10000001))

# --- BMP ---------------------------------------------------------------------


def fxpt2dot30(v):
    return int(round(v * (1 << 30)))


def bmp(cs_type, primaries=None, profile=None, gamma=int(2.2 * 65536)):
    """A 1x1 24-bit BMP with a BITMAPV5HEADER.

    cs_type 0 is LCS_CALIBRATED_RGB, whose endpoints are @p primaries as xyY
    triples summing to one and whose gammas are @p gamma, 16.16 fixed point
    (2.2 unless given); 'MBED' is PROFILE_EMBEDDED, with @p profile after the
    pixels."""
    pixels = bytes([50, 100, 200, 0])  # BGR, row padded to four bytes
    header_size = 124
    pixel_at = 14 + header_size
    profile_at = header_size + len(pixels)  # from the DIB header
    endpoints = b""
    if primaries is not None:
        for x, y in primaries:
            endpoints += struct.pack("<iii", fxpt2dot30(x), fxpt2dot30(y),
                                     fxpt2dot30(1.0 - x - y))
    else:
        endpoints = bytes(36)
    gamma = struct.pack("<III", *([gamma] * 3))
    dib = struct.pack("<IiiHHIIiiII", header_size, 1, 1, 1, 24, 0,
                      len(pixels), 2835, 2835, 0, 0)
    dib += struct.pack("<IIII", 0, 0, 0, 0)  # masks
    dib += struct.pack("<I", cs_type) + endpoints + gamma
    dib += struct.pack("<IIII", 4,  # LCS_GM_IMAGES
                       profile_at if profile else 0,
                       len(profile) if profile else 0, 0)
    assert len(dib) == header_size
    body = dib + pixels + (profile or b"")
    size = 14 + len(body)
    return b"BM" + struct.pack("<IHHI", size, 0, 0, pixel_at) + body


LCS_CALIBRATED_RGB = 0
PROFILE_EMBEDDED = struct.unpack(">I", b"MBED")[0]

# --- JPEG and WebP -----------------------------------------------------------


def jpeg_with_profile(profile):
    """jpeg_300dpi_8x8.jpg with a one-segment APP2 ICC_PROFILE after APP0."""
    base = read("png/jpeg_300dpi_8x8.jpg")
    assert base[:4] == b"\xff\xd8\xff\xe0"
    app0_len = struct.unpack(">H", base[4:6])[0]
    cut = 4 + app0_len
    payload = b"ICC_PROFILE\0" + bytes([1, 1]) + profile
    app2 = b"\xff\xe2" + struct.pack(">H", 2 + len(payload)) + payload
    return base[:cut] + app2 + base[cut:]


def webp_with_profile(profile):
    """simple_lossless.webp in the extended form, with an ICCP chunk."""
    base = read("webp/simple_lossless.webp")
    assert base[:4] == b"RIFF" and base[8:16] == b"WEBPVP8L"
    vp8l = base[12:]
    bits = struct.unpack("<I", vp8l[9:13])[0]
    width = (bits & 0x3FFF) + 1
    height = ((bits >> 14) & 0x3FFF) + 1

    def riff_chunk(kind, payload):
        out = kind + struct.pack("<I", len(payload)) + payload
        return out + (b"\0" if len(payload) % 2 else b"")

    flags = 0x20  # ICC profile present
    vp8x = struct.pack("<I", flags) + (width - 1).to_bytes(3, "little") + \
        (height - 1).to_bytes(3, "little")
    body = b"WEBP" + riff_chunk(b"VP8X", vp8x) + riff_chunk(b"ICCP", profile) \
        + vp8l
    return b"RIFF" + struct.pack("<I", len(body)) + body


def main():
    files = {
        # TIFF: WhitePoint (318), PrimaryChromaticities (319), ICC (34675).
        "tiff_control.tif": tiff(D65, ADOBE, GOOD_ICC),
        "tiff_white_y0.tif": tiff(WHITE_Y0, ADOBE),
        "tiff_primaries_y0.tif": tiff(D65, RED_Y0),
        "tiff_primaries_on_a_line.tif": tiff(D65, LINE),
        # With no WhitePoint the primaries are judged on their own.
        "tiff_primaries_y0_no_white.tif": tiff(None, RED_Y0),
        "tiff_white_on_an_edge.tif": tiff(WHITE_ON_EDGE, ADOBE),
        "tiff_icc_not_a_profile.tif": tiff(None, None, JUNK_ICC),
        "tiff_icc_zero_red.tif": tiff(None, None, ZERO_RED_ICC),
        # PNG: cHRM and iCCP; gAMA beside them is what is left.
        "png_control_chrm.png": png([(b"gAMA", GAMA),
                                     (b"cHRM", chrm(D65, ADOBE))]),
        "png_control_iccp.png": png([(b"iCCP", iccp(GOOD_ICC))]),
        "png_chrm_white_y0.png": png([(b"gAMA", GAMA),
                                      (b"cHRM", chrm(WHITE_Y0, ADOBE))]),
        "png_chrm_on_a_line.png": png([(b"gAMA", GAMA),
                                       (b"cHRM", chrm(D65, LINE))]),
        "png_iccp_not_a_profile.png": png([(b"iCCP", iccp(JUNK_ICC)),
                                           (b"gAMA", GAMA)]),
        "png_iccp_zero_red.png": png([(b"iCCP", iccp(ZERO_RED_ICC)),
                                        (b"gAMA", GAMA)]),
        "png_iccp_cut_short.png": png([(b"iCCP", iccp(CUT_ICC)),
                                       (b"gAMA", GAMA)]),
        # PNG gAMA at each end of the range a transform applies, and one past.
        "png_control_gama_low.png": png([(b"gAMA", GAMA_LOW),
                                         (b"cHRM", chrm(D65, ADOBE))]),
        "png_control_gama_high.png": png([(b"gAMA", GAMA_HIGH),
                                          (b"cHRM", chrm(D65, ADOBE))]),
        "png_gama_too_low.png": png([(b"gAMA", GAMA_TOO_LOW),
                                     (b"cHRM", chrm(D65, ADOBE))]),
        "png_gama_too_high.png": png([(b"gAMA", GAMA_TOO_HIGH),
                                      (b"cHRM", chrm(D65, ADOBE))]),
        # BMP: V5 calibrated endpoints and an embedded profile.
        "bmp_control_endpoints.bmp": bmp(LCS_CALIBRATED_RGB, ADOBE),
        "bmp_control_profile.bmp": bmp(PROFILE_EMBEDDED, profile=GOOD_ICC),
        "bmp_endpoints_y0.bmp": bmp(LCS_CALIBRATED_RGB, RED_Y0),
        "bmp_endpoints_on_a_line.bmp": bmp(LCS_CALIBRATED_RGB, LINE),
        "bmp_profile_not_a_profile.bmp": bmp(PROFILE_EMBEDDED,
                                             profile=JUNK_ICC),
        # The gamma at each end of 0.01 to 100 in 16.16, and one step past:
        # 0.01 is not a 16.16 value, so the low end is 656 (0.010010) and
        # past it 655 (0.009995).
        "bmp_control_gamma_low.bmp": bmp(LCS_CALIBRATED_RGB, ADOBE,
                                         gamma=656),
        "bmp_control_gamma_high.bmp": bmp(LCS_CALIBRATED_RGB, ADOBE,
                                          gamma=100 * 65536),
        "bmp_gamma_too_low.bmp": bmp(LCS_CALIBRATED_RGB, ADOBE, gamma=655),
        "bmp_gamma_too_high.bmp": bmp(LCS_CALIBRATED_RGB, ADOBE,
                                      gamma=100 * 65536 + 1),
        # JPEG APP2 and WebP ICCP.
        "jpeg_control_profile.jpg": jpeg_with_profile(GOOD_ICC),
        "jpeg_profile_not_a_profile.jpg": jpeg_with_profile(JUNK_ICC),
        "jpeg_profile_zero_red.jpg": jpeg_with_profile(ZERO_RED_ICC),
        "webp_control_profile.webp": webp_with_profile(GOOD_ICC),
        "webp_profile_not_a_profile.webp": webp_with_profile(JUNK_ICC),
    }
    for name, data in sorted(files.items()):
        write(name, data)


if __name__ == "__main__":
    main()
