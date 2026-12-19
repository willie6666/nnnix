# VoxMob frame-time experiment

Goal: preserve the original framebuffer samples, near material/shape details,
gray phase cadence and aim results. On the NUC140 use fixed default quality
(2×2 ray sampling; F3 retains 2×1), and test standing, turning and walking
across the coarse cache window. 5 FPS is 200 ms/frame; require both mean
above 5 FPS and a 95th percentile at or below 200 ms.

Hardware fixture: a direct-Ethernet protocol-47 replay serves 49 completed
columns, 15 with blocks, then sends no further terrain packets. Time 3.0 s
standing, 6.5 s walking straight from (8.5, 4.0, 8.5), and 3.5 s turning
after the walk. The game counts frames after rendering. The precision
probe records its own monotonic millisecond timestamp at that point.

| Candidate | Walk FPS | Walk p95 | Notes |
| --- | ---: | ---: | --- |
| c2c793a | 3.68 | 432 ms | Original app, SWD trace |
| Exact renderer + original cache | 4.44 | 402 ms | Prototype |
| Direct planar cache + exact renderer | 6.12 | 207 ms | Original firmware, sampled |
| Direct planar cache + exact renderer | 5.83 | 212 ms | Original firmware, app timestamps |
| Same replay + LCD transfer / filesystem prototype | 6.45 | 201 ms | Test firmware, sampled; not optically checked |

Only include runs with all 15 expected detail companions (4,611 bytes each)
and all 15 coarse files (1,027 bytes each). Three on-board companion
payloads were byte-compared to the fixture; all 49 columns in the dense
host TCP test were compared for every coarse and near-detail byte.
Historical quick speed runs accidentally lost the first payload groups
before the first cache flush, or ran with reduced cache admission after
scratch directories consumed flash. Neither is qualification evidence.

The full UI / active-writer-safe experimental build is not the diagnostic
NXE. Its ARM `.text` is 36,984 B; the 32 B header and the 512 B allocation
granularity require 37,376 B XIP. The current firmware supplies 35,840 B.
Shortening two boot labels reclaims one page, still leaving two more pages
needed for this combined build. Do not replace the normal app with a
benchmark image that omits UI code or uses benchmark quotas.

Local build and regressions:

```sh
gmake voxmob test-voxmob-stack test-voxdetail-stack
gmake build/host/sim_voxmob build/host/test_vox_detail_store
build/host/test_vox_detail_store
python3 tests/host/test_vox_fast.py
python3 tests/host/test_vox_mob_transport.py
```

The private per-session primary cache is under `/.nnvoxc*`, and its
material companions use `/.nnvoxd`. These are reconstructible runtime
files, not saves. Keep a slot unpublished until its writer closes. Reserve
the entire companion file allocation and keep the existing atomic
writeback path for dirty coarse data. The on-board baseline was restored
after the trials.
