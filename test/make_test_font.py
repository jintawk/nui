"""make_test_font.py <out.ttf> [long|style] - the test font fixtures/nuitest.ttf, family "nui test". Stdlib only;
the same bytes every run.

long and style make fixtures/nuilong.ttf and fixtures/nuistyle.ttf: the same outlines, but only for "?", "A" and
"H", under the names in VARIANTS below: one family name of more than 31 characters, and one font whose family,
full name, typographic family and style, and named instances (it is a variable font) all differ.

Every outline here is computed by this script: rectangles whose corners lie on a 1/16 em grid (64 of 1024
units). At 16, 32 and 48 px every edge is a pixel edge, so any rasteriser that measures or samples coverage
gives each texel 0 or full, and a test can say what a page holds without another rasteriser. There are no
instructions, no curves, and no two contours of a glyph touch or overlap.

The glyph of character i of nui's page set (0 to 198, page_set() below), in grid units, y up, 0 = baseline:

    x0 = i % 3 - 1       left bearing, -1 to 1      w = 4 + i % 5       ink width
    top = 10 + i % 3     ink top                    bottom = -(i % 4)   ink bottom
    an L      column x0 from bottom to top, and row `bottom` from x0 to x0 + w
    blocks    for each bit b set in i: columns x0 + 2 to x0 + w, row bottom + 2 + b (adjacent bits join)
    advance = x0 + w + 1 + i % 2

U+2122 is left out of the font on purpose (a character the font does not have). The space and U+00A0 have an
advance of 4 and no ink. Glyph 0 (.notdef) is a full 6 x 10 box. Ascent 13, descent 4 (grid units).
"""
import struct
import sys

U = 64                     # units per grid step; 16 steps = 1 em
FAMILY = 'nui test'
MISSING = 0x2122


def page_set():
    """the 199 characters of a font page, in page order (font.cpp's charset)"""
    return (list(range(0x21, 0x7F)) + list(range(0xA1, 0x100)) +
            [0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x20AC, 0x2122])


def shape(i):
    """-> (contours in grid units, clockwise as TrueType fills them; advance)"""
    x0, w, top, bottom = i % 3 - 1, 4 + i % 5, 10 + i % 3, -(i % 4)
    x1 = x0 + w
    out = [[(x0, bottom), (x0, top), (x0 + 1, top), (x0 + 1, bottom + 1), (x1, bottom + 1), (x1, bottom)]]
    b = 0
    while b < 8:
        if not i >> b & 1:
            b += 1
            continue
        e = b
        while e < 8 and i >> e & 1:
            e += 1
        lo, hi = bottom + 2 + b, bottom + 2 + e
        out.append([(x0 + 2, lo), (x0 + 2, hi), (x1, hi), (x1, lo)])
        b = e
    return out, x1 + 1 + i % 2


def glyf(contours):
    if not contours:
        return b'', (0, 0, 0, 0), 0
    pts = [(x * U, y * U) for c in contours for x, y in c]
    box = (min(p[0] for p in pts), min(p[1] for p in pts), max(p[0] for p in pts), max(p[1] for p in pts))
    ends, n = [], 0
    for c in contours:
        n += len(c)
        ends.append(n - 1)
    d = struct.pack('>h4h', len(contours), *box)
    d += struct.pack('>%dH' % len(ends), *ends) + struct.pack('>H', 0)        # no instructions
    d += b'\x01' * n                                                          # on the curve, 16-bit deltas
    for k in (0, 1):
        last = 0
        for p in pts:
            d += struct.pack('>h', p[k] - last)
            last = p[k]
    return d + b'\0' * (-len(d) % 4), box, n


def cmap(chars):
    """format 4, Windows Unicode BMP. chars = {code point: glyph id}"""
    segs = []
    for c in sorted(chars):
        if segs and c == segs[-1][1] + 1 and chars[c] - c == segs[-1][2]:
            segs[-1][1] = c
        else:
            segs.append([c, c, chars[c] - c])
    segs.append([0xFFFF, 0xFFFF, 1])
    n, p, e = len(segs), 1, 0
    while p * 2 <= n:
        p, e = p * 2, e + 1
    sub = struct.pack('>4H', n * 2, p * 2, e, n * 2 - p * 2)
    sub += b''.join(struct.pack('>H', s[1]) for s in segs) + b'\0\0'
    sub += b''.join(struct.pack('>H', s[0]) for s in segs)
    sub += b''.join(struct.pack('>H', s[2] & 0xFFFF) for s in segs)
    sub += b'\0\0' * n
    sub = struct.pack('>3H', 4, len(sub) + 6, 0) + sub
    return struct.pack('>2H2HL', 0, 1, 3, 1, 12) + sub


LONG = 'nui test of a family name past thirty-one characters'
VARIANTS = {
    'long': ({1: LONG, 2: 'Regular', 3: 'nuilong 1', 4: LONG, 5: 'Version 1.0', 6: 'nuilong'}, ()),
    'style': ({1: 'nui style', 2: 'Regular', 3: 'nuistyle 1', 4: 'nui style Full', 5: 'Version 1.0', 6: 'nuistyle-PS',
               16: 'nui typo', 17: 'Odd', 256: 'Weight', 257: 'Plain', 258: 'Semi'}, ((257, 400), (258, 600))),
}


