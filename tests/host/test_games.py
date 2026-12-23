#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The games of bin/ on the host (tests/host/game_sim.c, built as
build/host/sim_NAME): each starts, plays from a script, ends with quit, and
draws what it should (run by `make host-test`)."""
import importlib.util
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / 'build/host'
checks = failures = 0


def check(ok, what):
    global checks, failures
    checks += 1
    if not ok:
        failures += 1
        print(f'test_games: FAILED: {what}', file=sys.stderr)


def run(game, *steps, args=(), audio=None, octave=1):
    """The game's output and its screenshots ({ms: rows of '0'/'1'}); with
    audio a dict, also the sound it wrote: /dev/audio's ('samples' bytes,
    'writes' [(ms, n)]) and /dev/tone's ('tones': lines "MS CENTIHERTZ", "MS close").
    slide plays octave octaves above the chart; None leaves its default."""
    if game == 'slide' and octave is not None and '-o' not in args:
        args = ['-o', str(octave), *args]
    with tempfile.TemporaryDirectory() as d:
        extra = ['--', *args] if args else []
        r = subprocess.run([BUILD / f'sim_{game}', '-o', d, *steps, *extra], capture_output=True, text=True, timeout=60)
        shots = {int(p.stem): [l for l in p.read_text().split('\n')[2:] if l] for p in Path(d).glob('*.pbm')}
        if audio is not None and (Path(d) / 'audio.u8').exists():
            audio['samples'] = (Path(d) / 'audio.u8').read_bytes()
            audio['writes'] = [tuple(map(int, l.split())) for l in (Path(d) / 'audio.txt').read_text().split('\n') if l]
        if audio is not None and (Path(d) / 'tone.txt').exists():
            audio['tones'] = [l for l in (Path(d) / 'tone.txt').read_text().split('\n') if l]
    return r.returncode, r.stdout, shots


def dark(rows, x0, y0, x1, y1):
    return sum(rows[y][x] == '1' for y in range(y0, y1) for x in range(x0, x1))


# Tetris: held down, the pieces stack in the middle until there is no room.
rc, out, shots = run('tetris', '1000:shot', '1500:+down', '40000:shot', '41000:q')
check(rc == 0 and 'sim: ended' in out, f'tetris ends: {out!r}')
best = int(out.split('tetris: best ')[1].split()[0]) if 'tetris: best ' in out else 0
check(best > 50, f'tetris scores the soft drops: {best}')
check(dark(shots[1000], 48, 1, 80, 63) and dark(shots[1000], 90, 10, 106, 26), 'tetris draws a piece and the next one')
check(dark(shots[40000], 24, 14, 104, 50) > 100, 'tetris ends with GAME OVER')

# Snake: straight on into the right wall (16 steps), then quit at the game over.
rc, out, shots = run('snake', '500:shot', '6000:shot', '6500:esc')
check(rc == 0 and 'snake: best ' in out, f'snake ends: {out!r}')
check(dark(shots[500], 0, 8, 128, 64) >= 3 * 16, 'snake draws the snake and the food')
check(dark(shots[6000], 24, 14, 104, 50) > 100, 'snake: the wall ends it')

# After a game over any key plays again, the letter a too (it is left in play).
rc, out, shots = run('snake', '3500:shot', '4000:a', '4500:shot', '5000:q')
check(rc == 0 and 'snake: best 0' in out, f'snake again: {out!r}')
check(dark(shots[3500], 22, 10, 106, 11) == 84 and dark(shots[4500], 22, 10, 106, 11) < 40,
      'snake: a key after the game over plays again')               # the box's top edge, then not

# Flappy: the first flap starts it; without more it falls to the ground.
rc, out, shots = run('flappy', '300:shot', '1000:space', '1100:shot', '4000:shot', '4500:pad1')
check(rc == 0 and 'flappy: best 0' in out, f'flappy ends: {out!r}')
check(dark(shots[300], 0, 0, 128, 30) > 40, 'flappy shows its title')
check(dark(shots[1100], 24, 0, 29, 61) >= 10, 'flappy draws the bird')
check(dark(shots[4000], 24, 14, 104, 50) > 100, 'flappy: the ground ends it')

# R58: down held for 400 ms drops a step at once and then one every 40 ms
# (a point each), not one per 20 ms pass of the main loop.
rc, out, _ = run('tetris', '1000:+down', '1400:-down', '1500:q')
best = int(out.split('tetris: best ')[1].split()[0]) if 'tetris: best ' in out else -1
check(10 <= best <= 11, f'tetris soft drop every 40 ms: {best} points in 400 ms')

# R56: Left held while a (also left) goes down and up: still held, the piece
# goes on to the wall exactly as with Left alone.
_, _, alone = run('tetris', '1000:+left', '1700:shot', '1800:q')
_, _, both = run('tetris', '1000:+left', '1050:+a', '1100:-a', '1700:shot', '1800:q')
_, _, let_go = run('tetris', '1000:+left', '1100:-left', '1700:shot', '1800:q')
check(alone[1700] == both[1700] and alone[1700] != let_go[1700], 'tetris: letting a go leaves Left held')

# Quit at once, from the keypad too.
# Clock: 2026-12-23 13:25:50 UTC is a Wednesday, 21:25:50 in Taipei.
def clock(*steps, ntp=None, at=0, tz=None, **env):
    with tempfile.TemporaryDirectory() as d:
        root = Path(d) / 'root'
        (root / 'etc').mkdir(parents=True)
        if tz:
            (root / 'etc/tz').write_text(tz)
        env = {**os.environ, 'NNNIX_SIM_ROOT': str(root), 'NNNIX_SIM_TIME': str(at), **env}
        if ntp:
            env['NNNIX_SIM_NTP'] = str(ntp)
        r = subprocess.run([BUILD / 'sim_clock', '-o', d, *steps], capture_output=True, text=True, timeout=60, env=env)
        shots = {int(p.stem): [l for l in p.read_text().split('\n')[2:] if l] for p in Path(d).glob('*.pbm')}
        saved = (root / 'etc/tz').read_text() if (root / 'etc/tz').exists() else None
        left = [p.name for p in (root / 'etc').iterdir() if p.name != 'tz']
    return r.returncode, r.stderr, shots, saved, left


NOW = 1798032350
rc, log, shots, saved, left = clock('200:shot', '7050:shot', '7200:pad1', ntp=NOW, tz='+8\n')
check(rc == 0 and log == 'ntpdate pool.ntp.org at 0\n', f'clock asks the network once at the start: {rc} {log!r}')
check(dark(shots[200], 1, 13, 45, 27) == 0, 'clock shows no time before it knows one')
rc, _, known, _, _ = clock('6050:shot', '6200:q', at=NOW + 1, tz='+8\n')
check(known[6050][:55] == shots[7050][:55], 'clock shows the time from the network in the local zone')
rc, _, utc, _, _ = clock('6050:shot', '6200:q', at=NOW + 1)
check(utc[6050][13:48] != known[6050][13:48], 'clock without /etc/tz shows UTC')
rc, _, moved, saved, left = clock('500:pad6', '6050:shot', '6200:q', at=NOW + 1, tz='+7\n')
check(moved[6050][:55] == known[6050][:55] and saved == '+08:00\n' and not left, f'clock moves and saves the zone: {saved!r} {left}')
rc, _, _, saved, _ = clock(*[f'{300 + 100 * i}:pad4' for i in range(30)], '5000:q', at=NOW, tz='-03:30\n')
check(saved == '-11:30\n', f'clock keeps half hours and stops at the last zone: {saved!r}')
rc, log, _, _, _ = clock('70000:pad5', '71000:q', at=NOW)
check(re.findall(r'at (\d+)', log)[0] == '0' and len(log.splitlines()) == 3, f'clock tries again after a minute, and when told to: {log!r}')
rc, log, _, _, _ = clock('9000:q', NNNIX_SIM_LINK_DOWN='1')
check(rc == 0 and log == '', 'clock runs without a network')
rc, log, _, _, _ = clock('100:q', ntp=NOW)
check(rc == 0, 'clock ends while it asks')
rc, log, _, _, _ = clock('3650000:q', ntp=NOW)
check(len(log.splitlines()) == 2, f'clock asks again after an hour: {log!r}')

for game, key in (('tetris', 'pad1'), ('snake', 'q'), ('flappy', 'esc')):
    rc, out, _ = run(game, f'200:{key}')
    ended = int(out.split('sim: ended at ')[1].split()[0]) if 'sim: ended at ' in out else 99999
    check(rc == 0 and f'{game}: best 0' in out and ended < 500, f'{game} quits with {key}: {out!r}')

# Slide: a chart of three notes from tools/mkslide.py at 120 bpm: C4 for 1 s
# from 0, C5 at 1.5 s, A3 at 3 s; the game's clock starts 2.5 s after the
# start key (about 1040 ms here), so the notes cross the line at about
# 3540, 5040 and 6540 ms.
spec = importlib.util.spec_from_file_location('mkslide', ROOT / 'tools/mkslide.py')
mkslide = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mkslide)
chart_dir = tempfile.TemporaryDirectory()
chart = Path(chart_dir.name) / 'three.nns'
(Path(chart_dir.name) / 'song.tmb').write_text(json.dumps({
    'notes': [[0, 2, 0, 0, 0], [3, 1, 165, 0, 165], [6, 1, -41.25, 0, -41.25]],
    'tempo': 120, 'endpoint': 8, 'savednotespacing': 240, 'name': 'Three'}))
chart.write_bytes(mkslide.convert(mkslide.load_chart(chart_dir.name))[0])


def tones_of(sound, what=None):
    """[(ms, centihertz)] written to /dev/tone, a close as 0; with what
    ('volume', 'wave'), [(ms, value)] of those settings instead."""
    out = []
    for line in sound.get('tones', []):
        w = line.split()
        if what and w[1] == what:
            out.append((int(w[0]), int(w[2])))
        elif not what and w[1] not in ('volume', 'wave'):
            out.append((int(w[0]), 0 if w[1] == 'close' else int(w[1])))
    return out


def near(f, want):
    return f is not None and abs(f - want) <= 3      # 1/100 Hz: the table's rounding


def same(got, want):
    """The same notes, each within a quarter of a cent."""
    return len(got) == len(want) and all(abs(g - w) <= w * 0.00015 for g, w in zip(got, want))


def tone_at(tones, ms):
    """The frequency (1/100 Hz) sounding at ms: the last word written before it."""
    f = None
    for at, v in tones:
        if at > ms:
            break
        f = v
    return f


sound = {}
rc, out, shots = run('slide', '500:shot', '1000:space', '3000:shot', '3300:+mouse', '4700:-mouse',
                     '4800:dy=-96', '4810:dy=-96', '4900:+mouse', '5700:-mouse', '9000:shot', '9500:esc',
                     args=[str(chart)], audio=sound)
check(rc == 0 and 'slide: Three: score 230, C, 2 of 3 notes, best combo 2, volume 0' in out,
      f'slide scores two of three: {out!r}')
# A short blow crosses the low 16-bit input timestamp wrap, and must not
# be rounded to a whole draw frame or lost between the press and release reads.
rc, out, _ = run('slide', '63000:space', '65534:+space', '65552:-space', '71500:esc',
                 args=['-q', str(chart)])
check(rc == 0 and 'slide: Three: score 1, F, 0 of 3 notes' in out,
      f'slide: short blow across timestamp wrap credits only its duration: {out!r}')

# The first 24 short notes fill the ring before play starts. The release
# arrives before a draw can admit note 25; the held interval still counts.
dense = Path(chart_dir.name) / 'dense.nns'
notes = [(i, 1, 0, 0, 0) for i in range(24)] + [(24, 13, 0, 0, 0)]
dense.write_bytes(b'NNSL' + struct.pack('<BBHIHH', 1, 48, len(notes), 200, 1200, 600)
                  + b'Dense'.ljust(32, b'\0') + b''.join(struct.pack('<IHhhH', *n) for n in notes))
rc, out, _ = run('slide', '1000:space', '3400:+space', '3538:-space', '5500:esc', args=['-q', str(dense)])
check(rc == 0 and 'slide: Dense: score 5600, S, 25 of 25 notes, best combo 25' in out,
      f'slide: a full note window preserves held credit through release: {out!r}')

# At capacity, a long first note must not block admission after a shorter
# note ends behind it. Above capacity the extra note gets no retroactive credit.
for label, notes, expected in (
    ('Overlap', [(0, 200, 0, 0, 0)] * 23 + [(0, 10, 0, 0, 0), (10, 5, 0, 0, 0)],
     'score 5600, S, 25 of 25 notes, best combo 25'),
    ('Overflow', [(0, 200, 0, 0, 0)] * 24 + [(1, 249, 0, 0, 0)],
     'score 5320, S, 24 of 25 notes, best combo 24'),
):
    dense.write_bytes(b'NNSL' + struct.pack('<BBHIHH', 1, 48, len(notes), 300, 1200, 600)
                      + label.encode().ljust(32, b'\0') + b''.join(struct.pack('<IHhhH', *n) for n in notes))
    rc, out, _ = run('slide', '1000:space', '3400:+space', '3780:-space', '5600:esc', args=['-q', str(dense)])
    check(rc == 0 and f'slide: {label}: {expected}' in out, f'slide: {label} at window capacity: {out!r}')

check(dark(shots[500], 0, 0, 128, 12) > 40, 'slide shows the title')
# Speed 4 (60%): the chart's 60 px/s is 36 px/s, so 540 ms before it starts
# the first note (1 s long) runs from x 39 to 75.
check(dark(shots[3000], 40, 34, 74, 36) >= 60 and dark(shots[3000], 76, 35, 128, 36) == 0,
      'slide draws the first note at middle C coming in at speed 4')
check(dark(shots[3000], 17, 32, 24, 38) >= 20, 'slide draws the cursor at middle C')
check(dark(shots[9000], 0, 8, 128, 18) > 10, 'slide shows the results')
tones = tones_of(sound)
check(bool(tones) and sound['tones'][-1].endswith('close'), f'slide opens and closes /dev/tone: {sound.get("tones")}')
check(tone_at(tones, 2000) in (None, 0), 'slide is silent while nothing is blown')
check(near(tone_at(tones, 3800), 52325), f'slide plays C4 an octave up, 523.25 Hz: {tone_at(tones, 3800)}')
check(tone_at(tones, 4750) == 0, 'slide: silent between the notes')
check(near(tone_at(tones, 5100), 104650), f'slide plays C5 an octave up, 1046.5 Hz: {tone_at(tones, 5100)}')
check(len(tones) < 12, f'slide writes /dev/tone only when the pitch changes: {len(tones)} writes')
check(tones_of(sound, 'wave') == [(0, 0)] and tones_of(sound, 'volume') == [(0, 0)],
      f'slide starts with the direct wave at volume 0, silent: {sound.get("tones")}')

# Volume: keypad 3 and = louder, 9 and - quieter, the title screen beeping each
# new volume; -v and -w set the start; the screen says VOL.
sound = {}
rc, out, shots = run('slide', '500:pad3', '700:shot', '1000:equal', '1500:minus', '1700:minus', '2000:pad9',
                     '2300:space', '2600:pad3', '2700:shot', '4000:esc', '4800:esc',
                     args=['-v', '9', '-w', 'soft', str(chart)], audio=sound)
check(tones_of(sound, 'wave') == [(0, 6)], f'slide -w soft: {tones_of(sound, "wave")}')
check([v for _, v in tones_of(sound, 'volume')] == [87, 100, 87, 75, 64, 75],
      f'slide volume steps: {tones_of(sound, "volume")}')
tones = tones_of(sound)
check(near(tone_at(tones, 550), 52325) and tone_at(tones, 700) == 0, f'slide beeps the new volume: {tones}')
check(dark(shots[700], 0, 38, 128, 46) > 20 and dark(shots[2700], 40, 0, 90, 6) > 10,
      'slide shows the volume on the title and while playing')
check(', volume 8' in out, f'slide reports the volume it ended with (10 stays 10): {out!r}')
# Three octaves above the chart unless told otherwise; Down and Up on the
# title screen change it, with a beep, from 0 to 3.
sound = {}
rc, out, _ = run('slide', '300:up', '600:down', '1000:pad8', '1600:pad2', '2200:space', '10700:q',
                 args=['-a', '-v', '7', str(chart)], octave=None, audio=sound)
tones = tones_of(sound)
check(rc == 0 and tone_at(tones, 500) in (None, 0) and
      same([f for _, f in tones if f], [104650, 52325, 104650, 104650, 209300, 88000]),
      f'slide: the title screen sets the octave: {tones}')
sound = {}
run('slide', '1000:space', '9500:q', args=['-a', '-v', '7', str(chart)], octave=None, audio=sound)
check(same([f for _, f in tones_of(sound) if f], [209300, 418600, 176000]),
      f'slide plays three octaves up by default: {tones_of(sound)}')
# The direct wave's volume evens out the buzzer: less for F7 (2.8 kHz, where it
# resonates) than for D8, both at volume 7; other waves are left alone.
for wave, evened in (('direct', True), ('square', False)):
    sound = {}
    run('slide', '1000:space', '9500:q', args=['-a', '-v', '7', '-w', wave, str(chart)], octave=None, audio=sound)
    levels = [v for _, v in tones_of(sound, 'volume')]
    check((len(set(levels[1:])) == 3) if evened else levels == [64], f'slide -w {wave}: volume by note: {levels}')
# With -o 0, blowing while the mouse goes down a semitone a frame: C4, then F#3 (185 Hz).
sound = {}
run('slide', '1000:space', '3300:+mouse', *(f'{3400 + 25 * i}:dy=16' for i in range(6)), '3700:-mouse',
    '4000:esc', '5000:esc', args=['-o', '0', str(chart)], audio=sound)
tones = tones_of(sound)
check(near(tone_at(tones, 3350), 26163) and near(tone_at(tones, 3650), 18500) and tones[0][0] >= 3300,
      f'slide follows the mouse down, no sound from the start key: {tones}')

# Auto play from the start: every note at its pitch and time, the keys and
# the mouse ignored. Then switched on with keypad 6 during a song (from knob
# off: on, then auto), and off again, which is silent until blown.
sound = {}
rc, out, _ = run('slide', '1000:space', '3000:dy=90', '3700:+mouse', '3900:-mouse', '9500:q',
                 args=['-a', '-v', '7', str(chart)], audio=sound)
tones = tones_of(sound)
check(rc == 0 and ', auto, 3 of 3 notes,' in out, f'slide plays itself: {out!r}')
starts = [at for (at, f), (_, before) in zip(tones[1:], tones) if f and not before]
check([near(tone_at(tones, at), f) for at, f in ((3800, 52325), (4300, 52325), (5100, 104650), (6700, 44000))] == [True] * 4
      and tone_at(tones, 4750) == 0 and len(tones) < 12, f'slide: auto play at the right pitches: {tones}')
check(len(starts) >= 2 and abs(starts[1] - starts[0] - 1500) <= 6, f'slide: auto play in time: {starts}')
rc, out, _ = run('slide', '1000:space', '2000:pad6', '2300:pad6', '4000:pad6', '9500:q', args=['-v', '7', str(chart)], audio=sound)
tones = tones_of(sound)
check(rc == 0 and ', auto, 0 of 3 notes,' in out and near(tone_at(tones, 3900), 52325)
      and all(not f for at, f in tones if at > 4100), f'slide: auto play on and off in a song: {out!r} {tones}')

# The keyboard alone: Space blows, Up steps a semitone a press. The second
# note of this chart is two semitones above middle C.
(Path(chart_dir.name) / 'song.tmb').write_text(json.dumps({
    'notes': [[0, 2, 0, 0, 0], [3, 1, 27.5, 0, 27.5], [6, 1, -41.25, 0, -41.25]],
    'tempo': 120, 'endpoint': 8, 'savednotespacing': 240, 'name': 'Steps'}))
steps = Path(chart_dir.name) / 'steps.nns'
steps.write_bytes(mkslide.convert(mkslide.load_chart(chart_dir.name))[0])
rc, out, _ = run('slide', '1000:enter', '3300:+space', '4700:-space', '4750:up', '4850:up', '4900:+space',
                 '5700:-space', *(f'{6000 + 80 * i}:down' for i in range(5)), '6450:+space', '7200:-space', '9500:q',
                 args=['-q', str(steps)])
check(rc == 0 and 'slide: Steps: score 360, S, 3 of 3 notes,' in out and 'no sound' not in out,
      f'slide from the keyboard: {out!r}')
# Down (S) held: one step, then one every 40 ms after 180 ms: 11 or 12
# semitones in 600 ms, the cursor 22-24 pixels below middle C.
rc, out, shots = run('slide', '1000:enter', '1500:+s', '2100:-s', '2200:shot', '2300:q', '3500:q', args=['-q', str(steps)])
check(rc == 0 and dark(shots[2200], 17, 54, 24, 62) >= 20 and dark(shots[2200], 17, 30, 24, 40) <= 4,
      'slide: Down held repeats to about an octave below')
# A damaged chart whose second note lasts 0 ms is rejected by playback.
damaged = Path(chart_dir.name) / 'damaged.nns'
data = bytearray(steps.read_bytes())
data[80 + 12 + 4:80 + 12 + 6] = b'\0\0'
damaged.write_bytes(bytes(data))
rc, out, _ = run('slide', '1000:enter', '9500:q', args=['-q', str(damaged)])
check(rc == 1 and 'invalid or incomplete chart' in out, f'slide: a zero-length note is rejected: {out!r}')
damaged.write_bytes(steps.read_bytes()[:-1])
rc, out, _ = run('slide', '500:esc', args=['-q', str(damaged)])
check(rc == 1 and 'not a chart' in out, f'slide: a short chart is rejected at open: {out!r}')
# A 2-hour chart may have a late first note. Confirm it opens and can quit
# normally before the first note without playing two hours in the simulator.
long_chart = Path(chart_dir.name) / 'long.nns'
data = bytearray(steps.read_bytes())
length = struct.unpack_from('<I', data, 8)[0]
offset = 2 * 60 * 60 * 1000
struct.pack_into('<I', data, 8, length + offset)
for at in range(80, len(data), 12):
    struct.pack_into('<I', data, at, struct.unpack_from('<I', data, at)[0] + offset)
long_chart.write_bytes(data)
check(mkslide.read_nns(data)['length'] == length + offset, 'mkslide: a late valid first note is still accepted')
rc, out, _ = run('slide', '1000:enter', '2300:q', '3500:q', args=['-q', str(long_chart)])
check(rc == 0 and 'stopped,' in out, f'slide: a long chart can open and play: {out!r}')
rc, out, _ = run('slide', '1000:pad5', '3300:+pad5', '4700:-pad5', '9500:pad1', args=['-q', str(chart)])
check(rc == 0 and ', 1 of 3 notes,' in out, f'slide from the keypad: {out!r}')

# Esc in the middle stops the song; the second Esc quits. Bad charts and arguments.
rc, out, _ = run('slide', '1000:space', '4000:esc', '4800:esc', args=['-q', str(chart)])
check(rc == 0 and ', stopped, ' in out, f'slide stops with Esc: {out!r}')
rc, out, _ = run('slide', '500:esc', args=[str(Path(chart_dir.name) / 'song.tmb')])
check(rc == 1 and 'not a chart' in out, f'slide refuses a .tmb: {out!r}')
rc, out, _ = run('slide', '500:esc', args=['-s', '99', str(chart)])
check(rc == 2 and 'usage' in out, f'slide checks its arguments: {out!r}')

# The song list: a folder of three charts, a file that is not one, and another
# file. Alpha (level 5, starting at C4), Beta (2, at G4) and Gamma (9).
songs = Path(chart_dir.name) / 'songs'
songs.mkdir()
for name, level, pitch in (('Alpha', 5, 0), ('Beta', 2, 96.25), ('Gamma', 9, -41.25)):
    tmb = Path(chart_dir.name) / f'{name}.tmb'
    tmb.write_text(json.dumps({'notes': [[0, 2, pitch, 0, pitch], [3, 1, pitch, 0, pitch]], 'tempo': 120,
                               'endpoint': 6, 'name': name, 'author': f'{name} Band', 'difficulty': level}))
    (songs / f'{name.lower()}.nns').write_bytes(mkslide.convert(mkslide.load_chart(tmb))[0])
(songs / 'junk.nns').write_bytes(b'not a chart')
(songs / 'notes.txt').write_text('hello')


def row_text(rows, r):
    """Dark pixels of list row r (0-5)."""
    return dark(rows, 0, 7 + 7 * r, 128, 14 + 7 * r)


sound = {}
rc, out, shots = run('slide', '200:shot', '300:up', '400:shot', '1200:shot', '1500:down', '1600:shot', '2000:right',
                     '2100:shot', '2500:enter', '3000:shot', '4000:esc', '5000:esc', '6000:shot', '6200:g', '6300:a',
                     '6400:shot', '6700:shot', '6800:enter', '7500:esc', '8500:esc', '9200:shot', '9300:esc', '9500:shot', '9700:esc',
                     args=[str(songs)], audio=sound)
check(rc == 0 and 'sim: ended' in out, f'slide with a folder ends: {out!r}')
check(row_text(shots[200], 0) > 400 and row_text(shots[200], 1) < 200 and row_text(shots[200], 3) == 0,
      'slide lists three charts, the first one chosen (inverted)')
check([r[:118] for r in shots[200][7:50]] == [r[:118] for r in shots[400][7:50]], 'slide: Up at the top stays there')
check(row_text(shots[1600], 1) > 400 and row_text(shots[1600], 0) < 200, 'slide: Down chooses the next one')
check(row_text(shots[2100], 0) > 400, 'slide: sorting by level keeps the chosen chart, now first (Beta, level 2)')
check('slide: Beta: ' in out and 'slide: Gamma: ' in out and 'slide: Alpha: ' not in out,
      f'slide plays the chosen charts (Beta by level, Gamma found by typing ga): {out!r}')
check(dark(shots[3000], 20, 8, 128, 64) > 0 and shots[3000] != shots[2100], 'slide: Enter starts the song')
check(row_text(shots[6000], 0) > 400, 'slide: Esc after the song comes back to the list')
check(dark(shots[6400], 0, 20, 128, 32) > 20 and row_text(shots[6700], 0) > 400 and row_text(shots[6700], 1) == 0,
      'slide: typing searches a moment later and leaves the matches only')
check(row_text(shots[9200], 1) == 0 and row_text(shots[9500], 1) > 0, 'slide: the search stays after a song; Esc clears it, then quits')
check('1 files in' in out and 'were not charts' in out, f'slide tells of files that are not charts: {out!r}')
# The child syscall shim enforces device release and validates argv. The
# search continues to work with either imported or USB-typed text afterward.
os.environ['NNNIX_SIM_FIND_INITIAL'] = ''
os.environ['NNNIX_SIM_FIND_RESULT'] = 'Ga'
rc, out, shots = run('slide', '1000:pad6', '1300:shot', '1600:esc', '1800:shot', '2000:esc', args=[str(songs)])
check(rc == 0 and row_text(shots[1300], 1) == 0 and row_text(shots[1800], 1) > 0,
      f'slide: keypad Find leaves only Gamma; Esc restores the full list: {out!r}')
os.environ['NNNIX_SIM_FIND_INITIAL'] = 'ga'
for label, result in [('cancel', None), ('trailing bytes', 'be'), ('too long', 'a' * 16), ('missing', 'be')]:
    if result is None: os.environ.pop('NNNIX_SIM_FIND_RESULT', None)
    else: os.environ['NNNIX_SIM_FIND_RESULT'] = result
    if label == 'trailing bytes': os.environ['NNNIX_SIM_FIND_TRAILING'] = '1'
    if label == 'missing': os.environ['NNNIX_SIM_NO_TEXTINPUT'] = '1'
    rc, out, _ = run('slide', '300:g', '450:a', '1000:pad6', '2800:enter', '3500:esc', '4500:esc',
                     '5500:esc', '6500:esc', args=[str(songs)])
    check(rc == 0 and 'slide: Gamma: ' in out, f'slide: keypad Find {label} preserves existing query: {out!r}')
    os.environ.pop('NNNIX_SIM_FIND_TRAILING', None)
    os.environ.pop('NNNIX_SIM_NO_TEXTINPUT', None)
for key in ('NNNIX_SIM_FIND_INITIAL', 'NNNIX_SIM_FIND_RESULT'): os.environ.pop(key, None)
tones = tones_of(sound)
check(near(tone_at(tones, 1000), 52325), f'slide previews the chosen chart (Alpha at C4, played as C5): {tones[:6]}')
check(tone_at(tones, 300) in (None, 0), 'slide waits a moment before the preview')
check(near(tone_at(tones, 2050), 78399) or near(tone_at(tones, 1950), 78399),
      f'slide previews Beta at G4 (G5) after moving to it: {tones[:12]}')

# Volume and the sound in the list; an empty folder; a folder that is not there.
sound = {}
run('slide', '300:pad3', '400:tab', '500:shot', '700:pad1', args=[str(songs)], audio=sound)
check(tones_of(sound, 'volume')[-1][1] == 12 and tones_of(sound, 'wave')[-1][1] == 1,
      f'slide: volume and Tab in the list: {sound.get("tones")}')
empty = Path(chart_dir.name) / 'empty'
empty.mkdir()
rc, out, shots = run('slide', '300:shot', '500:esc', args=[str(empty)])
check(rc == 0 and dark(shots[300], 0, 20, 128, 32) > 20, f'slide shows an empty folder: {out!r}')
rc, out, _ = run('slide', '300:esc', args=[str(empty / 'none')])
check(rc == 1 and 'slide: ' in out, f'slide: a folder or file that is not there: {out!r}')

# The menu with no folder: the folders and songs kept in /etc/slide (here a
# file of its own, the board's / in a folder), the picker that adds to it, and
# removing. With no file, Internal and USB drive.
board = Path(chart_dir.name) / 'board'
(board / 'music').mkdir(parents=True)
for name in ('alpha', 'beta'):
    (board / 'music' / f'{name}.nns').write_bytes((songs / f'{name}.nns').read_bytes())
(board / 'music' / 'aardvark.txt').write_text('Not a chart')
conf = Path(chart_dir.name) / 'slide.conf'
os.environ.update(NNNIX_SIM_ROOT=str(board), NNNIX_SIM_SLIDE_CONF=str(conf))


def chosen(rows, r):
    """Menu row r (0-3) is the chosen one: drawn black."""
    return dark(rows, 0, 12 + 11 * r, 128, 22 + 11 * r) > 900


def empty_row(rows, r):
    return dark(rows, 0, 12 + 11 * r, 128, 23 + 11 * r) == 0


rc, out, shots = run('slide', '300:shot',
                     '400:down', '500:down', '600:enter', '800:shot',             # Add: the picker at /
                     '900:down', '1000:enter', '1200:shot',                       # into /music
                     '1300:down', '1400:down', '1500:enter', '1700:shot',         # alpha.nns: added
                     '1800:left', '1900:shot', '2000:enter', '2200:shot',         # removed again
                     '2300:left', '2400:esc', '2500:left', '2600:enter', '2700:shot',  # USB kept once, then removed
                     '2800:down', '2900:enter', '3000:esc', '3200:shot',          # the picker cancelled
                     '3300:enter', '3400:down', '3500:enter', '3600:left', '3700:shot',  # in and out of /music
                     '3800:enter', '3900:enter', '4100:shot',                     # /music added
                     '4200:enter', '4500:shot', '4600:esc', '4900:shot', '5000:esc')
check(rc == 0 and 'sim: ended' in out, f'slide menu ends: {out!r}')
check(dark(shots[300], 0, 0, 128, 11) > 300 and chosen(shots[300], 0) and not chosen(shots[300], 1),
      'slide menu: the header bar and the first row chosen')
check(chosen(shots[800], 0) and not chosen(shots[800], 1) and dark(shots[800], 0, 23, 128, 34) > 20,
      'slide picker: This folder chosen, the folders under it')
check(chosen(shots[1700], 2) and not empty_row(shots[1700], 3), 'slide menu: the added song is chosen, Add under it')
check(shots[1900] != shots[1700] and chosen(shots[2200], 1) and empty_row(shots[2200], 3),
      'slide menu: asks before removing, then removes')
check(chosen(shots[2700], 0) and empty_row(shots[2700], 2), 'slide menu: Esc keeps, then USB removed too')
check(chosen(shots[3200], 1), 'slide picker: Esc cancels back to the menu')
check(chosen(shots[3700], 1), 'slide picker: Left goes up, back on the folder left')
check(chosen(shots[4100], 1) and not empty_row(shots[4100], 2), 'slide picker: This folder adds the folder')
check(shots[4500] != shots[4100] and chosen(shots[4900], 1), 'slide menu: a folder opens its song list, Esc comes back')
check(conf.read_text() == '/home\n/music\n', f'slide menu: the file keeps what was added, not what was removed: {conf.read_text()!r}')

# The standalone program emits only the chosen path, and never edits Slide's
# config. Wheel scrolling changes the viewport but not keyboard selection.
pickerboard = Path(chart_dir.name) / 'picker'
pickerboard.mkdir()
for name in ('A', 'B', 'C', 'D', 'E', 'F'):
    (pickerboard / name).mkdir()
os.environ['NNNIX_SIM_ROOT'] = str(pickerboard)
before = conf.read_bytes()
rc, out, shots = run('picker', '200:shot', '300:wheel=-3', '400:shot', '520:enter', args=['/'])
check(rc == 0 and out.startswith('/\n') and chosen(shots[200], 0) and
      not any(chosen(shots[400], r) for r in range(4)),
      f'picker: wheel moves viewport; keyboard still confirms the original row: {out!r}')
check(dark(shots[400], 126, 12, 128, 56) > 0, 'picker: overflow shows a scrollbar')
rc, out, shots = run('picker', '200:wheel=-3', '300:shot', '400:dy=-48', '500:shot',
                     '600:mouse', '750:mouse', args=['/'])
check(rc == 0 and out.startswith('/C\n'), f'picker: click opens scrolled row, then adds its folder: {out!r}')
check(dark(shots[500], 64, 20, 65, 23) == 3 and chosen(shots[500], 0),
      'picker: motion draws the cursor and highlights the visible row before the click')
# Oversized directory index fails its first allocation, then fits a smaller listing.
dense = pickerboard / 'dense'
dense.mkdir()
for i in range(100):
    (dense / f'{i:03}-long-file-name.dat').touch()
rc, out, full = run('picker', '150:shot', '250:esc', args=['/dense'])
os.environ['NNNIX_SIM_ALLOC_LIMIT'] = '1100'
try:
    rc, out, fallback = run('picker', '150:shot', '300:down', '400:down', '500:down', '600:enter', args=['/dense'])
finally:
    del os.environ['NNNIX_SIM_ALLOC_LIMIT']
check(rc == 0 and out.startswith('/dense/') and fallback[150][:10] != full[150][:10],
      f'picker uses a smaller visible subset after allocation fails: {out!r}')
rc, out, _ = run('picker', '100:wheel=-3', '200:dx=127', '300:dx=127', '420:mouse',
                 '550:dy=-127', '670:mouse', '800:esc', args=['/'])
check(rc == 1 and out.startswith('sim: ended'), f'picker: clicks on scrollbar and header do not activate: {out!r}')
rc, out, _ = run('picker', '200:down', '300:enter', '420:mouse2', '550:mouse2', args=['/'])
check(rc == 1 and out.startswith('sim: ended'), f'picker: right-click goes up, then cancels at root: {out!r}')
check(conf.read_bytes() == before, 'standalone picker never writes /etc/slide')
# Byte-exact interface for reuse from another program with stdout piped.
# The pseudo firmware's cwd is not the test process cwd.
(pickerboard / 'files' / 'sub').mkdir(parents=True)
for file in ('a.log', 'b.NNS', 'c.txt'):
    (pickerboard / 'files' / file).touch()

def pick_cmd(*steps, args=(), **settings):
    env = dict(os.environ, NNNIX_SIM_CWD='/files', NNNIX_SIM_NO_TRAILER='1', **settings)
    return subprocess.run([BUILD / 'sim_picker', '-o', pickerboard, *steps, '--', *args], env=env, capture_output=True, timeout=5)


# Refuse overlapping ownership and reopen the same folder after each child.
media = pickerboard / 'usb'
(media / 'video').mkdir(parents=True, exist_ok=True)
(media / 'slide').mkdir(exist_ok=True)
(media / 'video' / 'Clip.NnV').touch()
(media / 'slide' / 'Tune.NNS').touch()
(media / 'slide' / 'abc.log').touch()
for folder, expected in [
    ('video', b'media /bin/play /usb/video/Clip.NnV\n'),
    ('slide', b'media /bin/slide /usb/slide/Tune.NNS\n'),
]:
    steps = ['100:down', '200:enter']
    if folder == 'slide': steps += ['300:down', '400:enter']
    steps += ['500:down', '600:enter']
    if folder == 'slide': steps += ['660:down', '720:enter']
    steps += ['900:esc']
    r = pick_cmd(*steps, args=['--open', f'/usb/{folder}'], NNNIX_SIM_MEDIA='1')
    check((r.returncode, r.stdout, r.stderr) == (1, b'', expected * 2),
          f'file manager launches and returns to {folder}: {r}')

isolated = pickerboard / 'isolated'
(isolated / 'usb' / 'video').mkdir(parents=True, exist_ok=True)
(isolated / 'usb' / 'video' / 'Local.nnv').touch()
r = pick_cmd('100:enter', '200:down', '300:enter', '400:down', '500:enter', '800:esc',
             args=['--open'], NNNIX_SIM_ROOT=str(isolated), NNNIX_SIM_MEDIA='1')
check((r.returncode, r.stdout, r.stderr) == (1, b'', b'media /bin/play /usb/video/Local.nnv\n'),
      f'file manager starts at root and reaches USB via keypad: {r}')

(media / 'slide' / 'README.txt').touch()
r = pick_cmd('100:down', '200:down', '300:enter', '700:esc', args=['--open', '/usb/slide'], NNNIX_SIM_MEDIA='1')
check((r.returncode, r.stdout, r.stderr) == (1, b'', b'media /bin/edit /usb/slide/README.txt\n'),
      f'file manager dispatches .txt to the editor: {r}')

# Creating entries is specific to --open, opens the shared helper without
# LCD/input ownership, and never truncates an existing path.
create_dir = pickerboard / 'create'
create_dir.mkdir()
create_args = ['--open', '/create']

def create_entry(name=None, folder=False, args=create_args, **settings):
    if name is not None:
        settings['NNNIX_SIM_EDIT_RESULT'] = name
    steps = ['100:pad7']
    if folder:
        steps += ['200:pad8']
    steps += ['300:pad5', '700:esc']
    r = pick_cmd(*steps, args=args, NNNIX_SIM_CREATE='1', **settings)
    check((r.returncode, r.stdout, r.stderr) == (1, b'', b''), f'File Manager create returns to browse: {r}')
    return r

create_entry('new.txt')
new_file = create_dir / 'new.txt'
check(new_file.read_bytes() == b'', 'File Manager creates an empty file')
create_entry('long folder name', folder=True)
check((create_dir / 'long folder name').is_dir(), 'File Manager creates a folder')
new_file.write_bytes(b'keep me')
create_entry('new.txt')
create_entry('new.txt', folder=True)
check(new_file.read_bytes() == b'keep me', 'File Manager never overwrites an existing entry')
before_entries = set(create_dir.iterdir())
create_entry(folder=True)
for invalid in ('', '.', '..', '../escape.txt', 'a/b', 'a\nb', 'x' * 32):
    create_entry(invalid)
create_entry('missing.txt', NNNIX_SIM_NO_TEXTINPUT='1')
create_entry('readonly.txt', NNNIX_SIM_CREATE_RO='1')
create_entry('pick.txt', args=['-f', '/create'])
check(set(create_dir.iterdir()) == before_entries and not (create_dir.parent / 'escape.txt').exists(),
      'Invalid names, cancel, missing helper, read-only and picker mode make no changes')

# Footer click opens New; selecting the second menu row by mouse makes a folder.
r = pick_cmd('100:dy=112', '160:dx=40', '250:mouse', '400:dy=-122', '510:mouse',
             '780:esc', args=create_args, NNNIX_SIM_CREATE='1', NNNIX_SIM_EDIT_RESULT='mouse folder')
check(r.returncode == 1 and (create_dir / 'mouse folder').is_dir(), f'File Manager mouse create: {r}')


# The footer advertises separate, clickable actions in the New submenu.
r = pick_cmd('100:pad7', '160:dy=112', '220:dx=-100', '350:mouse', '690:esc',
             args=create_args, NNNIX_SIM_CREATE='1', NNNIX_SIM_EDIT_RESULT='footer.txt')
check(r.returncode == 1 and (create_dir / 'footer.txt').is_file(),
      f'New footer CREATE button opens text input: {r}')
r = pick_cmd('100:pad7', '160:dy=112', '220:dx=100', '350:mouse', '690:esc',
             args=create_args, NNNIX_SIM_CREATE='1', NNNIX_SIM_EDIT_RESULT='back.txt')
check(r.returncode == 1 and not (create_dir / 'back.txt').exists(),
      f'New footer BACK button does not create a file: {r}')
create_entry('swapped.txt', args=['--open', '/usb/slide'], NNNIX_SIM_USB_SWAP_MS='200')
check(not (media / 'slide' / 'swapped.txt').exists(),
      'File Manager does not create on a USB drive changed since listing')

# Delete is File Manager only and requires a separate affirmative action.
delete_dir = pickerboard / 'remove'
delete_dir.mkdir()
delete_target = delete_dir / 'a.txt'
delete_target.write_bytes(b'only delete me')
delete_neighbour = delete_dir / 'b.bin'
delete_neighbour.write_bytes(b'keep')
delete_args = ['--open', '/remove']
for cancel in ('pad1', 'esc', 'mouse2'):
    r = pick_cmd('100:pad8', '230:pad6', f'430:{cancel}', '660:esc', args=delete_args)
    check(r.returncode == 1 and delete_target.read_bytes() == b'only delete me',
          f'File Manager delete cancel ({cancel}) does not change the file: {r}')
r = pick_cmd('100:pad8', '230:pad6', '430:pad5', '660:esc', args=delete_args,
             NNNIX_SIM_DELETE_RO='1')
check(r.returncode == 1 and delete_target.read_bytes() == b'only delete me',
      f'File Manager leaves a file in place on a failed unlink: {r}')
r = pick_cmd('100:pad8', '230:6', '430:pad5', '660:esc', args=delete_args)
check(r.returncode == 1 and not delete_target.exists() and delete_neighbour.read_bytes() == b'keep',
      f'File Manager confirms and deletes only the selected file: {r}')
r = pick_cmd('100:pad8', '220:pad6', '430:pad5', args=['-f', '/remove'])
check((r.returncode, r.stdout) == (0, b'/remove/b.bin\n') and delete_neighbour.is_file(),
      f'Generic picker does not delete and still selects files: {r}')

usb_delete = media / 'remove'
usb_delete.mkdir()
usb_target = usb_delete / 'only.bin'
usb_target.write_bytes(b'stays until confirmed')
usb_dir = usb_delete / 'dir'
usb_dir.mkdir()
args = ['--open', '/usb/remove']
r = pick_cmd('100:pad8', '230:pad6', '660:esc', args=args)
check(r.returncode == 1 and usb_dir.is_dir() and usb_target.is_file(),
      f'Delete is not available for directories: {r}')
for swap_at in ('300', '470'):
    r = pick_cmd('100:pad8', '200:pad8', '360:pad6', '540:pad5', '750:esc',
                 args=args, NNNIX_SIM_USB_SWAP_MS=swap_at)
    check(r.returncode == 1 and usb_target.read_bytes() == b'stays until confirmed',
          f'File Manager refuses deletion on a USB epoch changed at {swap_at} ms: {r}')
rc, _, delete_shots = run('picker', '100:pad8', '200:pad8', '360:pad6',
                          '460:shot', '550:pad1', '750:esc', args=args)
check(rc == 1 and 460 in delete_shots and dark(delete_shots[460], 100, 43, 125, 54) == 0,
      'The shaded delete button does not paint outside its hitbox')

# Hover the file from the centre, move down/right to DEL, then click the
# confirmation at the bottom right. A row click would open, not delete.
del_mouse = ('100:dy=16', '160:dx=112', '240:dy=107', '350:mouse')
r = pick_cmd(*del_mouse, '650:mouse', '850:esc', args=args)
check(r.returncode == 1 and usb_target.is_file(),
      f'A second click on the same footer button never confirms deletion: {r}')
r = pick_cmd(*del_mouse, '550:dy=-54', '660:mouse', '850:esc', args=args)
check(r.returncode == 1 and not usb_target.exists() and usb_dir.is_dir(),
      f'File Manager can confirm deletion with the mouse on USB: {r}')
usb_target.write_bytes(b'needed by journal')
home = pickerboard / 'home'
home.mkdir(exist_ok=True)
journal = home / '.usbedit'
journal.write_bytes(b'pending')
with_journal = dict(os.environ, NNNIX_SIM_NO_TRAILER='1', NNNIX_SIM_RECOVERY_PENDING='1')
protected = subprocess.run([BUILD / 'sim_picker', '-o', pickerboard, '100:pad8', '200:pad8',
                            '360:pad6', '540:pad5', '750:esc', '--', *args],
                           env=with_journal, capture_output=True, timeout=5)
check(protected.returncode == 1 and usb_target.read_bytes() == b'needed by journal' and
      journal.read_bytes() == b'pending', f'Pending recovery blocks USB deletes: {protected}')
journal.unlink()
for folder in (False, True):
    env = dict(os.environ, NNNIX_SIM_NO_TRAILER='1', NNNIX_SIM_CREATE='1',
               NNNIX_SIM_EDIT_RESULT='.usbedit')
    steps = ['100:pad7'] + (['200:pad8'] if folder else []) + ['360:pad5', '750:esc']
    r = subprocess.run([BUILD / 'sim_picker', '-o', pickerboard, *steps,
                        '--', '--open', '/home'], env=env, capture_output=True, timeout=5)
    check(r.returncode == 1 and not journal.exists(), f'USB journal name is reserved: {r}')

nonascii = pickerboard / 'unshown'
nonascii.mkdir()
illegible = nonascii / '測試.bin'
illegible.write_bytes(b'keep unshown name')
r = pick_cmd('100:pad8', '230:pad6', '430:pad5', '660:esc', args=['--open', '/unshown'])
check(r.returncode == 1 and illegible.read_bytes() == b'keep unshown name',
      f'File Manager will not delete a filename it cannot show losslessly: {r}')



def edit_cmd(*steps, path='/files/test.txt', **settings):
    env = dict(os.environ, NNNIX_SIM_EDIT='1', NNNIX_SIM_NO_TRAILER='1', **settings)
    return subprocess.run([BUILD / 'sim_edit', '-o', pickerboard, *steps, '--', path], env=env, capture_output=True, timeout=5)

edit_doc = pickerboard / 'files' / 'test.txt'
edit_doc.write_bytes(b'first\nsecond\n')
r = edit_cmd('100:down', '200:enter', '500:pad9', '650:esc',
             NNNIX_SIM_EDIT_INITIAL='second', NNNIX_SIM_EDIT_RESULT='updated')
check((r.returncode, edit_doc.read_bytes()) == (0, b'first\nupdated\n'),
      f'GUI editor hands off devices and atomically saves edited text: {r}')
r = edit_cmd('100:pad3', '220:pad9', '300:esc')
check((r.returncode, edit_doc.read_bytes()) == (0, b'\nfirst\nupdated\n'),
      f'GUI editor inserts a blank draft line: {r}')
r = edit_cmd('100:pad7', '220:pad9', '300:esc')
check((r.returncode, edit_doc.read_bytes()) == (0, b'first\nupdated\n'),
      f'GUI editor deletes only the selected draft line: {r}')
r = edit_cmd('100:pad7', '220:esc', '360:enter')
check((r.returncode, edit_doc.read_bytes()) == (0, b'first\nupdated\n'),
      f'GUI editor discards unsaved changes explicitly: {r}')
r = edit_cmd('100:pad7', '220:pad9', '350:esc', '500:enter', NNNIX_SIM_EDIT_FAIL_SAVE='1')
check((r.returncode, edit_doc.read_bytes()) == (0, b'first\nupdated\n') and
      not list(edit_doc.parent.glob('.nn*')), f'GUI editor retains original and cleans failed stage: {r}')
r = edit_cmd('100:pad7', '220:pad9', '350:esc', '500:enter', NNNIX_SIM_EDIT_CHANGED='1')
check((r.returncode, edit_doc.read_bytes()) == (0, b'external version\n'),
      f'GUI editor does not overwrite a concurrent version: {r}')
r = edit_cmd('100:pad7', '220:pad9', '350:esc', '500:enter', NNNIX_SIM_OLD_REPLACE='1')
check((r.returncode, edit_doc.read_bytes()) == (0, b'external version\n'),
      f'GUI editor refuses unguarded replacement on older firmware: {r}')
edit_doc.write_bytes(b'one\ntwo\nthree\n')
r = edit_cmd('100:pad7', '220:pad9', '350:pad7', '500:pad9', '650:esc')
check((r.returncode, edit_doc.read_bytes()) == (0, b'three\n'),
      f'GUI editor can save twice with the guard of its own committed version: {r}')

# 3 adds a blank line above the selected one, 6 below it, 7 deletes the line;
# a new line is selected, so what is typed goes there.
def edited(before, *steps, **settings):
    edit_doc.write_bytes(before)
    r = edit_cmd(*steps, **settings)
    return r.returncode, edit_doc.read_bytes()


three = b'one\ntwo\nthree\n'
typed = dict(NNNIX_SIM_EDIT_INITIAL='', NNNIX_SIM_EDIT_RESULT='new')
for key in ('pad6', '6'):
    for downs, want in ((0, b'one\nnew\ntwo\nthree\n'), (1, b'one\ntwo\nnew\nthree\n'),
                        (2, b'one\ntwo\nthree\nnew\n')):
        got = edited(three, *(f'{100 + 60 * i}:down' for i in range(downs)), f'300:{key}', '450:enter',
                     '800:pad9', '950:esc', **typed)
        check(got == (0, want), f'GUI editor adds a line below line {downs + 1} with {key}: {got}')
got = edited(three, '100:down', '300:pad3', '450:enter', '800:pad9', '950:esc', **typed)
check(got == (0, b'one\nnew\ntwo\nthree\n'), f'GUI editor adds a line above the selected one: {got}')
got = edited(b'last', '100:pad6', '250:enter', '600:pad9', '750:esc', **typed)
check(got == (0, b'last\nnew'), f'GUI editor adds below a last line without a newline: {got}')
got = edited(b'', '100:pad6', '250:enter', '600:pad9', '750:esc', **typed)
check(got == (0, b'\nnew'), f'GUI editor adds a line to an empty file: {got}')
got = edited(three, '100:down', '160:down', '300:pad7', '450:pad6', '600:pad9', '750:esc')
check(got == (0, b'one\ntwo\n\n'), f'GUI editor deletes the last line and adds one below the line before: {got}')
got = edited(three, *(f'{100 + 60 * i}:pad6' for i in range(6)), '600:enter', '950:pad9', '1100:esc', **typed)
check(got == (0, b'one\n' + b'\n' * 5 + b'new\ntwo\nthree\n'), f'GUI editor follows lines added below the screen: {got}')
for full in (b'x' * 63 + b'\n') * 16, b'x' * 63 + b'\n' + (b'x' * 63 + b'\n') * 14 + b'x' * 64:
    got = edited(full, '100:pad6', '200:pad3', '300:pad9', '450:esc')
    check(got == (0, full), f'GUI editor does not add a line to a full file: {got[0]}, {len(got[1])}')
for key in ('right', 'd'):
    got = edited(three, f'100:{key}', '250:pad9', '400:esc')
    check(got == (0, three), f'GUI editor: {key} adds no line: {got}')
# The bottom bar, clicked in the middle of each label.
def aim(x):                                  # from the left edge, in quarter pixels
    return [f'{340 + 60 * i}:dx={min(127, 4 * x - 127 * i)}' for i in range((4 * x + 126) // 127)]


for x, what, want in ((9, '3+UP', b'\none\ntwo\nthree\n'), (33, '6+DOWN', b'one\n\ntwo\nthree\n'),
                      (60, '7 DEL', b'two\nthree\n')):
    got = edited(three, '100:dy=127', '160:dx=-127', '220:dx=-127', '280:dx=-127', *aim(x), '600:mouse', '800:pad9', '950:esc')
    check(got == (0, want), f'GUI editor: clicking {what}: {got}')

edit_doc.write_bytes(b'broken\x00tail')
r = edit_cmd('100:pad9', '220:esc')
check((r.returncode, edit_doc.read_bytes()) == (2, b'broken\x00tail'),
      f'GUI editor rejects unsupported bytes without rewriting them: {r}')
usb_doc = media / 'slide' / 'README.txt'
usb_doc.write_bytes(b'usb sample\n')
r = edit_cmd('100:pad9', '300:esc', path='/usb/slide/README.txt', NNNIX_SIM_OLD_FS='1')
check(r.returncode == 4 and b'update firmware' in r.stdout and usb_doc.read_bytes() == b'usb sample\n',
      f'USB editor fails closed on unguarded older firmware: {r}')

(pickerboard / 'home').mkdir(exist_ok=True)
r = edit_cmd('100:enter', '420:pad9', '650:esc', path='/usb/slide/README.txt',
             NNNIX_SIM_EDIT_INITIAL='usb sample', NNNIX_SIM_EDIT_RESULT='usb updated')
check((r.returncode, usb_doc.read_bytes()) == (0, b'usb updated\n') and
      not list(usb_doc.parent.glob('z*.bak')) and not (pickerboard / 'home' / '.usbedit').exists(),
      f'USB GUI saves through verified replacement and removes backup: {r}')
r = edit_cmd('100:pad7', '220:pad9', '350:esc', '500:enter', path='/usb/slide/README.txt',
             NNNIX_SIM_EDIT_FAIL_SAVE='1')
check((r.returncode, usb_doc.read_bytes()) == (0, b'usb updated\n'),
      f'failed USB save retains original: {r}')
r = edit_cmd('100:enter', '350:1', '520:1', '750:9', '960:1', path='/usb/slide/README.txt',
             NNNIX_SIM_EDIT_INITIAL='usb updated', NNNIX_SIM_EDIT_RESULT='keyboard saved')
check((r.returncode, usb_doc.read_bytes()) == (0, b'keyboard saved\n'),
      f'keyboard 1 returns from Exit prompt and keyboard 9 saves: {r}')
r = edit_cmd('100:enter', '350:pad1', '520:pad9', path='/usb/slide/README.txt',
             NNNIX_SIM_EDIT_INITIAL='keyboard saved', NNNIX_SIM_EDIT_RESULT='save and exit')
check((r.returncode, usb_doc.read_bytes()) == (0, b'save and exit\n'),
      f'board keypad 9 saves and exits from pending prompt: {r}')
r = edit_cmd('100:enter', '330:dy=112', '380:dx=68', '470:mouse', '650:pad1',
             path='/usb/slide/README.txt', NNNIX_SIM_EDIT_INITIAL='save and exit',
             NNNIX_SIM_EDIT_RESULT='mouse saved')
check((r.returncode, usb_doc.read_bytes()) == (0, b'mouse saved\n'),
      f'clicking the centered Save button stores USB text: {r}')


# Files past the old 200-entry limit are selectable, even when page ordering
# follows the host's directory scan rather than filenames.
huge = pickerboard / 'huge'
huge.mkdir()
for i in range(225):
    (huge / f'track-{i:03}.nns').touch()
order = [entry.name for entry in os.scandir(huge)]
target = order[220]
down = sorted(order[192:]).index(target) + 1  # Up, then the files on the last page
controls = ['pad9', 'pad9', 'pad9']
steps = [f'{100 * (i + 1)}:{key}'
         for i, key in enumerate(controls + ['down'] * down + ['enter'])]
r = pick_cmd(*steps, args=['-0', '-f', '/huge'])
check((r.returncode, r.stdout) == (0, f'/huge/{target}\0'.encode()),
      f'picker can select a file beyond the old cap: {r}')

controls = ['pad9', 'pad3', 'down', 'enter']
steps = [f'{100 * (i + 1)}:{key}' for i, key in enumerate(controls)]
r = pick_cmd(*steps, args=['-0', '-f', '/huge'])
first = sorted(order[:64])[0]
check((r.returncode, r.stdout) == (0, f'/huge/{first}\0'.encode()),
      f'picker Previous page returns to the first page: {r}')

# New from page 2 returns to the same directory and page. Select the
# first result afterward to prove that the reloaded page is not page 1.
r = pick_cmd('100:pad9', '250:pad7', '380:pad5', '580:down', '700:enter', '950:esc',
             args=['--open', '/huge'], NNNIX_SIM_CREATE='1', NNNIX_SIM_EDIT_RESULT='zzzz.txt',
             NNNIX_SIM_MEDIA='1')
page_two_first = sorted(entry.name for entry in list(os.scandir(huge))[64:128])[0]
check((huge / 'zzzz.txt').read_bytes() == b'' and
      (r.returncode, r.stdout, r.stderr) == (1, b'', f'media /bin/slide /huge/{page_two_first}\n'.encode()),
      f'File Manager reloads the same page after creating: {r}')

# A mouse click on the bottom-right button advances without selecting a file row.
mouse_next = ('100:dy=112', '160:dx=127', '220:dx=70', '300:mouse')
r = pick_cmd(*mouse_next, '480:down', '570:enter', args=['-0', '-f', '/huge'])
second = sorted(order[64:128])[0]
check((r.returncode, r.stdout) == (0, f'/huge/{second}\0'.encode()),
      f'picker footer Next click opens the second page: {r}')
r = pick_cmd(*mouse_next, '400:dx=-127', '470:dx=-127', '550:dx=-65',
             '650:mouse', '820:down', '900:enter', args=['-0', '-f', '/huge'])
check((r.returncode, r.stdout) == (0, f'/huge/{first}\0'.encode()),
      f'picker footer Previous click returns to first page: {r}')

r = pick_cmd(*mouse_next, '480:enter', args=['-0', '--flat', '/usb/video'])
check((r.returncode, r.stdout) == (0, b'/usb/video/Clip.NnV\0'),
      f'picker has no active footer page button for a single page: {r}')

directories = pickerboard / 'directories'
directories.mkdir()
for i in range(67):
    (directories / f'dir-{i:03}').mkdir()
parent_order = [entry.name for entry in os.scandir(directories)]
later = sorted(parent_order[64:])[0]
controls = ['pad9',                           # Next page
            'down', 'down', 'enter',           # child on page 2
            'left', 'enter', 'enter']          # up, same child, This folder
steps = [f'{100 * (i + 1)}:{key}' for i, key in enumerate(controls)]
r = pick_cmd(*steps, args=['-0', '-d', '/directories'])
check((r.returncode, r.stdout) == (0, f'/directories/{later}\0'.encode()),
      f'picker restores the parent page and folder selection: {r}')

go_down_3 = ['100:down', '200:down', '300:down', '420:enter']
r = pick_cmd(*go_down_3)
check((r.returncode, r.stdout, r.stderr) == (0, b'/files/a.log\n', b''),
      f'picker default accepts arbitrary files from cwd: {r}')
r = pick_cmd('100:down', '200:down', '350:enter', args=['-0', '-f', '-e', '.nNs', './sub/../'])
check((r.returncode, r.stdout, r.stderr) == (0, b'/files/b.NNS\0', b''),
      f'picker files-only case-insensitive suffix and normalized starting dir: {r}')
r = pick_cmd('130:enter', args=['-0', '--flat', '-e', '.nns', '/files'])
check((r.returncode, r.stdout) == (0, b'/files/b.NNS\0'),
      f'picker flat mode has only matching direct files: {r}')
r = pick_cmd('130:mouse2', args=['-0', '--flat', '/files'])
check((r.returncode, r.stdout) == (1, b''), f'picker flat Back cannot navigate above start: {r}')
r = pick_cmd(*go_down_3, '560:enter', args=['-d', '/files'])
check((r.returncode, r.stdout, r.stderr) == (0, b'/files/sub\n', b''),
      f'picker directory-only hides files but navigates folders: {r}')
r = pick_cmd('150:enter', args=['-0', '-d', '/'])
check((r.returncode, r.stdout, r.stderr) == (0, b'/\0', b''), f'picker may select the filesystem root: {r}')
r = pick_cmd('150:esc', args=['-0', '/'])
check((r.returncode, r.stdout, r.stderr) == (1, b'', b''), f'picker cancel has no result: {r}')
for bad in (('-0', '-f', '-d'), ('-0', '-e', 'nns'), ('-0', '/missing'), ('-0', '/files/c.txt')):
    r = pick_cmd(args=bad)
    check(r.returncode == 2 and r.stdout == b'' and r.stderr, f'picker error cannot contaminate result: {r}')
r = pick_cmd(args=['-0'], NNNIX_SIM_NO_ALLOC='1')
check(r.returncode == 2 and r.stdout == b'' and b'cannot open input/display' in r.stderr,
      f'picker input/display failure cannot contaminate result: {r}')

os.environ['NNNIX_SIM_ROOT'] = str(board)
os.environ['NNNIX_SIM_NO_PICKER'] = '1'
rc, out, shots = run('slide', '300:down', '400:down', '500:enter', '800:shot', '900:esc')
check(rc == 0 and chosen(shots[800], 2) and conf.read_bytes() == before,
      f'slide: missing picker returns to the original menu/config: {out!r}')
os.environ.pop('NNNIX_SIM_NO_PICKER')
sound = {}
rc, out, _ = run('slide', '250:wheel=-5', '450:pad3', '650:esc', audio=sound)
check(rc == 0 and [v for _, v in tones_of(sound, 'volume')] == [0, 12],
      f'slide sources: wheel does not select or turn up volume, keypad 3 still does: {out!r}, {sound}')

# A file written by hand: junk lines, a trailing slash, CR LF; a song opens
# straight into its title screen.
conf.write_text('junk\r\n/music/\r\n\n/music/beta.nns\n/' + 'x' * 70 + '\n')
rc, out, shots = run('slide', '300:shot', '400:down', '500:enter', '900:space', '1500:esc', '2300:esc', '2600:shot',
                     '2800:esc')
check(rc == 0 and 'sim: ended' in out, f'slide menu from a written file ends: {out!r}')
check(conf.read_text().startswith('junk'), 'slide menu: reading the file leaves it as it was')
check('slide: Beta: ' in out and ', stopped, ' in out, f'slide menu: a song opens and plays: {out!r}')
check(chosen(shots[2600], 1) and not empty_row(shots[2600], 2) and empty_row(shots[2600], 3),
      'slide menu: the folder and the song from the file, the long line left out; back after the song')
rc, out, shots = run('slide', '300:left', '400:enter', '600:esc')
check(conf.read_text() == '/music/beta.nns\n', f'slide menu: saving writes the cleaned list: {conf.read_text()!r}')
del os.environ['NNNIX_SIM_ROOT'], os.environ['NNNIX_SIM_SLIDE_CONF']

# The knob (VR1 on ADC7): 2048 is middle C, 3768 twelve semitones up. The
# three-note chart again: blowing (Space) on the first two, the knob turned up
# for the second, scores two of three as the mouse did.
def knob_run(*extra, args=()):
    return run('slide', '1000:space', '1100:knob=2048', '3300:+space', '4700:-space', '4800:knob=3768',
               '4900:+space', '5700:-space', *extra, '9500:esc', args=['-q', *args, str(chart)])
rc, out, _ = knob_run(args=['-k'])
check(', 2 of 3 notes,' in out, f'slide -k: the knob sets the pitch: {out!r}')
rc, out, _ = knob_run()
check(', 1 of 3 notes,' in out, f'slide: the knob does nothing while off: {out!r}')
rc, out, _ = knob_run('2000:pad6')
check(', 2 of 3 notes,' in out, f'slide: keypad 6 turns the knob on: {out!r}')
rc, out, _ = knob_run('2000:f2')
check(', 2 of 3 notes,' in out, f'slide: F2 turns the knob on: {out!r}')
rc, out, _ = knob_run('2000:pad6', '2100:pad6', args=['-k'])
check(', 1 of 3 notes,' in out, f'slide: keypad 6 turns the knob off again: {out!r}')
rc, out, _ = run('slide', '1000:space', '1100:knob=2047', '3300:+space', '4700:-space', '4800:knob=327',
                 '4900:+space', '5700:-space', '9500:esc', args=['-q', '-k', '-r', str(chart)])
check(', 2 of 3 notes,' in out, f'slide -r: the knob the other way: {out!r}')
# The launcher enables VR1. Mouse pitch must still take effect, then stay
# there despite subsequent ADC samples within the takeover dead band.
sound = {}
rc, out, _ = run('slide', '1000:space', '1100:knob=2048', '3300:+space', '4700:-space',
                 '4800:dy=-96', '4810:dy=-96', '4850:knob=2064', '4900:+space',
                 '5010:knob=2020', '5210:knob=2095', '5700:-space', '9500:esc',
                 args=['-k', str(chart)], audio=sound)
check(rc == 0 and 'score 230, C, 2 of 3 notes' in out and near(tone_at(tones_of(sound), 5300), 104650),
      f'slide -k: vertical mouse pitch scores normally through VR1 jitter: {out!r}, {tones_of(sound)}')

# A late first sample establishes a baseline, rather than stealing pitch.
# A deliberate turn then owns the cursor, a keyboard step wins it back, and
# explicitly toggling VR1 off (past auto play, which moves the pitch) and back
# on can restore its current position. What is blown goes on sounding.
sound = {}
rc, out, _ = run('slide', '1000:space', '1700:+space', '1750:dy=-16', '1900:knob=2048',
                 '2010:knob=2088', '2160:knob=3768', '2280:up', '2390:knob=3783',
                 '2550:f2', '2560:f2', '2700:knob=2048', '2900:pad6', '3200:-space', '6000:esc', '7500:esc',
                 args=['-k', str(chart)], audio=sound)
tones = tones_of(sound)
manual = tone_at(tones, 1850)
turned = tone_at(tones, 2240)
keyboard = tone_at(tones, 2360)
check(rc == 0 and near(manual, 55437) and tone_at(tones, 2110) == manual,
      f'slide -k: a late first ADC sample does not take manual pitch: {tones}')
check(turned is not None and turned > 95000 and keyboard is not None and keyboard > turned and
      tone_at(tones, 2480) == keyboard,
      f'slide -k: deliberate knob movement, then keyboard input, retakes pitch: {tones}')
check(tone_at(tones, 2620) and tone_at(tones, 2800) == tone_at(tones, 2620) and near(tone_at(tones, 3000), 52325),
      f'slide -k: disabled VR1 stays ignored; enabling it restores its pitch: {tones}')

rc, out, _ = run('slide', '1000:space', '3300:+pad6', '4700:-pad6', '9500:esc', args=['-q', str(chart)])
check(', 0 of 3 notes,' in out, f'slide: keypad 6 no longer blows: {out!r}')
_, _, on = run('slide', '300:shot', '400:esc', args=['-q', '-k', str(chart)])
_, _, off = run('slide', '300:shot', '400:esc', args=['-q', str(chart)])
check(on[300][:39] == off[300][:39] and on[300][40:47] != off[300][40:47], 'slide: the title says KNOB ON or OFF')
_, _, shots = run('slide', '300:shot', '400:f2', '500:shot', '700:esc', args=['-q', str(songs)])
check(shots[300][:6] != shots[500][:6], 'slide: F2 in the list shows the knob turned on')

many = Path(chart_dir.name) / 'many'
many.mkdir()
base_chart = mkslide.load_chart(chart_dir.name)
for i in range(8):
    (many / f'song{i}.nns').write_bytes(mkslide.convert({**base_chart, 'title': f'Song {i}'})[0])
sound = {}
rc, out, shots = run('slide', '300:shot', '440:wheel=-4', '600:shot', '700:pad3',
                     '800:enter', '1000:esc', '1850:esc', '2250:esc', args=[str(many)], audio=sound)
check(dark(shots[600], 126, 7, 128, 49) > 0 and shots[300][7:49] != shots[600][7:49],
      'slide songs: wheel moves the visible list and thumb')
check('slide: Song 0:' in out and ', volume 1,' in out and tones_of(sound, 'volume')[0] == (0, 0),
      f'slide songs: wheel does not move selection or adjust volume: {out!r}, {sound}')

# Measure firmware-compiled frames on the deepest application-side paths.
# Sum tail calls too for a conservative bound; the firmware library's
# indirect calls, system calls and interrupt/context frames need additional
# headroom and ultimately a board high-water measurement. The task has 1 KiB
# including its 128-byte red zone, so cap these paths at half that stack.
with tempfile.TemporaryDirectory() as d:
    frames = {}
    # The flags of the Makefile's rules for these objects (slide.o, picker.o, slide_game.o).
    for src, opt, defs in (('bin/slide.c', '-Oz', []), ('bin/picker.c', '-Oz', ['-fno-jump-tables']),
                           ('bin/game.c', '-Oz', ['-fno-jump-tables', '-DSLIDE_FRAME_HEAP']),
                           ('bin/main.c', '-Os', ['-DMAIN=cmd_slide']), ('sdk/crt0.c', '-Os', [])):
        stem = Path(src).stem
        r = subprocess.run([os.environ.get('CLANG') or 'clang', '--target=arm-none-eabi', '-mcpu=cortex-m0',
                            '-mthumb', opt, '-ffreestanding', '-fno-builtin', '-ffunction-sections',
                            '-fdata-sections', '-fropi', '-frwpi', '-std=c11', '-Isdk/include', '-Ilib',
                            '-fstack-usage', *defs, '-c', src, '-o', f'{d}/{stem}.o'],
                           cwd=ROOT, capture_output=True, text=True)
        check(r.returncode == 0, f'{src} builds with -fstack-usage: {r.stderr[-300:]}')
        su = Path(d) / f'{stem}.su'
        for line in su.read_text().splitlines() if su.exists() else []:
            where, size, kind = line.split('\t')
            frames[where.rsplit(':', 1)[-1]] = int(size) if kind == 'static' else 999

    def track(name, *path, entry='cmd_slide'):
        total = sum(frames.get(f, 999) for f in ('_start', 'main', entry, *path))
        check(total <= 512, f'slide: {name} app stack frames total {total} bytes (limit 512)')

    polling = ('play_chart', 'play', 'game_show_until', 'game_wait_until', 'game_poll', 'slide_input')
    track('input scoring', *polling, 'score_until', 'score_to', 'pitch_at', '__aeabi_idiv')
    track('input chart read through syscall boundary', *polling, 'score_until', 'peek_start')
    track('input held keys', *polling, 'game_held')
    track('LCD write through syscall boundary', 'play_chart', 'play', 'game_show_until')
    track('note sound through syscall boundary', 'play_chart', 'play', 'sound_set', 'put')
    track('chart list drawing', 'choose', 'draw_list', 'game_text', 'draw')
    track('chart list formatting to firmware ABI', 'choose', 'draw_list', 'nn_snprintf')
    track('chart list gray LCD write', 'choose', 'gray_show', 'compose')
    track('source menu drawing', 'sources', 'menu_row', 'game_big', 'draw')
    track('source menu gray LCD write', 'sources', 'gray_show', 'game_write_page')
    track('folder picker handoff', 'sources', 'pick_path', 'menu_child')
    track('song search handoff', 'find_song', 'menu_child')
    track('folder picker listing', 'browse', 'picks_load', entry='cmd_picker')
    track('folder picker drawing', 'browse', 'menu_row', 'game_big', 'draw', entry='cmd_picker')

    # The picker holds its confirmation UI on-stack; the editor can stage
    # an exclusive USB temporary file while holding its save state.
    picker_delete = ('browse', 'delete_selected')
    if 'delete_menu' in frames:     # often inlined into delete_selected
        picker_delete += ('delete_menu',)
    track('file manager delete dialog', *picker_delete, 'gray_show', 'compose', entry='cmd_picker')

    # Build edit and usbedit with their production flags (LCD_SMALL) and retain
    # separate frame maps so identically named helpers cannot replace ones
    # measured from a different translation unit.
    editor = {}
    for stem in ('edit', 'usbedit'):
        r = subprocess.run([os.environ.get('CLANG') or 'clang', '--target=arm-none-eabi', '-mcpu=cortex-m0',
                            '-mthumb', '-Oz', '-fno-jump-tables', '-ffreestanding', '-fno-builtin', '-ffunction-sections',
                            '-fdata-sections', '-fropi', '-frwpi', '-std=c11', '-Isdk/include', '-Ilib',
                            '-fstack-usage', '-c', f'bin/{stem}.c', '-o', f'{d}/{stem}.o'],
                           cwd=ROOT, capture_output=True, text=True)
        check(r.returncode == 0, f'{stem} builds with -fstack-usage: {r.stderr[-300:]}')
        su = Path(d) / f'{stem}.su'
        editor[stem] = {}
        for line in su.read_text().splitlines() if su.exists() else []:
            where, size, kind = line.split('\t')
            editor[stem][where.rsplit(':', 1)[-1]] = int(size) if kind == 'static' else 999

    # Include startup frames, conservatively count tail calls and leave
    # 320 B for the red zone plus firmware ABI/syscall and interrupt use.
    for name, chain in (('stage temporary', ('usbedit_save', 'prepare', 'exclusive')),
                        ('resume transaction', ('usbedit_save', 'resume', 'move_checked', 'marker'))):
        total = sum(frames.get(f, 999) for f in ('_start', 'main'))
        total += editor['edit'].get('cmd_edit', 999) + editor['edit'].get('save_doc', 0)
        total += sum(editor['usbedit'].get(f, 999 if f in ('usbedit_save', 'exclusive') else 0) for f in chain)
        check(total <= 704, f'editor: {name} app stack frames total {total} bytes (limit 704)')

# Scroll speed: -x 8 (100%) puts the same note at x 52-112; keypad 7 goes
# one faster and past 10 round to 1; [ slower; the end reports it.
rc, out, shots = run('slide', '1000:space', '3000:shot', '9500:esc', args=['-q', '-x', '8', str(chart)])
check(dark(shots[3000], 53, 34, 110, 36) >= 100 and dark(shots[3000], 20, 34, 50, 36) < 10,
      'slide -x 8: the note at full speed')
check(', speed 8' in out, f'slide reports the speed: {out!r}')
rc, out, shots = run('slide', '300:pad7', '500:shot', '700:pad7', '800:pad7', '900:pad7', '1000:esc',
                     args=['-q', '-x', '9', str(songs)])
check(dark(shots[500], 0, 0, 128, 6) > 30, 'slide shows the new speed in the list')
rc, out, _ = run('slide', '1000:space', '1500:pad7', '1700:pad7', '2000:space', '2100:esc', '3000:esc',
                 args=['-q', '-x', '9', str(chart)])
check(', speed 1,' in out or ', speed 1\n' in out, f'slide: keypad 7 past 10 comes round to 1: {out!r}')
rc, out, _ = run('slide', '1000:space', '1500:pad7', '1700:pad7', '2000:space', '2100:esc', '3000:esc',
                 args=['-q', '-x', '1', str(chart)])
check(', speed 3' in out, f'slide: keypad 7 faster: {out!r}')
rc, out, _ = run('slide', '500:esc', args=['-x', '11', str(chart)])
check(rc == 2 and 'usage' in out, f'slide -x 11 is refused: {out!r}')

for bad_args in (('-x',), ('-x8',), ('-x', ''), ('-x', '9999999999999'), ('-w', 'unknown'), ('--',)):
    rc, out, _ = run('slide', '500:esc', args=bad_args)
    check(rc == 2 and 'usage' in out, f'slide rejects invalid arguments {bad_args}: {out!r}')
rc, out, _ = run('slide', '500:esc', args=['-q', '-x', '0008', '-w', 'triangle', str(chart)])
check(rc == 0 and 'usage' not in out, f'slide accepts decimal flags and waveform names: {out!r}')

# A fresh setup prefers the USB chart subdirectory, but an old stick may
# still have its charts directly at the root. Removing Internal persists
# the chosen default so we can check it without depending on font pixels.
with tempfile.TemporaryDirectory() as fresh:
    root = Path(fresh)
    (root / 'usb').mkdir()
    (root / 'home').mkdir()
    conf = root / 'defaults.conf'
    oldroot = os.environ.get('NNNIX_SIM_ROOT')
    oldconf = os.environ.get('NNNIX_SIM_SLIDE_CONF')
    os.environ.update(NNNIX_SIM_ROOT=str(root), NNNIX_SIM_SLIDE_CONF=str(conf))
    try:
        for has_folder in (False, True):
            if has_folder:
                (root / 'usb' / 'slide').mkdir()
            rc, out, _ = run('slide', '200:left', '400:enter', '650:esc')
            wanted = '/usb/slide\n' if has_folder else '/usb\n'
            actual = conf.read_text() if conf.exists() else None
            check(rc == 0 and actual == wanted,
                  f'slide fresh USB source: expected {wanted!r}, got {actual!r}: {out!r}')
            conf.unlink(missing_ok=True)
    finally:
        for k, v in (('NNNIX_SIM_ROOT', oldroot), ('NNNIX_SIM_SLIDE_CONF', oldconf)):
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v

print(f'test_games: {checks} checks, {failures} failed')
sys.exit(1 if failures else 0)
