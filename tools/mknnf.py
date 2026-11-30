#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert Unicode BDF bitmaps into the small, seekable NNF1 font format.

Example (WenQuanYi Bitmap Song 9pt is the nominal 12-pixel strike):
  python3 tools/mknnf.py wenquanyi_9pt.bdf wqy12.nnf --width 12 --height 12 --baseline 10 --clip
  ... --text 'Hello 123'   # only these characters, plus fallback

BBX offsets are placed relative to the chosen baseline. Oversized glyphs
are rejected unless --clip is explicit; no resampling or font substitution.
Only Python's standard library is required.
"""
import argparse
import gzip
from pathlib import Path
import struct
import sys

HEADER = struct.Struct('<4sBBBBIIII')


class FontError(ValueError):
    pass


def scalar(cp):
    return 0 <= cp <= 0x10ffff and not 0xd800 <= cp <= 0xdfff


def parse_bdf(text):
    glyphs, glyph, bitmap = {}, None, False
    ended, started, count, segments, registry = False, False, None, 0, None
    for line in text.splitlines():
        fields = line.split()
        if not fields:
            continue
        key = fields[0]
        if key == 'STARTFONT':
            if started:
                raise FontError('duplicate STARTFONT')
            started = True
        elif key == 'CHARSET_REGISTRY':
            registry = ' '.join(fields[1:]).strip('"')
        elif key == 'CHARS':
            count = int(fields[1])
        elif key == 'STARTCHAR':
            if glyph is not None:
                raise FontError('nested STARTCHAR')
            glyph = {'rows': []}
            bitmap = False
        elif key == 'ENDCHAR':
            if glyph is None or any(k not in glyph for k in ('encoding', 'box', 'advance')):
                raise FontError('incomplete glyph')
            cp = glyph['encoding']
            if len(glyph['rows']) != glyph['box'][1]:
                raise FontError('wrong bitmap row count')
            if cp >= 0:
                if not scalar(cp) or cp in glyphs:
                    raise FontError('invalid or duplicate Unicode encoding')
                glyphs[cp] = glyph
            glyph = None
            bitmap = False
            segments += 1
        elif key == 'ENDFONT':
            ended = True
        elif glyph is not None:
            if key == 'ENCODING':
                cp = int(fields[1])
                glyph['encoding'] = int(fields[2]) if cp == -1 and len(fields) == 3 else cp
            elif key == 'DWIDTH':
                if len(fields) != 3 or int(fields[2]):
                    raise FontError('only horizontal DWIDTH is supported')
                glyph['advance'] = int(fields[1])
            elif key == 'BBX':
                box = tuple(map(int, fields[1:]))
                if len(box) != 4 or not 0 <= box[0] <= 256 or not 0 <= box[1] <= 256:
                    raise FontError('bad BBX')
                glyph['box'] = box
            elif key == 'BITMAP':
                if 'box' not in glyph:
                    raise FontError('BBX must precede BITMAP')
                bitmap = True
            elif bitmap and key != 'COMMENT':
                width = glyph['box'][0]
                digits = ((width + 7) // 8) * 2
                if len(fields) != 1 or len(line.strip()) != digits or any(c not in '0123456789abcdefABCDEF' for c in key):
                    raise FontError('bad bitmap row')
                glyph['rows'].append(int(key, 16))
    if not started or not ended or glyph is not None or count != segments or not glyphs:
        raise FontError('incomplete BDF or wrong CHARS count')
    if registry != 'ISO10646':
        raise FontError('BDF must use the ISO10646 Unicode registry')
    return glyphs


def convert(glyphs, width=12, height=12, baseline=10, chars=None, fallback=ord('?'), clip=False):
    if not 1 <= width <= 32 or not 1 <= height <= 32 or not scalar(fallback):
        raise FontError('cell must be 1..32 pixels and fallback a Unicode scalar')
    chosen = set(glyphs) if chars is None else {ord(c) for c in chars}
    chosen.add(fallback)
    missing = chosen - glyphs.keys()
    if missing:
        raise FontError('missing glyphs: ' + ', '.join(f'U+{cp:04X}' for cp in sorted(missing)[:12]))
    codes, records, clipped = sorted(chosen), bytearray(), []
    for cp in codes:
        g = glyphs[cp]
        bw, bh, bx, by = g['box']
        if not 0 <= g['advance'] <= 255:
            raise FontError(f'U+{cp:04X}: advance must fit one byte')
        bits = bytearray((width * height + 7) // 8)
        padded_width = ((bw + 7) // 8) * 8
        cropped = False
        for row, value in enumerate(g['rows']):
            for col in range(bw):
                if not (value >> (padded_width - 1 - col) & 1):
                    continue
                x, y = bx + col, baseline - by - bh + row
                if not (0 <= x < width and 0 <= y < height):
                    cropped = True
                    continue
                bit = y * width + x
                bits[bit // 8] |= 1 << (7 - bit % 8)
        if cropped:
            if not clip:
                raise FontError(f'U+{cp:04X}: ink outside cell; use a larger cell or --clip')
            clipped.append(cp)
        records.append(g['advance'])
        records.extend(bits)
    head = HEADER.pack(b'NNF1', 1, width, height, 0, len(codes), fallback, 0, 0)
    index = b''.join(struct.pack('<I', cp) for cp in codes)
    return head + index + records, clipped


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('source', type=Path)
    p.add_argument('output', type=Path)
    p.add_argument('--width', type=int, default=12)
    p.add_argument('--height', type=int, default=12)
    p.add_argument('--baseline', type=int, default=10)
    p.add_argument('--text', help='only these Unicode characters, plus fallback')
    p.add_argument('--text-file', type=Path, help='UTF-8 character list; CR/LF are ignored')
    p.add_argument('--fallback', default='?')
    p.add_argument('--clip', action='store_true')
    args = p.parse_args()
    try:
        if len(args.fallback) != 1 or (args.text is not None and args.text_file):
            raise FontError('choose one character list and a single fallback character')
        chars = args.text
        if args.text_file:
            chars = args.text_file.read_text(encoding='utf-8').replace('\r', '').replace('\n', '')
        data = args.source.read_bytes()
        if data[:2] == b'\x1f\x8b':
            data = gzip.decompress(data)
        glyphs = parse_bdf(data.decode('ascii'))
        result, clipped = convert(glyphs, args.width, args.height, args.baseline, chars, ord(args.fallback), args.clip)
        args.output.write_bytes(result)
        print(f'{args.output}: {len(result)} bytes, {HEADER.unpack_from(result)[5]} glyphs, '
              f'{args.width}x{args.height}, {(args.width * args.height + 7) // 8} bitmap bytes/glyph, '
              f'{len(clipped)} clipped glyphs')
    except (OSError, ValueError, IndexError, struct.error) as e:
        print(f'mknnf: {e}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
