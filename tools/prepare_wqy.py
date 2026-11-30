#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fetch the pinned upstream WenQuanYi BDF source and build NNF fonts.

The downloaded source, upstream license and all conversion metadata are kept
next to the generated fonts. Does not install host fonts or touch the board.
"""
import argparse
import hashlib
import json
from pathlib import Path
import tarfile
import urllib.request
import sys

from mknnf import parse_bdf, convert

URL = ('https://downloads.sourceforge.net/project/wqy/wqy-bitmapfont/1.0.0-RC1/'
       'wqy-bitmapsong-bdf-1.0.0-RC1_GPLv2%2B.tar.gz')
SHA256 = 'c29b2c2f5db73ff74d11a7dca9608414813da1c4240b7b6c829a58757b35ebe6'

# The text sdk/examples/fontdemo.c shows by default: the font's name, "Traditional
# Chinese test", "hello world 123", "keyboard mouse network USB".
DEMO_TEXT = (
    'WenQuanYi 12x12\n'
    '\u6587\u6cc9\u9a5b\u9ede\u9663\u5b8b\u9ad4\n'
    '\u7e41\u9ad4\u4e2d\u6587\u6e2c\u8a66\n'
    '\u4f60\u597d \u4e16\u754c 123\n'
    '\u9375\u76e4\u6ed1\u9f20 \u7db2\u8defUSB'
)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--output', type=Path, default=Path('build/fonts'))
    args = p.parse_args()
    root = Path(__file__).resolve().parents[1]
    out = args.output
    out.mkdir(parents=True, exist_ok=True)
    archive = out / 'wqy-source.tar.gz'
    if not archive.exists():
        with urllib.request.urlopen(URL, timeout=60) as response:
            data = response.read(8 * 1024 * 1024)
        if hashlib.sha256(data).hexdigest() != SHA256:
            raise ValueError('upstream archive SHA-256 mismatch')
        archive.write_bytes(data)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SHA256:
        raise ValueError('cached archive SHA-256 mismatch')
    source = out / 'source'
    source.mkdir(exist_ok=True)
    with tarfile.open(archive) as tar:
        for name in ['wenquanyi_9pt.bdf', 'COPYING', 'README', 'AUTHORS']:
            member = tar.getmember('wqy-bitmapsong/' + name)
            if not member.isfile() or member.size > 8 * 1024 * 1024:
                raise ValueError('invalid upstream member')
            (source / name).write_bytes(tar.extractfile(member).read())
    glyphs = parse_bdf((source / 'wenquanyi_9pt.bdf').read_text(encoding='ascii'))
    demo_text = DEMO_TEXT.replace('\n', '')
    manifest = {'upstream': URL, 'upstream_sha256': SHA256, 'license': 'GPL-2.0-or-later with font embedding exception',
                'width': 12, 'height': 12, 'baseline': 10, 'files': []}
    for name, chars, clip in [('WQY12.NNF', None, True), ('wqy12-demo.nnf', demo_text, False)]:
        data, clipped = convert(glyphs, chars=chars, clip=clip)
        (out / name).write_bytes(data)
        row = {'name': name, 'bytes': len(data), 'glyphs': int.from_bytes(data[8:12], 'little'),
               'sha256': hashlib.sha256(data).hexdigest(), 'clipped_count': len(clipped), 'clipped_codepoints': clipped}
        manifest['files'].append(row)
        print(f'{out / name}: {row["glyphs"]} glyphs, {len(data)} bytes, {len(clipped)} clipped')
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, tarfile.TarError) as error:
        print(f'prepare_wqy: {error}', file=sys.stderr)
        sys.exit(1)
