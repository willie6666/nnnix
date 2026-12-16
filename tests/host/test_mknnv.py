#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host-only audio behavior; no FFmpeg installation needed."""
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from subprocess import CompletedProcess
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
import mknnv
import nnvtone


class AudioTest(unittest.TestCase):
    def extract(self):
        return mknnv.ffmpeg_audio('sample.mp4', None, None, 'highpass=f=200', 1)

    @patch('mknnv.subprocess.run')
    def test_no_audio_stream(self, run):
        run.return_value = CompletedProcess(['ffprobe'], 0, b'', b'')
        self.assertIsNone(self.extract())
        self.assertEqual(run.call_count, 1)

    @patch('mknnv.subprocess.run')
    def test_failed_probe_is_not_silence(self, run):
        run.return_value = CompletedProcess(['ffprobe'], 1, b'', b'permission denied')
        with self.assertRaisesRegex(RuntimeError, 'permission denied'):
            self.extract()

    @patch('mknnv.subprocess.run')
    def test_failed_filter_is_not_silence(self, run):
        run.side_effect = [CompletedProcess(['ffprobe'], 0, b'1\n', b''),
                           CompletedProcess(['ffmpeg'], 1, b'', b'invalid filter')]
        with self.assertRaisesRegex(RuntimeError, 'invalid filter'):
            self.extract()

    @patch('mknnv.subprocess.run')
    def test_present_audio_decodes_and_normalizes(self, run):
        pcm = np.array([1000, -1000, 0, 250], dtype='<i2').tobytes()
        run.side_effect = [CompletedProcess(['ffprobe'], 0, b'1\n', b''),
                           CompletedProcess(['ffmpeg'], 0, pcm, b'')]
        self.assertEqual(self.extract().tolist(), [30000, -30000, 0, 7500])

    def test_normal_write_skips_reference_decode(self):
        frames = [bytes(mknnv.FRAME)]
        data = mknnv.encode(frames, 20, audio=np.zeros(mknnv.RATE, dtype=np.int16))
        with tempfile.TemporaryDirectory() as d, patch('mknnv.decode') as decode:
            file = Path(d) / 'sample.nnv'
            with redirect_stdout(StringIO()) as out:
                mknnv.write(file, data, frames, None)
            self.assertEqual(file.read_bytes(), data)
            self.assertIn('sound 1.0 s', out.getvalue())
            decode.assert_not_called()


class GrayTest(unittest.TestCase):
    def test_four_levels_and_inversion(self):
        input = np.tile(np.array([255, 170, 85, 0], dtype=np.uint8), (64, 32))
        packed = mknnv.pack_gray4(input)
        self.assertEqual(len(packed), 2048)
        low = mknnv.unpack(packed[:1024])
        high = mknnv.unpack(packed[1024:])
        self.assertEqual((low + 2 * high)[0, :4].tolist(), [0, 1, 2, 3])
        self.assertEqual(mknnv.pack_gray4(input, invert=True),
                         bytes(b ^ 255 for b in packed))
        self.assertTrue(mknnv.ascii_art(packed).startswith(' .+#'))

    def test_raw_delta_and_audio_roundtrip(self):
        rng = np.random.default_rng(11)
        raw = rng.integers(0, 256, 2048, dtype=np.uint8).tobytes()
        edited = bytearray(raw)
        edited[1023:1026] = b'abc'  # crosses the plane boundary
        frames = [raw, bytes(edited), bytes(edited)]
        pcm = np.zeros(mknnv.RATE, dtype=np.int16)
        packed = mknnv.encode(frames, 1000 / 12, audio=pcm, gray4=True)
        self.assertEqual(packed[:4], b'NNV2')
        info = mknnv.decode(packed)
        self.assertEqual(info['frames'], frames)
        self.assertEqual(info['version'], 2)
        self.assertEqual(info['sizes'][0], 2051)
        self.assertLess(info['sizes'][1], info['sizes'][0])
        self.assertEqual(info['sizes'][2], 3)
        self.assertEqual(info['sound'], bytes([128]) * mknnv.RATE)
        with self.assertRaisesRegex(ValueError, 'chosen NNV format'):
            mknnv.encode(frames, 80)
        with self.assertRaisesRegex(ValueError, 'cut short'):
            mknnv.decode(packed[:-1])


class BuzzerTest(unittest.TestCase):
    def test_mux_and_info(self):
        for gray in (False, True):
            with self.subTest(gray=gray):
                size = (2 if gray else 1) * mknnv.FRAME
                frames = [bytes(size), bytes([1]) * size, bytes(size)]
                source = mknnv.encode(frames, 50, gray4=gray)
                packed, n, changes = nnvtone.mux(source, [(0.0, 0.10, 44000)])
                self.assertEqual((n, changes), (3, 2))
                info = mknnv.decode(packed)
                self.assertEqual(info['frames'], frames)
                self.assertEqual(info['tones'], [(0, 44000), (2, 0)])
                self.assertEqual(info['sound'], b'')
                with tempfile.TemporaryDirectory() as d:
                    file = Path(d) / 'melody.nnv'
                    file.write_bytes(packed)
                    with patch.object(sys, 'argv', ['mknnv.py', 'info', str(file)]), redirect_stdout(StringIO()) as out:
                        mknnv.main()
                    self.assertIn('buzzer track (2 note changes)', out.getvalue())

    def test_flag_selects_record_semantics(self):
        base = mknnv.encode([bytes(mknnv.FRAME)], 20)
        for n, pitch in ((3, 9600), (4, 9599), (4, 2000001)):
            body = struct.pack('<I', pitch)[:n]
            unknown = struct.pack('<BH', mknnv.TONE, n) + body
            self.assertEqual(mknnv.decode(base[:16] + unknown + base[16:])['tones'], [])
            header = bytearray(base[:16])
            header[12] |= mknnv.BUZZER
            with self.assertRaisesRegex(ValueError, 'tone'):
                mknnv.decode(header + unknown + base[16:])


if __name__ == '__main__':
    unittest.main()
