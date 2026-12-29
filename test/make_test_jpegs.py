#!/usr/bin/env python3
"""make_test_jpegs.py <out dir> - the JPEG fixtures prog.jpg and base.jpg of test_build's jpeg check.

One 64 x 64 picture drawn here, a checker of 20 px cells in two colour ramps, saved twice. prog.jpg is
progressive: most of its scans hold one component, and their last blocks are what the check is about.
They take few bits, so a decoder that stops at the marker after a scan loses several of them, and the
bottom right corner comes out wrong. base.jpg is baseline.

Needs Pillow. Another version of Pillow or of its JPEG library may write other bytes, so the files in
fixtures/ are the ones the hashes in test_build.cpp belong to. New files need new hashes, taken from a
decoder other than the one under test, and prog.jpg must still decode wrongly with stb_image 2.34 as released.
"""
import os
import sys

from PIL import Image

W = H = 64
CELL = 20


def pixel(x, y):
    if (x // CELL + y // CELL) % 2:
        return (x * 4, y * 4, 128)
    return (250 - x * 3, 90, y * 4 + 20)


def main(out):
    im = Image.new('RGB', (W, H))
    im.putdata([pixel(x, y) for y in range(H) for x in range(W)])
    for name, progressive in (('prog.jpg', True), ('base.jpg', False)):
        path = os.path.join(out, name)
        im.save(path, 'JPEG', quality=60, subsampling=2, progressive=progressive, optimize=True)
        print('%s: %d x %d, %d bytes' % (name, W, H, os.path.getsize(path)))


if __name__ == '__main__':
    main(sys.argv[1])
