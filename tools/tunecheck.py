#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measure a recording of the board's `tune` program (sdk/examples/tune.c).

    tunecheck.py RECORDING        any format ffmpeg reads (.wav alone needs no ffmpeg)

Finds the three beeps, then measures each tone of the sequence: its pitch in
cents from equal temperament at A4 = 440 Hz, how much it wanders, and the
strength of its harmonics. Needs numpy.

The recorder's own clock is taken as right; phones and sound cards are within
a few hundredths of a cent to about a fifth of one.
"""
import argparse
import subprocess
import sys
import wave

import numpy as np

RATE = 48000
NAMES = 'C C# D D# E F F# G G# A A# B'.split()


def hz(semis):
    """SEMIS above C4, equal temperament, A4 = 440 Hz."""
    return 440 * 2 ** ((semis - 9) / 12)


def name(semis):
    return f'{NAMES[semis % 12]}{4 + semis // 12}'


def sequence():
    """(part, label, start ms, length ms, wanted Hz) after the first beep."""
    out, at = [], 1200
    for semis in (9, 21, 33):
        out.append(('long', name(semis), at, 2000, hz(semis)))
        at += 2200
    for semis in range(25):
        out.append(('scale', name(semis), at, 400, hz(semis)))
        at += 500
    for volume in (3, 5, 7, 10):
        out.append(('volume', f'A5 at {volume}', at, 700, hz(21)))
        at += 900
    return out, at


def load(path):
    try:
        with wave.open(path) as w:
            if w.getsampwidth() == 2:
                x = np.frombuffer(w.readframes(w.getnframes()), '<i2').reshape(-1, w.getnchannels())
                return x.mean(axis=1) / 32768, w.getframerate()
    except (wave.Error, EOFError):
        pass
    try:
        raw = subprocess.run(['ffmpeg', '-v', 'error', '-nostdin', '-i', path, '-ac', '1', '-ar', str(RATE), '-f', 'f32le', '-'],
                             capture_output=True, check=True).stdout
    except FileNotFoundError:
        sys.exit('tunecheck: ffmpeg is needed for anything but 16-bit .wav')
    except subprocess.CalledProcessError as exc:
        sys.exit(f'tunecheck: {path}: {exc.stderr.decode(errors="replace").strip()}')
    return np.frombuffer(raw, '<f4').astype(float), RATE


def band(x, rate, f, width):
    """How strong F +- WIDTH Hz is, every 5 ms over 20 ms."""
    hop, size = int(rate * .005), int(rate * .02)
    n = max(0, (len(x) - size) // hop)
    win = np.hanning(size)
    t = np.arange(size) / rate
    probes = np.exp(-2j * np.pi * np.outer(np.linspace(f - width, f + width, 5), t)) * win
    frames = np.lib.stride_tricks.sliding_window_view(x, size)[::hop][:n]
    return np.abs(frames @ probes.T).max(axis=1), hop


def find_beeps(x, rate):
    """The sample where the first of the three 2000 Hz beeps starts."""
    level, hop = band(x, rate, 2000, 40)
    beat = int(.1 * rate / hop)
    pattern = np.concatenate([np.r_[np.ones(beat), -np.ones(beat)] for _ in range(3)] + [-np.ones(2 * beat)])
    level = level / (level.max() or 1)
    # Each place's likeness to on-off-on-off-on-off-off-off, whatever its loudness.
    n = len(level) - len(pattern)
    if n <= 0:
        sys.exit('tunecheck: the recording is too short')
    view = np.lib.stride_tricks.sliding_window_view(level, len(pattern))
    spread = view.std(axis=1)
    like = ((view - view.mean(axis=1, keepdims=True)) @ (pattern - pattern.mean())) / (len(pattern) * pattern.std() * (spread + .01))
    best = int(like.argmax())
    if like[best] < .6:
        sys.exit(f'tunecheck: the three beeps were not found (best match {like[best]:.2f})')
    return best * hop


def pitch(x, rate, want):
    """The fundamental near WANT from the harmonics up to 8 kHz, each from the
    slope of its phase, weighted by strength; and the harmonics' levels in dB."""
    size = len(x)
    t = np.arange(size) / rate
    win = np.hanning(size)
    found, weight, levels = [], [], []
    pad = 1 << int(np.ceil(np.log2(size * 4)))
    spectrum = np.abs(np.fft.rfft(x * win, pad))
    floor = np.median(spectrum)
    for k in range(1, 9):
        f = want * k
        if f > min(8000, rate * .45):
            break
        lo, hi = (int(f * 2 ** (c / 1200) * pad / rate) for c in (-90, 91))
        i = lo + int(spectrum[lo:hi + 1].argmax())
        levels.append(20 * np.log10(spectrum[i] / (win.sum() / 2) + 1e-9))
        if spectrum[i] < 12 * floor or i in (lo, hi):
            continue
        near = i * rate / pad
        # Down to 0 Hz at NEAR, then the phase between two halves.
        base = x * np.exp(-2j * np.pi * near * t)
        half = size // 2
        w = np.hanning(half)
        a, b = (base[:half] * w).sum(), (base[size - half:] * w).sum()
        found.append((near + np.angle(b * np.conj(a)) / (2 * np.pi * (size - half) / rate)) / k)
        weight.append(spectrum[i] * k)
    if not found:
        return None, levels
    # The weighted median: a weak harmonic that noise has moved does not count.
    order = np.argsort(found)
    share = np.cumsum(np.array(weight)[order])
    return float(found[order[int(np.searchsorted(share, share[-1] / 2))]]), levels


def cents(f, want):
    return 1200 * np.log2(f / want)


def measure(x, rate):
    """[(part, label, wanted Hz, Hz or None, wander in cents, harmonic dB)] and the glide's worst jump."""
    start = find_beeps(x, rate)
    tones, end = sequence()
    out = []
    for part, label, at, ms, want in tones:
        a, b = (start + int((at + d) * rate / 1000) for d in (60, ms - 40))
        cut = x[a:b]
        if len(cut) < b - a:
            sys.exit(f'tunecheck: the recording ends before {part} {label}')
        f, levels = pitch(cut, rate, want)
        parts = [pitch(p, rate, want)[0] for p in np.array_split(cut, 4 if ms > 1000 else 2)]
        parts = [p for p in parts if p]
        out.append((part, label, want, f, cents(max(parts), min(parts)) if len(parts) > 1 else 0, levels))
    return out, start / rate


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('recording')
    args = parser.parse_args()
    tones, start = measure(*load(args.recording))
    print(f'beeps at {start:.2f} s\n\n{"part":7} {"tone":9} {"wanted":>9} {"measured":>9} {"cents":>7} {"wander":>7}  harmonics 1-6, dB')
    for part, label, want, f, wander, levels in tones:
        row = ' '.join(f'{v:4.0f}' for v in levels[:6])
        print(f'{part:7} {label:9} {want:9.2f} ' + (f'{f:9.2f} {cents(f, want):+7.1f} {wander:7.1f}' if f else f'{"-":>9} {"-":>7} {"-":>7}') + f'  {row}')
    off = np.array([cents(f, want) for *_, want, f, _, _ in tones if f])
    if not len(off):
        sys.exit('tunecheck: no tone could be measured')
    overall = float(np.median(off))
    print(f'\nall together {overall:+.1f} cents ({(2 ** (overall / 1200) - 1) * 100:+.2f}%); '
          f'without that, the worst tone is {np.abs(off - overall).max():.1f} cents off')


if __name__ == '__main__':
    main()
