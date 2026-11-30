#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
import importlib.util
from pathlib import Path
import struct
import unittest

spec = importlib.util.spec_from_file_location('mknnf', Path(__file__).resolve().parents[2] / 'tools/mknnf.py')
font = importlib.util.module_from_spec(spec)
spec.loader.exec_module(font)
BDF = '''STARTFONT 2.1
CHARSET_REGISTRY "ISO10646"
CHARS 2
STARTCHAR question
ENCODING 63
DWIDTH 3 0
BBX 3 2 0 0
BITMAP
C0
40
ENDCHAR
STARTCHAR A
ENCODING 65
DWIDTH 3 0
BBX 3 2 0 0
BITMAP
40
E0
ENDCHAR
ENDFONT
'''


class ConvertTests(unittest.TestCase):
    def test_exact_pixels_sorted_index(self):
        data, clipped = font.convert(font.parse_bdf(BDF), 3, 2, 2)
        self.assertEqual(data[:8], b'NNF1\x01\x03\x02\x00')
        self.assertEqual(struct.unpack_from('<II', data, 8), (2, 63))
        self.assertEqual(data[24:], struct.pack('<II', 63, 65) + bytes([3, 0xc8, 3, 0x5c]))
        self.assertEqual(clipped, [])

    def test_crop_must_be_explicit(self):
        glyphs = font.parse_bdf(BDF)
        with self.assertRaises(font.FontError):
            font.convert(glyphs, 3, 1, 2)
        _, clipped = font.convert(glyphs, 3, 1, 2, clip=True)
        self.assertEqual(clipped, [63, 65])

    def test_subset_and_missing(self):
        data, _ = font.convert(font.parse_bdf(BDF), 3, 2, 2, chars='AAA')
        self.assertEqual(struct.unpack_from('<I', data, 8)[0], 2)
        with self.assertRaises(font.FontError):
            font.convert(font.parse_bdf(BDF), chars='\u4e2d')

    def test_bad_bdf(self):
        for value in [BDF.replace('CHARS 2', 'CHARS 3'), BDF.replace('ISO10646', 'BIG5'),
                      BDF.replace('ENCODING 65', 'ENCODING 63'), BDF.replace('E0', 'GG'),
                      BDF.replace('E0\n', ''), BDF.replace('ENDFONT', ''),
                      BDF.replace('DWIDTH 3 0', 'DWIDTH 3 1')]:
            with self.subTest(value=value), self.assertRaises(font.FontError):
                font.parse_bdf(value)

    def test_baseline_and_bit_packing_across_rows(self):
        glyphs = font.parse_bdf(BDF)
        glyphs[65]['box'] = (3, 2, 1, -1)
        data, _ = font.convert(glyphs, 4, 3, 2)
        self.assertEqual(data[-3:], bytes([3, 0x02, 0x70]))


if __name__ == '__main__':
    unittest.main()