def variable(instances, glyphs):
    """fvar and gvar: one axis, wght 100-900, these named instances (name id, weight), and no outline that varies"""
    f = struct.pack('>8H', 1, 0, 16, 2, 1, 20, len(instances), 8)
    f += struct.pack('>4s3l2H', b'wght', 100 << 16, 400 << 16, 900 << 16, 0, 256)
    f += b''.join(struct.pack('>2Hl', n, 0, w << 16) for n, w in instances)
    end = 20 + 2 * (glyphs + 1)
    return f, struct.pack('>4HL2HL', 1, 0, 1, 0, end, glyphs, 0, end) + b'\0\0' * (glyphs + 1)


def name(strings=None):
    strings = strings or {0: 'Made by make_test_font.py.', 1: FAMILY, 2: 'Regular', 3: 'nui test 1',
                          4: FAMILY, 5: 'Version 1.0', 6: 'nuitest'}
    recs, data = b'', b''
    for k in sorted(strings):
        s = strings[k].encode('utf-16-be')
        recs += struct.pack('>6H', 3, 1, 0x409, k, len(s), len(data))
        data += s
    return struct.pack('>3H', 0, len(strings), 6 + len(recs)) + recs + data


def checksum(d):
    d += b'\0' * (-len(d) % 4)
    return sum(struct.unpack('>%dL' % (len(d) // 4), d)) & 0xFFFFFFFF


def build(variant=None):
    strings, instances = VARIANTS[variant] if variant else (None, ())
    box10 = [[(1, 0), (1, 10), (7, 10), (7, 0)]]
    glyphs = [(box10, 8), ([], 4)]                       # .notdef, space
    chars = {0x20: 1, 0xA0: 1}
    for i, c in enumerate(page_set()):
        if c != MISSING and (not variant or chr(c) in '?AH'):
            chars[c] = len(glyphs)
            glyphs.append(shape(i))
    body, loca, hmtx = b'', [0], b''
    boxes, points, contours = [], 0, 0
    for cs, adv in glyphs:
        d, box, n = glyf(cs)
        body += d
        loca.append(len(body))
        hmtx += struct.pack('>Hh', adv * U, box[0])
        if cs:
            boxes.append(box + (adv * U,))
        points, contours = max(points, n), max(contours, len(cs))
    x0, y0 = min(b[0] for b in boxes), min(b[1] for b in boxes)
    x1, y1 = max(b[2] for b in boxes), max(b[3] for b in boxes)
    advs = [a * U for _, a in glyphs]
    asc, desc = 13 * U, 4 * U
    t = {
        'OS/2': struct.pack('>HhHHH11h10s4L4s3H3h2H2L2h3H', 4, sum(advs) // len(advs), 400, 5, 0,
                            512, 512, 0, 128, 512, 512, 0, 384, 64, 320, 0, b'\0' * 10, 3, 0, 0, 0, b'NONE', 0x40,
                            0x20, 0x20AC, asc, -desc, 0, asc, desc, 1, 0, 8 * U, 10 * U, 0, 0x20, 1),
        'cmap': cmap(chars),
        'glyf': body,
        'head': struct.pack('>4L2H2Q4h2H3h', 0x10000, 0x10000, 0, 0x5F0F3CF5, 0x000B, 1024, 3000000000, 3000000000,
                            x0, y0, x1, y1, 0, 8, 2, 1, 0),
        'hhea': struct.pack('>L3hH3h3h4hhH', 0x10000, asc, -desc, 0, max(advs), x0,
                            min(b[4] - b[2] for b in boxes), x1, 1, 0, 0, 0, 0, 0, 0, 0, len(glyphs)),
        'hmtx': hmtx,
        'loca': struct.pack('>%dL' % len(loca), *loca),
        'maxp': struct.pack('>L14H', 0x10000, len(glyphs), points, contours, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0),
        'name': name(strings),
        'post': struct.pack('>Ll2h5L', 0x30000, 0, -2 * U, U, 0, 0, 0, 0, 0),
    }
    if instances:
        t['fvar'], t['gvar'] = variable(instances, len(glyphs))
    n, p, e = len(t), 1, 0
    while p * 2 <= n:
        p, e = p * 2, e + 1
    out = struct.pack('>L4H', 0x10000, n, p * 16, e, n * 16 - p * 16)
    at, data, head_at = 12 + 16 * n, b'', 0
    for tag in sorted(t):
        d = t[tag]
        if tag == 'head':
            head_at = at + len(data)
        out += struct.pack('>4s3L', tag.encode(), checksum(d), at + len(data), len(d))
        data += d + b'\0' * (-len(d) % 4)
    font = out + data
    adj = (0xB1B0AFBA - checksum(font)) & 0xFFFFFFFF
    return font[:head_at + 8] + struct.pack('>L', adj) + font[head_at + 12:]


if __name__ == '__main__':
    font = build(sys.argv[2] if len(sys.argv) > 2 else None)
    with open(sys.argv[1], 'wb') as f:
        f.write(font)
    print('%s: %d bytes' % (sys.argv[1], len(font)))
