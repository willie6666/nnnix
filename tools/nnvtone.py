#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Replace sampled NNV audio with timestamped /dev/tone note changes.

Input CSV headers: start,end,centihz. Times are seconds on the movie
timeline; frequency is Hz × 100. Omit rests. Notes are quantized to
frame timing, and the video frame records are copied unchanged."""
import argparse
import bisect
import csv
import math
import struct
from pathlib import Path

TONE_FLAG, TONE_RECORD = 2, 3

def mux(source, notes):
    if len(source)<16 or source[:4] not in (b"NNV1",b"NNV2"):
        raise ValueError("not an NNV file")
    width,height,declared,ms,flags,frac,_=struct.unpack_from("<HHHHBBH",source,4)
    if (width,height)!=(128,64) or ms==frac==0:
        raise ValueError("requires a timed 128×64 NNV video")
    ms+=frac/256
    out=bytearray(source[:16])
    out[12]=flags|TONE_FLAG
    out[14:16]=b"\0\0"
    starts=[a for a,_,_ in notes]
    if any(not (math.isfinite(a) and math.isfinite(b) and 0 <= a < b) or not 9600 <= p <= 2000000 for a,b,p in notes) or any(a < prev[1] for prev,(a,_,_) in zip(notes,notes[1:])):
        raise ValueError("expected sorted, non-overlapping notes and 96–20000 Hz")
    at=16; frames=0; prev=0; count=0
    while at<len(source):
        if at+3>len(source):
            raise ValueError("truncated record header")
        kind,n=struct.unpack_from("<BH",source,at)
        end=at+3+n
        if end>len(source):
            raise ValueError("truncated record")
        if kind in (0,1):
            t=(frames+.5)*ms/1000
            i=bisect.bisect_right(starts,t)-1
            p=notes[i][2] if i>=0 and t<notes[i][1] else 0
            if p!=prev:
                out.extend(struct.pack("<BHI",TONE_RECORD,4,p))
                prev=p;count+=1
            frames+=1
        if kind not in (2,TONE_RECORD):out.extend(source[at:end])
        at=end
    if not frames or (declared and declared!=frames) or not count:
        raise ValueError("expected a complete video and a non-silent tone track")
    return bytes(out),frames,count

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('source',type=Path)
    p.add_argument('notes',type=Path,help='CSV: start,end,centihz')
    p.add_argument('output',type=Path)
    a=p.parse_args()
    with a.notes.open(newline='') as f:
        notes=[(float(row['start']),float(row['end']),int(row['centihz'])) for row in csv.DictReader(f)]
    try:
        data,n,m=mux(a.source.read_bytes(),notes)
        with a.output.open('xb') as f:
            f.write(data)
    except (OSError, ValueError) as error:
        p.exit(1, f'nnvtone: {error}\n')
    print(f'{n} frames; {m} tone changes; {len(data)} bytes')
