#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/mkslide.py: charts from JSON and from a .NET BinaryFormatter stream
built here the way the game writes its trackdata.tmb, the .nns layout bin/slide.c
reads, and the checks on both (run by `make host-test`)."""
import importlib.util
import json
import struct
import tempfile
import unittest
from pathlib import Path

spec = importlib.util.spec_from_file_location('mkslide', Path(__file__).resolve().parents[2] / 'tools/mkslide.py')
mk = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mk)


def lps(s):
    b = s.encode()
    out = bytearray()
    n = len(b)
    while True:
        out.append((n & 0x7f) | (0x80 if n > 0x7f else 0))
        n >>= 7
        if not n:
            break
    return bytes(out) + b


def i32(v):
    return struct.pack('<i', v)


def saved_level(notes, tempo, endpoint, spacing):
    """A SavedLevel as the game stores it: the class, its List<float[]> by
    reference, the list's spare-room array with a null, each note a float[]."""
    lst = 'System.Collections.Generic.List`1[[System.Single[], mscorlib]]'
    out = bytearray(b'\x00' + i32(1) + i32(-1) + i32(1) + i32(0))
    out += b'\x0c' + i32(2) + lps('Assembly-CSharp')
    out += b'\x05' + i32(1) + lps('SavedLevel') + i32(4)
    for m in ('savedleveldata', 'tempo', 'endpoint', 'savednotespacing'):
        out += lps(m)
    out += bytes([3, 0, 0, 0]) + lps(lst) + bytes([11, 11, 8]) + i32(2)
    out += b'\x09' + i32(3) + struct.pack('<ffi', tempo, endpoint, spacing)
    out += b'\x04' + i32(3) + lps(lst) + i32(3) + lps('_items') + lps('_size') + lps('_version')
    out += bytes([5, 0, 0]) + bytes([8, 8])
    out += b'\x09' + i32(4) + i32(len(notes)) + i32(7)
    out += b'\x07' + i32(4) + b'\x00' + i32(1) + i32(len(notes) + 2) + bytes([7, 11])
    for k in range(len(notes)):
        out += b'\x09' + i32(10 + k)
    out += b'\x0d\x02'                                # two nulls of spare room
    for k, n in enumerate(notes):
        out += b'\x0f' + i32(10 + k) + i32(5) + b'\x0b' + struct.pack('<5f', *n)
    return bytes(out + b'\x0b')


def metadata(short):
    out = bytearray(b'\x00' + i32(1) + i32(-1) + i32(1) + i32(0))
    out += b'\x0c' + i32(2) + lps('Assembly-CSharp')
    out += b'\x05' + i32(1) + lps('SavedLevelMetadata') + i32(2) + lps('trackname_short') + lps('year')
    out += bytes([1, 0, 8]) + i32(2)
    out += b'\x06' + i32(5) + lps(short) + i32(1999)
    return bytes(out + b'\x0b')


NOTES = [[0, 2, 0, 0, 0], [3, 1, 0, 165, 165], [6, 1, -96.25, 0, -96.25]]


