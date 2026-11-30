#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Decode NUC140 LCD 9-bit mode-0 SPI from an 8-channel sigrok session.

Capture, with D0=CS, D1=CLK, D2=MOSI, and a common GND:
  sigrok-cli -d fx2lafw -c samplerate=24m --samples 12000000 -o lcd.sr
  python3 tools/lcd_capture.py lcd.sr --output lcd.json

Requires NumPy on the host. Times describe the serial bus, not optical output
or the controller's internal scan. Captures beginning/ending inside CS are
excluded from the complete-burst measurements.
"""
import argparse
from collections import Counter
import configparser
import json
from pathlib import Path
import re
import zipfile

import numpy as np


def load_session(path):
    with zipfile.ZipFile(path) as archive:
        cfg = configparser.ConfigParser()
        cfg.read_string(archive.read('metadata').decode())
        dev = cfg['device 1']
        if int(dev.get('unitsize', '1')) != 1 or int(dev['total probes']) > 8:
            raise ValueError('expected at most 8 channels, one byte per sample')
        match = re.fullmatch(r'([\d.]+)\s*([kMG]?)Hz', dev['samplerate'])
        if not match:
            raise ValueError('unrecognized sample rate')
        rate = float(match[1]) * {'': 1, 'k': 1e3, 'M': 1e6, 'G': 1e9}[match[2]]
        stem = dev['capturefile'] + '-'
        chunks = sorted((n for n in archive.namelist() if n.startswith(stem)),
                        key=lambda n: int(n[len(stem):]))
        if not chunks:
            raise ValueError('session has no logic data')
        raw = b''.join(archive.read(n) for n in chunks)
    return np.frombuffer(raw, dtype=np.uint8), rate


def distribution(values):
    if not len(values):
        return None
    return {'count': len(values), 'min': float(np.min(values)),
            'mean': float(np.mean(values)), 'max': float(np.max(values))}


def page_runs(words, include_data=False):
    """Decode addressed data runs; control-only bursts are not RAM writes."""
    runs, i = [], 0
    while i < len(words):
        if i+3 >= len(words) or not 0xb0 <= words[i] <= 0xb7 or not (
                0x10 <= words[i+1] <= 0x18 and 0 <= words[i+2] <= 15):
            return []
        page = int(words[i] & 7)
        column = int((words[i+1] & 15)*16 + words[i+2])
        i += 3
        start = i
        while i < len(words) and words[i] >= 0x100:
            i += 1
        data = words[start:i] & 255
        if not len(data) or column+len(data) > 132:
            return []
        x = 130-column-len(data)
        run = {'page': page, 'column': column, 'length': len(data),
               'level': 'white' if np.all(data == 0) else 'black' if np.all(data == 255) else 'pattern'}
        if 0 <= x and x+len(data) <= 128:
            run['logical_offset'] = int(page*128+x)
        if include_data:
            run['data_hex'] = data.astype(np.uint8).tobytes().hex()
        runs.append(run)
    return runs


def decode(samples, rate, cs_channel=0, clk_channel=1, mosi_channel=2, *, include_data=False):
    if rate <= 0 or not len(samples):
        raise ValueError('empty capture or invalid sample rate')
    if len({cs_channel, clk_channel, mosi_channel}) != 3 or any(
            not 0 <= n <= 7 for n in (cs_channel, clk_channel, mosi_channel)):
        raise ValueError('CS, CLK and MOSI must use distinct channels 0..7')
    cs = (samples & (1 << cs_channel)) != 0
    clk = (samples & (1 << clk_channel)) != 0
    starts = np.flatnonzero(cs[:-1] & ~cs[1:]) + 1
    ends = np.flatnonzero(~cs[:-1] & cs[1:]) + 1
    rising = np.flatnonzero(~clk[:-1] & clk[1:] & ~cs[1:]) + 1
    bursts, commands, clock_intervals = [], Counter(), []
    command_events, frame_events = [], []
    for start in starts:
        ei = np.searchsorted(ends, start)
        if ei == len(ends):
            continue
        end = int(ends[ei])
        edges = rising[np.searchsorted(rising, start):np.searchsorted(rising, end)]
        burst = {'start_us': float(start * 1e6 / rate),
                 'duration_us': float((end-start) * 1e6 / rate), 'clocks': len(edges)}
        bursts.append(burst)
        if not len(edges) or len(edges) % 9:
            burst['error'] = 'clock count is not a positive multiple of 9'
            continue
        groups = edges.reshape(-1, 9)
        bits = (samples[groups] >> mosi_channel) & 1
        words = (bits.astype(np.uint16) * (1 << np.arange(8, -1, -1))).sum(axis=1)
        # Only the eight intervals inside each word represent SCK frequency;
        # the software gap between consecutive words must not be included.
        clock_intervals.extend(np.diff(groups, axis=1).ravel().tolist())
        cmd = [int(w) for w in words if w < 0x100]
        commands.update(cmd)
        burst.update(words=len(words), data_bytes=int(np.sum(words >= 0x100)),
                     commands=[f'{w:02x}' for w in cmd])
        runs = page_runs(words, include_data)
        if runs:
            burst['runs'] = runs
        for i, word in enumerate(words):
            if word < 0x100:
                command_events.append((float(groups[i, 0] * 1e6 / rate), int(word)))
        # The driver's complete 128x64 write: eight addressed 128-byte pages.
        frame = len(words) == 1048
        if frame:
            for page in range(8):
                group = words[page*131:(page+1)*131]
                if list(group[:3]) != [0xb0 | page, 0x10, 0x02] or np.any(group[3:] < 0x100):
                    frame = False
                    break
        burst['complete_frame'] = bool(frame)
        if frame:
            data = words.reshape(8, 131)[:, 3:] & 255
            level = 'white' if np.all(data == 0) else 'black' if np.all(data == 255) else 'pattern'
            burst['frame'] = level
            frame_events.append((burst['start_us'], level))
        if len(words) <= 8:
            burst['raw_words'] = [f'{int(w):03x}' for w in words]
    result = {
        'samplerate_hz': rate, 'samples': len(samples), 'duration_s': len(samples)/rate,
        'complete_bursts': len(bursts), 'partial_bursts': int(not cs[0])+int(not cs[-1]),
        'malformed_bursts': sum('error' in b for b in bursts),
        'complete_frames': sum(b.get('complete_frame', False) for b in bursts),
        'addressed_runs': sum(len(b.get('runs', [])) for b in bursts),
        'word_counts': dict(Counter(str(b.get('words', 'invalid')) for b in bursts)),
        'command_counts': {f'{k:02x}': v for k, v in sorted(commands.items())},
        'burst_duration_us': distribution([b['duration_us'] for b in bursts]),
        'burst_interval_us': distribution(np.diff([b['start_us'] for b in bursts])),
        'sck_hz': rate/float(np.mean(clock_intervals)) if clock_intervals else None,
        'bursts': bursts,
    }
    for name, dark, light in [('apo', 0xa5, 0xa4), ('inv', 0xa7, 0xa6)]:
        events = [(t, w == dark) for t, w in command_events if w in (dark, light)]
        result[name] = pulse_stats(events)
    result['ram'] = pulse_stats([(t, level == 'black') for t, level in frame_events
                                 if level in ('black', 'white')])
    return result


def pulse_stats(events):
    # Re-sending an unchanged state does not request a new pulse.
    changes = []
    for event in events:
        if not changes or changes[-1][1] != event[1]:
            changes.append(event)
    dark, light, periods = [], [], []
    previous_dark = None
    for i, (time, is_dark) in enumerate(changes):
        if i:
            (light if is_dark else dark).append(time-changes[i-1][0])
        if is_dark:
            if previous_dark is not None:
                periods.append(time-previous_dark)
            previous_dark = time
    return {'dark_us': distribution(dark), 'light_us': distribution(light),
            'period_us': distribution(periods)}


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('session', type=Path)
    p.add_argument('--output', type=Path)
    p.add_argument('--cs', type=int, default=0)
    p.add_argument('--clk', type=int, default=1)
    p.add_argument('--mosi', type=int, default=2)
    p.add_argument('--data', action='store_true', help='include RAM run bytes in JSON')
    args = p.parse_args()
    samples, rate = load_session(args.session)
    result = decode(samples, rate, args.cs, args.clk, args.mosi, include_data=args.data)
    if args.output:
        args.output.write_text(json.dumps(result, indent=2)+'\n')
    print(json.dumps({k: v for k, v in result.items() if k != 'bursts'}, indent=2))


if __name__ == '__main__':
    main()
