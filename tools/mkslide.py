#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Charts for the board's slide game (bin/slide.c) from trombone-game charts.

Reads a `.tmb` chart in either form that exists:
  - JSON (custom charts and the Tootmaker's tracks): keys `notes`, `tempo`,
    `endpoint`, `savednotespacing`, `name`/`shortName`;
  - .NET BinaryFormatter (a `SavedLevel` object, the game's own trackdata.tmb):
    fields `savedleveldata`, `tempo`, `endpoint`, `savednotespacing`; the title
    comes from metadata_en.tmb beside it (a `SavedLevelMetadata`).
A note is [beat, length in beats, start pitch, pitch change, end pitch], the
pitch in 13.75 units per semitone with 0 at middle C.

  mkslide.py [-o OUT] [-z ZOOM] [-n NAME] INPUT     INPUT: a .tmb file or a track folder
  mkslide.py -d DIR [-z ZOOM] INPUT...                one .nns per input, named after its folder
  mkslide.py info FILE.nns                            check a converted chart and describe it
  mkslide.py index DIR [-s SOURCE...] [-l LANG] [-b BOARD_DIR] [-o OUT.html]
                                                      a searchable page of the charts in DIR, with
                                                      title, artist, year, genre and difficulty from
                                                      the track folders in SOURCE (also LANG's title)

The .nns file (little-endian), read by bin/slide.c:
  0   'NNSL'
  4   u8  version (2)          5  u8  header size (80)
  6   u16 notes
  8   u32 length in ms (the chart's end point)
  12  u16 tempo in 1/10 beats per minute
  14  u16 scroll speed in pixels per 10 s
  16  char[32] title, ASCII, NUL-padded
  48  char[24] artist, ASCII, NUL-padded
  72  u8  difficulty 1-10, 0 unknown     73  u8 0
  74  u16 year, 0 unknown                76  u32 0
  80  notes, 12 bytes each, by start time:
      u32 start ms, u16 length ms, s16 start pitch, s16 end pitch, u16 0
      pitches in 1/16 semitone, 0 = middle C, clamped to +-16 semitones.
Version 1 had a 48-byte header (no artist, difficulty or year); it is still read.
Charts and their music belong to their authors: keep converted files out of
the repository.
"""
import argparse
import html
import json
import math
import shlex
import struct
import sys
import unicodedata
from pathlib import Path

MAGIC = b'NNSL'
VERSION = 2
HEADER = 80
HEADER_V1 = 48
NOTE = 12
UNITS_PER_SEMITONE = 13.75
PITCH_MAX = 16 * 16                   # 1/16 semitones
LOOKAHEAD_PX = 108                    # bin/slide.c: from the cursor to the right edge
WINDOW = 24                           # bin/slide.c: notes it keeps at once
CHART_MAX_MS = (1 << 31) - 1 - (1 << 17)  # slide.c signed timeline headroom


# --- .NET BinaryFormatter (MS-NRBF), as much as the game's files need ---------

class Ref:
    def __init__(self, oid):
        self.oid = oid


class NrbfReader:
    """Parses a whole stream into objects: classes become dicts (with
    '__class__'), arrays lists, strings str; references are resolved at the
    end. Raises ValueError on anything it does not know."""

    PRIM = {1: '<?', 2: '<B', 6: '<d', 7: '<h', 8: '<i', 9: '<q', 10: '<b', 11: '<f', 12: '<q', 13: '<q',
            14: '<H', 15: '<I', 16: '<Q'}

    def __init__(self, data):
        self.d = data
        self.p = 0
        self.objects = {}
        self.classes = {}                 # object id -> (name, member names, types, extra)
        self.root = None

    def take(self, n):
        if self.p + n > len(self.d):
            raise ValueError('cut short')
        b = self.d[self.p:self.p + n]
        self.p += n
        return b

    def u8(self):
        return self.take(1)[0]

    def i32(self):
        return struct.unpack('<i', self.take(4))[0]

    def lps(self):
        n = shift = 0
        while True:
            b = self.u8()
            n |= (b & 0x7f) << shift
            shift += 7
            if not b & 0x80:
                break
        return self.take(n).decode('utf-8')

    def prim(self, t):
        if t == 18:
            return self.lps()
        if t == 5:
            return self.lps()                     # Decimal, as text
        if t == 3:                                # Char: one UTF-8 character
            b = self.take(1)
            while True:
                try:
                    return b.decode('utf-8')
                except UnicodeDecodeError:
                    b += self.take(1)
        if t not in self.PRIM:
            raise ValueError(f'primitive type {t}')
        fmt = self.PRIM[t]
        return struct.unpack(fmt, self.take(struct.calcsize(fmt)))[0]

    def member_types(self, count):
        kinds = [self.u8() for _ in range(count)]
        extra = []
        for k in kinds:
            if k in (0, 7):
                extra.append(self.u8())
            elif k == 3:
                extra.append(self.lps())
            elif k == 4:
                extra.append((self.lps(), self.i32()))
            elif k in (1, 2, 5, 6):
                extra.append(None)
            else:
                raise ValueError(f'binary type {k}')
        return kinds, extra

    def class_info(self):
        oid = self.i32()
        name = self.lps()
        names = [self.lps() for _ in range(self.i32())]
        return oid, name, names

    def members(self, oid, name, names, kinds, extra):
        obj = {'__class__': name}
        self.objects[oid] = obj
        for n, k, x in zip(names, kinds, extra):
            obj[n] = self.prim(x) if k == 0 else self.value()
        return obj

    def value(self):
        """One record where a value goes; ObjectNullMultiple as ('nulls', n)."""
        t = self.u8()
        if t == 0:                                 # SerializedStreamHeader
            self.root = self.i32()
            self.take(12)
            return self.value()
        if t == 12:                                # BinaryLibrary
            self.i32()
            self.lps()
            return self.value()
        if t in (4, 5):                            # (System)ClassWithMembersAndTypes
            oid, name, names = self.class_info()
            kinds, extra = self.member_types(len(names))
            if t == 5:
                self.i32()                         # library
            self.classes[oid] = (name, names, kinds, extra)
            return self.members(oid, name, names, kinds, extra)
        if t == 1:                                 # ClassWithId
            oid, meta = self.i32(), self.i32()
            name, names, kinds, extra = self.classes[meta]
            self.classes[oid] = self.classes[meta]
            return self.members(oid, name, names, kinds, extra)
        if t == 6:                                 # BinaryObjectString
            oid = self.i32()
            s = self.lps()
            self.objects[oid] = s
            return s
        if t == 7:                                 # BinaryArray
            oid = self.i32()
            atype = self.u8()
            rank = self.i32()
            lengths = [self.i32() for _ in range(rank)]
            if atype in (3, 4, 5):
                [self.i32() for _ in range(rank)]
            (kind,), (x,) = self.member_types(1)
            total = math.prod(lengths)
            items = [self.prim(x) for _ in range(total)] if kind == 0 else self.elements(total)
            self.objects[oid] = items
            return items
        if t == 15:                                # ArraySinglePrimitive
            oid, n, pt = self.i32(), self.i32(), self.u8()
            items = [self.prim(pt) for _ in range(n)]
            self.objects[oid] = items
            return items
        if t in (16, 17):                          # ArraySingleObject / String
            oid, n = self.i32(), self.i32()
            items = self.elements(n)
            self.objects[oid] = items
            return items
        if t == 8:                                 # MemberPrimitiveTyped
            return self.prim(self.u8())
        if t == 9:                                 # MemberReference
            return Ref(self.i32())
        if t == 10:                                # ObjectNull
            return None
        if t == 13:
            return ('nulls', self.u8())
        if t == 14:
            return ('nulls', self.i32())
        if t == 11:
            return ('end',)
        raise ValueError(f'record type {t} at {self.p - 1}')

    def elements(self, n):
        items = []
        while len(items) < n:
            v = self.value()
            if isinstance(v, tuple) and v[0] == 'nulls':
                items += [None] * v[1]
            else:
                items.append(v)
        return items

    def parse(self):
        while True:
            v = self.value()
            if isinstance(v, tuple) and v[0] == 'end':
                break
        if self.root not in self.objects:
            raise ValueError('no root object')
        return self.resolve(self.objects[self.root], set())

    def resolve(self, v, seen):
        if isinstance(v, Ref):
            return self.resolve(self.objects[v.oid], seen)
        if id(v) in seen:
            return v
        if isinstance(v, dict):
            seen.add(id(v))
            for k in v:
                v[k] = self.resolve(v[k], seen)
            # A List<T>: its items, without the spare room.
            if v.get('__class__', '').startswith('System.Collections.Generic.List`1') and '_items' in v:
                return v['_items'][:v['_size']]
        elif isinstance(v, list):
            seen.add(id(v))
            for i, x in enumerate(v):
                v[i] = self.resolve(x, seen)
        return v


def nrbf(data):
    return NrbfReader(data).parse()


# --- charts ---------------------------------------------------------------------

def ascii_title(s, size=32, empty='untitled'):
    s = unicodedata.normalize('NFKD', str(s or '')).encode('ascii', 'ignore').decode()
    s = ' '.join(''.join(c if 0x20 <= ord(c) < 0x7f else ' ' for c in s).split())
    return s[:size - 1] or empty


def year_of(v):
    """A year from '1808', 1999 or '1400s'; 0 if none."""
    digits = ''.join(c for c in str(v or '')[:4] if c.isdigit())
    return int(digits) if len(digits) == 4 else 0


def difficulty_of(v):
    try:
        return max(0, min(10, int(v)))
    except (TypeError, ValueError):
        return 0


def load_chart(path):
    """{notes, tempo, endpoint, spacing, title} from a .tmb or a track folder."""
    path = Path(path)
    if path.is_dir():
        for name in ('song.tmb', 'trackdata.tmb'):
            if (path / name).exists():
                path = path / name
                break
        else:
            raise ValueError(f'{path}: no song.tmb or trackdata.tmb')
    data = path.read_bytes()
    if data[:1] == b'\x00':
        lvl = nrbf(data)
        if lvl.get('__class__') != 'SavedLevel':
            raise ValueError(f'{path}: a {lvl.get("__class__")}, not a SavedLevel')
        title, m = path.parent.name, {}
        meta = path.parent / 'metadata_en.tmb'
        if meta.exists():
            m = nrbf(meta.read_bytes())
            title = m.get('trackname_short') or m.get('trackname_long') or title
        return {'notes': lvl['savedleveldata'], 'tempo': float(lvl['tempo']), 'endpoint': float(lvl['endpoint']),
                'spacing': float(lvl.get('savednotespacing') or 120), 'title': title,
                'artist': m.get('artist', ''), 'difficulty': m.get('difficulty'), 'year': m.get('year')}
    d = json.loads(data.decode('utf-8-sig'))
    return {'notes': d['notes'], 'tempo': float(d['tempo']), 'endpoint': float(d.get('endpoint') or 0),
            'spacing': float(d.get('savednotespacing') or 120),
            'title': d.get('shortName') or d.get('name') or path.parent.name,
            'artist': d.get('author', ''), 'difficulty': d.get('difficulty'), 'year': d.get('year')}


def pitch16(p):
    v = round(p * 16 / UNITS_PER_SEMITONE)
    return max(-PITCH_MAX, min(PITCH_MAX, v))


def convert(chart, zoom=1.0):
    """The .nns bytes and a few facts about them."""
    tempo = chart['tempo']
    if not 10 <= tempo <= 1000:
        raise ValueError(f'tempo {tempo}')
    ms_per_beat = 60000.0 / tempo
    notes = []
    clamped = 0
    for n in chart['notes']:
        beat, length, p0 = float(n[0]), float(n[1]), float(n[2])
        p1 = float(n[4]) if len(n) > 4 else p0 + float(n[3])
        if length <= 0:
            continue
        a, b = pitch16(p0), pitch16(p1)
        clamped += (abs(p0) * 16 / UNITS_PER_SEMITONE > PITCH_MAX) + (abs(p1) * 16 / UNITS_PER_SEMITONE > PITCH_MAX)
        start = max(0, round(beat * ms_per_beat))
        notes.append((start, max(1, min(65535, round(length * ms_per_beat))), a, b))
    notes.sort(key=lambda n: n[0])
    if not notes:
        raise ValueError('no notes')
    if len(notes) > 65535:
        raise ValueError('too many notes')
    end = max(n[0] + n[1] for n in notes)
    length = max(end, round(chart['endpoint'] * ms_per_beat))
    if length > CHART_MAX_MS:
        raise ValueError('chart too long')
    # Pixels per beat from the chart's own spacing, so dense charts spread out.
    px_per_beat = max(8.0, min(48.0, chart['spacing'] / 8.0)) * zoom
    px_per_10s = max(50, min(65535, round(px_per_beat * tempo / 6.0)))
    title = ascii_title(chart['title'])
    artist = ascii_title(chart.get('artist'), 24, '')
    difficulty, year = difficulty_of(chart.get('difficulty')), year_of(chart.get('year'))
    out = bytearray(MAGIC + struct.pack('<BBHIHH', VERSION, HEADER, len(notes), length,
                                        min(65535, round(tempo * 10)), px_per_10s))
    out += title.encode().ljust(32, b'\0') + artist.encode().ljust(24, b'\0')
    out += struct.pack('<BBHI', difficulty, 0, year, 0)
    for n in notes:
        out += struct.pack('<IHhhH', *n, 0)
    most = notes_in_window(notes, px_per_10s)
    return bytes(out), {'notes': len(notes), 'length': length, 'title': title, 'tempo': tempo,
                        'px_per_10s': px_per_10s, 'clamped': clamped, 'most': most, 'artist': artist,
                        'difficulty': difficulty, 'year': year}


def notes_in_window(notes, px_per_10s, percent=60):
    """Peak ring occupancy at the board's default speed (or chosen percent).

    Keep this aligned with apply_speed(), WINDOW and the margins in slide.c:
    a long oldest note also retains entries that follow it in the ring.
    """
    speed = max(15, min(2000, px_per_10s * percent // 100))
    span = LOOKAHEAD_PX * 10000 // speed + 24 * 10000 // speed + 80
    most = j = 0
    for i, n in enumerate(notes):
        while notes[j][0] + notes[j][1] < n[0] - span:
            j += 1
        most = max(most, i - j + 1)
    return most


def read_nns(data):
    """Header and notes of a .nns; ValueError if it is not a valid one."""
    if len(data) < HEADER_V1 or data[:4] != MAGIC:
        raise ValueError('not an NNSL file')
    version, hsize, count, length, tempo, speed = struct.unpack('<BBHIHH', data[4:16])
    if (version, hsize) not in ((1, HEADER_V1), (VERSION, HEADER)):
        raise ValueError(f'version {version}, header {hsize}')
    if not count or not speed or length > CHART_MAX_MS:
        raise ValueError('invalid chart count, speed or duration')
    if len(data) != hsize + count * NOTE:
        raise ValueError(f'{len(data)} bytes for {count} notes')
    title = data[16:48].split(b'\0')[0].decode('ascii')
    artist, difficulty, year = '', 0, 0
    if version >= 2:
        artist = data[48:72].split(b'\0')[0].decode('ascii')
        difficulty, _, year = struct.unpack('<BBH', data[72:76])
        if difficulty > 10:
            raise ValueError(f'difficulty {difficulty}')
    notes = [struct.unpack('<IHhhH', data[hsize + i * NOTE:hsize + (i + 1) * NOTE])[:4] for i in range(count)]
    for a, b in zip(notes, notes[1:]):
        if b[0] < a[0]:
            raise ValueError('notes out of order')
    for n in notes:
        if abs(n[2]) > PITCH_MAX or abs(n[3]) > PITCH_MAX or n[1] == 0 or n[0] + n[1] > length:
            raise ValueError(f'bad note {n}')
    return {'title': title, 'length': length, 'tempo': tempo / 10, 'px_per_10s': speed, 'notes': notes,
            'artist': artist, 'difficulty': difficulty, 'year': year, 'version': version}


def describe(name, info):
    m, s = divmod(info['length'] // 1000, 60)
    by = f' by {info["artist"]}' if info.get('artist') else ''
    level = f', difficulty {info["difficulty"]}' if info.get('difficulty') else ''
    print(f'{name}: "{info["title"]}"{by}{level}, {info["notes"]} notes, {m}:{s:02d}, {info["tempo"]:g} bpm, '
          f'{info["px_per_10s"] / 10:g} px/s, up to {info["most"]} notes in the default-speed window', end='')
    if info['clamped']:
        print(f', {info["clamped"]} pitches clamped to +-16 semitones', end='')
    print()
    if info['most'] > WINDOW:
        print(f'{name}: warning: more than {WINDOW} notes at once; slide may show them late (try a faster scroll or -z 2)', file=sys.stderr)


def short_name(path):
    p = Path(path)
    stem = (p.name if p.is_dir() else p.parent.name if p.suffix == '.tmb' else p.stem).lower()
    stem = ''.join(c for c in stem if c.isascii() and c.isalnum())[:8] or 'chart'
    return stem + '.nns'


def unique_name(name, used):
    """name, or a variant ending in _N, not yet in used (which it joins): the
    8.3 names of two inputs can be the same (workshop folders are 10-digit
    numbers), and the later file must not replace the earlier."""
    stem = name[:-4]
    k = 0
    while name.lower() in used:
        k += 1
        suffix = f'_{k}'
        name = stem[:8 - len(suffix)] + suffix + '.nns'
    used.add(name.lower())
    return name


def track_info(folder, lang):
    """{title, artist, year, genre, difficulty, title_lang, artist_lang} of a
    track folder, from metadata_en.tmb (and metadata_LANG.tmb) or a JSON song.tmb."""
    folder = Path(folder)
    info = {}
    meta = folder / 'metadata_en.tmb'
    if meta.exists():
        m = nrbf(meta.read_bytes())
        info = {'title': m.get('trackname_long') or m.get('trackname_short'), 'artist': m.get('artist'),
                'year': m.get('year'), 'genre': m.get('genre'), 'difficulty': m.get('difficulty')}
        local = folder / f'metadata_{lang}.tmb'
        if lang and local.exists():
            m = nrbf(local.read_bytes())
            info['title_lang'] = m.get('trackname_long') or m.get('trackname_short')
            info['artist_lang'] = m.get('artist')
    elif (folder / 'song.tmb').exists():
        data = (folder / 'song.tmb').read_bytes()
        if data[:1] != b'\x00':
            d = json.loads(data.decode('utf-8-sig'))
            info = {'title': d.get('name') or d.get('shortName'), 'artist': d.get('author'), 'year': d.get('year'),
                    'genre': d.get('genre'), 'difficulty': d.get('difficulty')}
    return {k: v for k, v in info.items() if v not in (None, '')}


PAGE = '''<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>slide charts</title>
<style>
:root { color-scheme: light dark; --bg: #fbfbf9; --fg: #1d1f1c; --dim: #6b6f68; --line: #e2e3de; --hi: #eef3e8;
        --accent: #3f6b2f; }
@media (prefers-color-scheme: dark) { :root { --bg: #171816; --fg: #e8e9e4; --dim: #9a9e95; --line: #2c2e2a;
        --hi: #22291e; --accent: #9cc98a; } }
* { box-sizing: border-box; }
body { margin: 0; background: var(--bg); color: var(--fg); font: 15px/1.45 system-ui, sans-serif; }
header { position: sticky; top: 0; background: var(--bg); padding: 16px 20px 10px; border-bottom: 1px solid var(--line); }
h1 { margin: 0 0 8px; font-size: 18px; font-weight: 600; }
h1 small { color: var(--dim); font-weight: 400; font-size: 14px; margin-left: 8px; }
input { width: min(520px, 100%); padding: 8px 10px; font: inherit; color: inherit; background: transparent;
        border: 1px solid var(--line); border-radius: 6px; }
input:focus { outline: 2px solid var(--accent); outline-offset: -1px; }
table { border-collapse: collapse; width: 100%; }
th, td { padding: 7px 10px; text-align: left; border-bottom: 1px solid var(--line); vertical-align: top; }
td.t { min-width: 12em; font-weight: 500; }
.wrap { }
th { position: sticky; top: var(--head, 92px); background: var(--bg); font-size: 13px; color: var(--dim); font-weight: 500;
     cursor: pointer; user-select: none; white-space: nowrap; }
th[data-dir="1"]::after { content: " \\2191"; } th[data-dir="-1"]::after { content: " \\2193"; }
td.n { text-align: right; font-variant-numeric: tabular-nums; white-space: nowrap; }
th.n { text-align: right; }
tr:hover td { background: var(--hi); }
.sub { display: block; color: var(--dim); font-size: 13px; }
code { font: 13px ui-monospace, monospace; }
button { font: 13px ui-monospace, monospace; color: var(--accent); background: none; border: 1px solid var(--line);
         border-radius: 5px; padding: 3px 7px; cursor: pointer; white-space: nowrap; }
button:hover { border-color: var(--accent); }
.bar { display: inline-block; height: 6px; border-radius: 3px; background: var(--accent); vertical-align: middle;
       margin-right: 6px; opacity: .75; }
#none { padding: 20px; color: var(--dim); display: none; }
</style></head><body>
<header><h1>slide charts<small>COUNT charts &middot; click a command to copy it</small></h1>
<input id="q" type="search" placeholder="Search title, artist, genre, file..." autofocus></header>
<div class="wrap"><table><thead><tr>
<th data-k="0">Title</th><th data-k="1">Artist</th><th data-k="2">Command</th><th data-k="3" class="n">Year</th>
<th data-k="4">Genre</th><th data-k="5" class="n">Difficulty</th><th data-k="6" class="n">Length</th>
<th data-k="7" class="n">BPM</th><th data-k="8" class="n">Notes</th><th data-k="9" class="n">Notes/s</th>
</tr></thead><tbody id="rows">
ROWS
</tbody></table></div><p id="none">No chart matches.</p>
<script>
const rows = [...document.querySelectorAll('#rows tr')], q = document.getElementById('q');
const head = () => document.documentElement.style.setProperty('--head', document.querySelector('header').offsetHeight + 'px');
head(); addEventListener('resize', head);
q.addEventListener('input', () => {
  const words = q.value.toLowerCase().split(/\\s+/).filter(Boolean);
  let shown = 0;
  for (const r of rows) { const ok = words.every(w => r.dataset.text.includes(w)); r.hidden = !ok; shown += ok; }
  document.getElementById('none').style.display = shown ? 'none' : 'block';
});
document.querySelectorAll('th').forEach(th => th.addEventListener('click', () => {
  const k = +th.dataset.k, dir = th.dataset.dir === '1' ? -1 : 1;
  document.querySelectorAll('th').forEach(t => delete t.dataset.dir);
  th.dataset.dir = dir;
  const key = r => r.children[k].dataset.v ?? r.children[k].textContent.toLowerCase();
  rows.sort((a, b) => { const x = key(a), y = key(b), nx = parseFloat(x), ny = parseFloat(y);
    return dir * (isNaN(nx) || isNaN(ny) ? x.localeCompare(y) : nx - ny); });
  const body = document.getElementById('rows'); rows.forEach(r => body.appendChild(r));
}));
document.getElementById('rows').addEventListener('click', e => {
  const b = e.target.closest('button'); if (!b) return;
  navigator.clipboard.writeText(b.textContent).then(() => { const t = b.textContent; b.textContent = 'copied';
    setTimeout(() => b.textContent = t, 900); });
});
</script></body></html>
'''


def index_page(directory, sources=(), lang='zh-Hant', board_dir='/home/slide'):
    """The HTML of a table of the .nns files in directory, and their rows."""
    tracks = {}
    for src in sources:
        for folder in sorted(Path(src).iterdir()) if Path(src).is_dir() else []:
            if folder.is_dir():
                try:
                    tracks.setdefault(short_name(folder), track_info(folder, lang))
                except (OSError, ValueError, KeyError):
                    pass
    found = []
    for f in sorted(Path(directory).glob('*.nns')):
        try:
            h = read_nns(f.read_bytes())
        except (OSError, ValueError) as e:
            print(f'{f}: {e}', file=sys.stderr)
            continue
        t = {'artist': h['artist'], 'difficulty': h['difficulty'] or None, 'year': h['year'] or ''}
        t = {k: v for k, v in t.items() if v not in (None, '')}
        t.update(tracks.get(f.name, {}))
        secs = h['length'] // 1000
        target = f'{board_dir.rstrip("/")}/{f.name}'
        if any(ord(c) < 32 or ord(c) == 127 for c in target):
            print(f'{f}: cannot represent a control character in an nsh command', file=sys.stderr)
            continue
        found.append({'file': f.name, 'command': 'launch slide ' + shlex.quote(target),
                      'title': t.get('title') or h['title'], 'title_lang': t.get('title_lang', ''),
                      'artist': t.get('artist', ''), 'artist_lang': t.get('artist_lang', ''),
                      'year': str(t.get('year', '')), 'genre': t.get('genre', ''), 'difficulty': t.get('difficulty'),
                      'seconds': secs, 'tempo': h['tempo'], 'notes': len(h['notes']),
                      'density': len(h['notes']) / max(1, h['length'] / 1000)})
    e = html.escape
    out = []
    for r in found:
        diff = r['difficulty']
        bar = f'<span class="bar" style="width:{6 * diff}px"></span>{diff}' if isinstance(diff, int) else ''
        sub_t = f'<span class="sub">{e(r["title_lang"])}</span>' if r['title_lang'] and r['title_lang'] != r['title'] else ''
        sub_a = f'<span class="sub">{e(r["artist_lang"])}</span>' if r['artist_lang'] and r['artist_lang'] != r['artist'] else ''
        text = ' '.join(str(r[k]) for k in ('file', 'title', 'title_lang', 'artist', 'artist_lang', 'year', 'genre'))
        out.append(f'<tr data-text="{e(text.lower())}"><td class="t">{e(r["title"])}{sub_t}</td>'
                   f'<td>{e(r["artist"])}{sub_a}</td><td><button title="copy">{e(r["command"])}</button></td>'
                   f'<td class="n">{e(r["year"])}</td><td>{e(r["genre"])}</td>'
                   f'<td class="n" data-v="{diff if isinstance(diff, int) else -1}">{bar}</td>'
                   f'<td class="n" data-v="{r["seconds"]}">{r["seconds"] // 60}:{r["seconds"] % 60:02d}</td>'
                   f'<td class="n">{r["tempo"]:g}</td><td class="n">{r["notes"]}</td>'
                   f'<td class="n">{r["density"]:.1f}</td></tr>')
    page = PAGE.replace('COUNT', str(len(found))).replace('ROWS', '\n'.join(out))
    return page, found


def main(argv):
    if argv[:1] == ['index']:
        ap = argparse.ArgumentParser(prog='mkslide.py index', description='A searchable HTML table of .nns charts.')
        ap.add_argument('dir', help='folder of .nns files')
        ap.add_argument('-s', '--source', action='append', default=[],
                        help='folder of track folders (trackassets, tootmaker_tracks...) for names and artists')
        ap.add_argument('-l', '--lang', default='zh-Hant', help='second title language from metadata_LANG.tmb')
        ap.add_argument('-b', '--board-dir', default='/home/slide', help='where the charts are on the board')
        ap.add_argument('-o', '--output', help='output page (default DIR/index.html)')
        a = ap.parse_args(argv[1:])
        page, found = index_page(a.dir, a.source, a.lang, a.board_dir)
        out = Path(a.output) if a.output else Path(a.dir) / 'index.html'
        out.write_text(page, encoding='utf-8')
        named = sum(1 for r in found if r['artist'])
        print(f'{out}: {len(found)} charts, {named} with track information')
        return 0
    if argv[:1] == ['info']:
        if len(argv) != 2:
            print('usage: mkslide.py info FILE.nns', file=sys.stderr)
            return 2
        try:
            h = read_nns(Path(argv[1]).read_bytes())
        except (OSError, ValueError) as e:
            print(f'{argv[1]}: {e}', file=sys.stderr)
            return 1
        notes = h['notes']
        most = notes_in_window(notes, h['px_per_10s'])
        describe(argv[1], {**h, 'notes': len(notes), 'most': most, 'clamped': 0})
        return 0
    ap = argparse.ArgumentParser(description='Convert trombone-game charts (.tmb) for bin/slide.c.')
    ap.add_argument('inputs', nargs='+', help='.tmb files or track folders')
    ap.add_argument('-o', '--output', help='output file (one input)')
    ap.add_argument('-d', '--dir', help='output folder, one 8.3 .nns per input')
    ap.add_argument('-z', '--zoom', type=float, default=1.0, help='scroll speed factor (default 1)')
    ap.add_argument('-n', '--name', help='title shown on the board')
    a = ap.parse_args(argv)
    if len(a.inputs) > 1 and not a.dir:
        ap.error('several inputs need -d DIR')
    if len(a.inputs) > 1 and a.name:
        ap.error('-n names one chart: give one input')
    status = 0
    folder = Path(a.dir or '.')
    used = {p.name.lower() for p in folder.iterdir()} if not a.output and folder.is_dir() else set()
    for src in a.inputs:
        try:
            chart = load_chart(src)
            if a.name:
                chart['title'] = a.name
            data, info = convert(chart, a.zoom)
        except (OSError, ValueError, KeyError, TypeError, IndexError) as e:
            print(f'{src}: {e}', file=sys.stderr)
            status = 1
            continue
        try:
            if a.output:
                out = Path(a.output)
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_bytes(data)
            else:
                folder.mkdir(parents=True, exist_ok=True)
                while True:
                    out = folder / unique_name(short_name(src), used)
                    try:
                        stream = out.open('xb')
                    except FileExistsError:
                        continue
                    with stream:
                        stream.write(data)
                    break
        except OSError as e:
            print(f'{src}: {e}', file=sys.stderr)
            status = 1
            continue
        describe(str(out), info)
    return status


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
