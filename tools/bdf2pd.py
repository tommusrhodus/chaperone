#!/usr/bin/env python3
"""Converts a BDF bitmap font to a Playdate font: a .fnt file and its
-table-W-H.png. Chaperone Mono (fonts/) was made with

    python3 tools/bdf2pd.py ter-u18b.bdf fonts chaperone-mono-18b

from ter-u18b.bdf in Terminus Font 4.49.1 (SIL OFL 1.1, fonts/OFL.txt).

It keeps the characters an agent's screen tends to use (ASCII, Latin-1,
Latin Extended-A, punctuation, arrows, box drawing, blocks, shapes and
dingbats) that the font has, and trims the cell to the ink of the ASCII
glyphs. It prints the ascent: main.c's MONO_ASCENT.
"""
import struct
import sys
import zlib

RANGES = [(0x20, 0x7E), (0xA0, 0x17F), (0x2010, 0x2027), (0x2030, 0x203A), (0x2190, 0x21FF),
          (0x23BF, 0x23BF), (0x23F5, 0x23FA), (0x2500, 0x259F), (0x25A0, 0x25FF), (0x2700, 0x27BF)]


def parse_bdf(path):
    glyphs, cur, in_bitmap = {}, None, False
    with open(path, encoding='latin-1') as f:
        for line in f:
            parts = line.split()
            if not parts:
                continue
            key = parts[0]
            if in_bitmap:
                if key == 'ENDCHAR':
                    in_bitmap = False
                    if cur['enc'] >= 0:
                        glyphs[cur['enc']] = cur
                else:
                    cur['rows'].append((int(key, 16), len(key) // 2))
            elif key == 'STARTCHAR':
                cur = {'rows': [], 'enc': -1, 'dw': 0, 'bbx': (0, 0, 0, 0)}
            elif key == 'ENCODING' and cur is not None:
                cur['enc'] = int(parts[1])
            elif key == 'DWIDTH' and cur is not None:
                cur['dw'] = int(parts[1])
            elif key == 'BBX' and cur is not None:
                cur['bbx'] = tuple(int(x) for x in parts[1:5])
            elif key == 'BITMAP':
                in_bitmap = True
    return glyphs


def pixels(g, ascent):
    """(x, y) of each inked pixel, y down from a cell top `ascent` above the baseline."""
    w, h, xo, yo = g['bbx']
    top = ascent - (h + yo)
    for r, (bits, nbytes) in enumerate(g['rows']):
        for c in range(w):
            if bits & (1 << (nbytes * 8 - 1 - c)):
                yield xo + c, top + r


def write_png(path, width, height, ink):
    """8-bit grey + alpha: inked pixels black, the rest clear."""
    raw = bytearray()
    for y in range(height):
        raw.append(0)
        for x in range(width):
            raw += b'\x00\xff' if (x, y) in ink else b'\x00\x00'

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 4, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b''))


def convert(bdf, outdir, name):
    glyphs = parse_bdf(bdf)
    ascii_ = [glyphs[c] for c in range(0x21, 0x7F) if c in glyphs]
    ys = [y for g in ascii_ for x, y in pixels(g, 100)]
    ascent, descent = 100 - min(ys), max(ys) - 100 + 1
    cw, ch = max(g['dw'] for g in ascii_), ascent + descent
    chars = sorted({c for lo, hi in RANGES for c in range(lo, hi + 1) if c in glyphs})
    cols = 16
    ink, lines = set(), []
    for i, c in enumerate(chars):
        ox, oy = (i % cols) * cw, (i // cols) * ch
        for x, y in pixels(glyphs[c], ascent):
            if 0 <= x < cw and 0 <= y < ch:
                ink.add((ox + x, oy + y))
        lines.append('%s\t%d' % ('space' if c == 0x20 else chr(c), glyphs[c]['dw']))
    write_png('%s/%s-table-%d-%d.png' % (outdir, name, cw, ch), cols * cw, (len(chars) + cols - 1) // cols * ch, ink)
    with open('%s/%s.fnt' % (outdir, name), 'w', encoding='utf-8') as f:
        f.write('tracking=0\n' + '\n'.join(lines) + '\n')
    print('%s: %d glyphs, cell %dx%d, ascent %d' % (name, len(chars), cw, ch, ascent))


if __name__ == '__main__':
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    convert(sys.argv[1], sys.argv[2], sys.argv[3])
