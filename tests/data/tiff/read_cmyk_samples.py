#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
"""
Print what Pillow holds a CMYK image as: its mode, its size, and every
sample as hex, row by row, four a pixel, in Pillow's own convention (0 is no
ink, full scale a solid; Pillow reads an Adobe JPEG's stored samples as their
complement to hold it that way).

Usage: read_cmyk_samples.py <file>

Prints one line, "<mode> <width> <height> <hex>", and exits 0; exits 1 when
Pillow does not read the file as CMYK.
"""

import sys

from PIL import Image


def main(argv):
    if len(argv) != 2:
        sys.stderr.write(__doc__)
        return 2
    im = Image.open(argv[1])
    im.load()
    if im.mode != "CMYK":
        print("%s %d %d -" % (im.mode, im.size[0], im.size[1]))
        return 1
    print("%s %d %d %s" % (im.mode, im.size[0], im.size[1],
                           im.tobytes().hex()))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
