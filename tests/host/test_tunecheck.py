#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tune in the simulator, its tones made into a recording with a known error,
and tools/tunecheck.py's reading of it."""
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import tunecheck  # noqa: E402

RATE = 48000


def record(steps, off_cents, wobble=0.0):
    """(ms, centihertz, volume) as this buzzer might sound it: a pulse wave,
    louder around 2.4 kHz, with noise and an echo."""
    fast = 4 * RATE                                     # then down to RATE, without aliases
    n = int((steps[-1][0] / 1000 + 1.5) * RATE) * 4
    freq, duty = np.zeros(n), np.zeros(n)
    for (at, f, v), (end, *_) in zip(steps, steps[1:]):
        a, b = (int((ms / 1000 + .7) * fast) for ms in (at, end))
        freq[a:b], duty[a:b] = f / 100, (v / 100) ** 2 / 2
    freq *= 2 ** ((off_cents + wobble * np.sin(np.arange(n) / fast * 9)) / 1200)
    phase = np.cumsum(freq) / fast % 1
    x = np.where((phase < duty) & (freq > 0), 1.0, 0.0)
    n //= 4
    spectrum = np.fft.rfft(x)[:n // 2 + 1] / 4
    f = np.fft.rfftfreq(n, 1 / RATE)
    x = np.fft.irfft(spectrum * (.15 + 1 / (1 + ((f - 2400) / 500) ** 2)) * (f > 100) * (f < 12000), n)
    x += .4 * np.roll(x, int(.013 * RATE)) + np.random.default_rng(1).normal(0, .01, n)
    return x / np.abs(x).max() * .5


def main():
    with tempfile.TemporaryDirectory() as folder:
        got = subprocess.run([str(ROOT / 'build/host/sim_tune'), '-o', folder, '45000:shot', '--'],
                             capture_output=True, text=True, timeout=30)
        assert got.returncode == 0 and 'Done' in got.stdout, (got.stdout, got.stderr)
        steps, volume = [], 100
        for line in (Path(folder) / 'tone.txt').read_text().splitlines():
            word = line.split()
            if word[1] == 'volume':
                volume = int(word[2])
            elif word[1] != 'wave':
                steps.append((int(word[0]), 0 if word[1] == 'close' else int(word[1]), volume))
    for off in (0.0, -14.0, 23.5):
        tones, _ = tunecheck.measure(record(steps, off), RATE)
        assert len(tones) == 32
        errors = [tunecheck.cents(f, want) - off for _, _, want, f, _, _ in tones if f]
        assert len(errors) == 32 and max(map(abs, errors)) < 1, (off, errors)
        assert max(t[4] for t in tones if t[0] == 'long') < 1, tones[:3]
    tones, _ = tunecheck.measure(record(steps, 0, wobble=10), RATE)
    assert max(t[4] for t in tones if t[0] == 'long') > 5, tones[:3]
    print('test_tunecheck: 4 recordings of 32 tones read within a cent')


if __name__ == '__main__':
    main()
