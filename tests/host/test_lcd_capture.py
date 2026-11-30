#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic signal tests: 9-bit DC flag, word boundaries and clipped CS."""
from pathlib import Path
import sys
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
from lcd_capture import decode, pulse_stats, page_runs


def signal(bursts):
    raw = [1]*8
    for words in bursts:
        raw.extend([0]*8)
        for word in words:
            for bit in range(8, -1, -1):
                value = ((word >> bit) & 1)*4
                raw.extend([value]*4 + [value | 2]*4)
            raw.extend([0]*8)
        raw.extend([1]*8)
    return np.array(raw, dtype=np.uint8)


class CaptureTest(unittest.TestCase):
    def test_commands_and_dc_bit(self):
        result = decode(signal([[0xa5], [0xa4], [0x100, 0x1ff]]), 24e6)
        self.assertEqual(result['word_counts'], {'1': 2, '2': 1})
        self.assertEqual(result['command_counts'], {'a4': 1, 'a5': 1})
        self.assertEqual(result['bursts'][2]['raw_words'], ['100', '1ff'])
        self.assertEqual(result['bursts'][2]['data_bytes'], 2)
        self.assertAlmostEqual(result['sck_hz'], 3e6)
        self.assertEqual(result['malformed_bursts'], 0)

    def test_complete_frame_and_address_validation(self):
        frame = sum(([0xb0 | p, 0x10, 2] + [0x1ff]*128 for p in range(8)), [])
        result = decode(signal([frame]), 24e6)
        self.assertEqual(result['complete_frames'], 1)
        self.assertEqual(result['bursts'][0]['frame'], 'black')
        frame[2] = 3
        self.assertEqual(decode(signal([frame]), 24e6)['complete_frames'], 0)

    def test_partial_bursts_excluded(self):
        raw = signal([[0xa5], [0xa4], [0xa5]])[16:-16]
        result = decode(raw, 24e6)
        self.assertEqual(result['partial_bursts'], 2)
        self.assertEqual(result['complete_bursts'], 1)
        self.assertEqual(result['command_counts'], {'a4': 1})

    def test_truncated_word_reported(self):
        raw = signal([[0xa5]])
        raw = np.concatenate((raw[:24], raw[32:]))  # remove one clock
        result = decode(raw, 24e6)
        self.assertEqual(result['malformed_bursts'], 1)
        self.assertEqual(result['bursts'][0]['clocks'], 8)

    def test_duty_and_frequency(self):
        result = pulse_stats([(0, True), (40, False), (100, True), (140, False), (200, True)])
        self.assertEqual(result['dark_us']['mean'], 40)
        self.assertEqual(result['light_us']['mean'], 60)
        self.assertEqual(result['period_us']['mean'], 100)

    def test_invalid_channels(self):
        with self.assertRaises(ValueError):
            decode(signal([[0xa4]]), 24e6, 0, 0, 2)
        with self.assertRaises(ValueError):
            decode(np.array([], dtype=np.uint8), 24e6)

    def test_repeated_state_is_not_a_new_pulse(self):
        result = pulse_stats([(0, True), (20, True), (40, False),
                              (60, False), (100, True)])
        self.assertEqual(result['dark_us']['mean'], 40)
        self.assertEqual(result['light_us']['mean'], 60)
        self.assertEqual(result['period_us']['count'], 1)
        self.assertEqual(result['period_us']['mean'], 100)

    def test_partial_page_addresses(self):
        # Logical leftmost 16 columns map to controller columns 114..129.
        words = np.array([0xb3, 0x17, 2] + [0x1ff]*16, dtype=np.uint16)
        self.assertEqual(page_runs(words), [{'page': 3, 'column': 114,
                         'length': 16, 'level': 'black', 'logical_offset': 384}])
        words[1] = 0x18  # Would run beyond the controller's 132 columns.
        self.assertEqual(page_runs(words), [])
        self.assertEqual(page_runs(np.array([0xa5])), [])


if __name__ == '__main__':
    unittest.main()