class Convert(unittest.TestCase):
    def test_json(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'song.tmb'
            p.write_text(json.dumps({'notes': NOTES, 'tempo': 120, 'endpoint': 8, 'savednotespacing': 240,
                                     'name': 'Long Name', 'shortName': 'Café Song', 'author': '\u9ec4 Some Band',
                                     'difficulty': 7, 'year': '1808'}))
            data, info = mk.convert(mk.load_chart(d))
        h = mk.read_nns(data)
        self.assertEqual(h['title'], 'Cafe Song')
        self.assertEqual((h['artist'], h['difficulty'], h['year'], h['version']), ('Some Band', 7, 1808, 2))
        self.assertEqual(h['length'], 4000)
        self.assertEqual(h['tempo'], 120)
        self.assertEqual(h['px_per_10s'], 600)            # 240 / 8 px a beat, 2 beats a second
        self.assertEqual(h['notes'], [(0, 1000, 0, 0), (1500, 500, 0, 192), (3000, 500, -112, -112)])
        self.assertEqual(data[:4], b'NNSL')
        self.assertEqual(len(data), 80 + 3 * 12)
        # A version 1 file (no artist, difficulty or year) still reads.
        v1 = data[:4] + bytes([1, 48]) + data[6:48] + data[80:]
        self.assertEqual(mk.read_nns(v1)['notes'], h['notes'])
        self.assertEqual(mk.read_nns(v1)['difficulty'], 0)
        self.assertEqual(info['most'], 3)

    def test_short_v1_files(self):
        for count in (1, 2):
            v2, _ = mk.convert({'notes': NOTES[:count], 'tempo': 120, 'endpoint': 8,
                                'spacing': 240, 'title': 'Short'})
            v1 = v2[:4] + bytes([1, 48]) + v2[6:48] + v2[80:]
            self.assertEqual(len(v1), 48 + 12 * count)
            self.assertEqual(mk.read_nns(v1)['notes'], mk.read_nns(v2)['notes'])

    def test_default_scroll_speed_density(self):
        chart = {'notes': [[i * .16, .10, 0, 0] for i in range(36)], 'tempo': 120,
                 'endpoint': 6, 'spacing': 400, 'title': 'Dense'}
        data, info = mk.convert(chart)
        self.assertEqual(mk.notes_in_window(mk.read_nns(data)['notes'], 960, 100), 19)
        self.assertEqual(info['most'], 31)
        self.assertGreater(info['most'], mk.WINDOW)

    def test_binary_formatter(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'trackdata.tmb').write_bytes(saved_level(NOTES, 120.0, 8.0, 240))
            (Path(d) / 'metadata_en.tmb').write_bytes(metadata('Short'))
            chart = mk.load_chart(d)
        self.assertEqual(chart['title'], 'Short')
        self.assertEqual([list(n) for n in chart['notes']], NOTES)     # the spare room is gone
        self.assertEqual((chart['tempo'], chart['endpoint'], chart['spacing']), (120.0, 8.0, 240))
        h = mk.read_nns(mk.convert(chart)[0])
        self.assertEqual(h['notes'][1], (1500, 500, 0, 192))

    def test_clamp_and_order(self):
        chart = {'notes': [[4, 1, 400, 0, 400], [0, 1, -400, 0, -400], [2, 0, 0, 0, 0]], 'tempo': 60,
                 'endpoint': 0, 'spacing': 120, 'title': 'x'}
        data, info = mk.convert(chart)
        h = mk.read_nns(data)
        self.assertEqual(h['notes'], [(0, 1000, -256, -256), (4000, 1000, 256, 256)])   # sorted, empty one gone
        self.assertEqual(info['clamped'], 4)
        self.assertEqual(h['length'], 5000)

    def test_bad_input(self):
        with self.assertRaises(ValueError):
            mk.convert({'notes': NOTES, 'tempo': 0, 'endpoint': 0, 'spacing': 120, 'title': 'x'})
        with self.assertRaises(ValueError):
            mk.convert({'notes': [], 'tempo': 120, 'endpoint': 0, 'spacing': 120, 'title': 'x'})
        with self.assertRaises(ValueError):
            mk.nrbf(saved_level(NOTES, 120.0, 8.0, 240)[:-40])                    # cut short
        good = mk.convert({'notes': NOTES, 'tempo': 120, 'endpoint': 0, 'spacing': 120, 'title': 'x'})[0]
        for bad in (good[:-1], b'XXXX' + good[4:], good[:4] + b'\x03' + good[5:], good[:72] + b'\x0b' + good[73:]):
            with self.assertRaises(ValueError):
                mk.read_nns(bad)

    def test_command_line(self):
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'My Track!'
            src.mkdir()
            (src / 'song.tmb').write_text(json.dumps({'notes': NOTES, 'tempo': 100, 'name': 'T'}))
            self.assertEqual(mk.main(['-d', str(Path(d) / 'out'), str(src)]), 0)
            out = Path(d) / 'out' / 'mytrack.nns'
            self.assertTrue(out.exists())
            self.assertEqual(mk.main(['info', str(out)]), 0)
            self.assertEqual(mk.main(['-o', str(Path(d) / 'x.nns'), str(Path(d) / 'missing')]), 1)
            # Two inputs with the same 8.3 name: the second gets its own file.
            for folder in ('3515924663', '3515924667'):
                (Path(d) / folder).mkdir()
                (Path(d) / folder / 'song.tmb').write_text(json.dumps({'notes': NOTES, 'tempo': 100, 'name': folder}))
            ids = [str(Path(d) / '3515924663'), str(Path(d) / '3515924667')]
            self.assertEqual(mk.main(['-d', str(Path(d) / 'ws')] + ids), 0)
            self.assertEqual(sorted(f.name for f in (Path(d) / 'ws').iterdir()), ['35159246.nns', '351592_1.nns'])
            self.assertEqual(mk.read_nns((Path(d) / 'ws' / '351592_1.nns').read_bytes())['title'], '3515924667')
            with self.assertRaises(SystemExit):                                     # -n names one chart
                mk.main(['-d', str(Path(d) / 'ws'), '-n', 'Same'] + ids)

    def test_separate_imports_preserve_existing_charts(self):
        with tempfile.TemporaryDirectory() as d:
            dest = Path(d) / 'out'
            dest.mkdir()
            existing = dest / 'SAME.NNS'
            existing.write_bytes(b'keep')
            src = Path(d) / 'same'
            src.mkdir()
            for n in range(2):
                (src / 'song.tmb').write_text(json.dumps({'notes': NOTES, 'tempo': 100, 'name': str(n)}))
                self.assertEqual(mk.main(['-d', str(dest), str(src)]), 0)
            self.assertEqual(existing.read_bytes(), b'keep')
            self.assertEqual(mk.read_nns((dest / 'same_1.nns').read_bytes())['title'], '0')
            self.assertEqual(mk.read_nns((dest / 'same_2.nns').read_bytes())['title'], '1')
            self.assertEqual(mk.short_name('中文.nns'), 'chart.nns')

    def test_index(self):
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'tracks'
            (src / 'longnamedtrack').mkdir(parents=True)
            (src / 'longnamedtrack' / 'trackdata.tmb').write_bytes(saved_level(NOTES, 120.0, 8.0, 240))
            (src / 'longnamedtrack' / 'metadata_en.tmb').write_bytes(metadata('Short'))
            (src / 'json').mkdir()
            (src / 'json' / 'song.tmb').write_text(json.dumps({'notes': NOTES, 'tempo': 100, 'name': 'Caf<e>',
                                                              'author': 'A & B', 'year': 1900, 'difficulty': 4}))
            charts = Path(d) / 'charts'
            self.assertEqual(mk.main(['-d', str(charts), str(src / 'longnamedtrack'), str(src / 'json')]), 0)
            (charts / 'broken.nns').write_bytes(b'NNSL')
            page, rows = mk.index_page(charts, [src], board_dir='/usb/')
            self.assertEqual([r['file'] for r in rows], ['json.nns', 'longname.nns'])    # the broken one left out
            self.assertEqual(rows[0]['artist'], 'A & B')
            self.assertEqual(rows[0]['difficulty'], 4)
            self.assertEqual(rows[1]['title'], 'Short')
            self.assertEqual(rows[1]['command'], 'launch slide /usb/longname.nns')
            self.assertIn('Caf&lt;e&gt;', page)                 # escaped
            self.assertIn('A &amp; B', page)
            self.assertIn('2 charts', page)
            weird = charts / "a b's.nns"
            weird.write_bytes((charts / 'json.nns').read_bytes())
            _, quoted = mk.index_page(charts, board_dir='/home/My charts')
            command = next(r['command'] for r in quoted if r['file'] == weird.name)
            import shlex
            self.assertEqual(shlex.split(command), ['launch', 'slide', "/home/My charts/a b's.nns"])
            weird.unlink()
            self.assertEqual(mk.main(['index', str(charts), '-s', str(src), '-o', str(Path(d) / 'i.html')]), 0)
            self.assertTrue((Path(d) / 'i.html').read_text().startswith('<!DOCTYPE html>'))


if __name__ == '__main__':
    unittest.main()
