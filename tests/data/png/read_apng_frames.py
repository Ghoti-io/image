#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""
Print what Pillow composes each frame of an animated PNG to: one line per
frame, "<index> <mode> <width> <height> <hex>", the frame converted to RGBA
and its samples as hex, row by row.

Usage: read_apng_frames.py <file>

Exits 0 when Pillow read every frame, 1 otherwise.
"""

import sys

from PIL import Image


def main(argv):
    if len(argv) != 2:
        sys.stderr.write(__doc__)
        return 2
    im = Image.open(argv[1])
    for k in range(getattr(im, "n_frames", 1)):
        im.seek(k)
        frame = im.convert("RGBA")
        print("%d %s %d %d %s" % (k, im.mode, frame.size[0], frame.size[1],
                                  frame.tobytes().hex()))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
