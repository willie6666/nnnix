#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host-only audio behavior; no FFmpeg installation needed."""
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from subprocess import CompletedProcess
import sys
import tempfile
import unittest
from unittest.mock import patch

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
import mknnv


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


if __name__ == '__main__':
    unittest.main()
