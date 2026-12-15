# Follow-up review of 614d1b9

Scope: changes from `ee48721` to `614d1b9`. Five reviewers examined
areas other than their own implementation. The original findings are kept
below, followed by the fixes and what was verified. The counts and sizes
for the original image remain separate from the follow-up build.

## Original findings

| Priority | Finding | Suggested change |
| --- | --- | --- |
| P2 | [Staging in a deep working directory](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/lib/savefile.h#L39) checks the length of the input spelling after discarding the resolved path. A short relative destination can fit the VFS path limit but its longer relative temporary name does not. This affects `cp`, cross-filesystem `mv`, `ed`, and `wget` on littlefs. | Generate the temporary name from the normalized directory and use the existing root fallback when it would exceed the limit. Regression: with a 56-byte cwd, a syscall fake accepted the 58-byte destination and rejected the 66-byte staging path. |
| P2 | [SPI flash probing](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/drivers/spiflash.c#L80) caches a failed initial JEDEC read indefinitely. The cached size is used for both [root mount and recovery](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/fs/rootfs.c#L93). A transient boot-time error can therefore leave the flash unavailable until reset. | Keep menu/status reads side-effect-free, but retry an invalid probe on the serialized fsd mount/recovery path. Test that a second successful probe recovers from an initial timeout. |
| P2 | [Slide input](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/bin/slide.c#L425) can advance scoring before the [main loop admits a note](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/bin/slide.c#L476). A crowded note window or delayed frame can lose held, on-pitch credit for a note that is only loaded afterward. | Admit/evict notes before scoring each event interval, or drain timestamped events in order after preparing the scoring window. Test a held note admitted late under a full window. The existing timestamp-wrap regression covers a different case. |
| P2 | [NXE loading](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/kernel/exec.c#L168) allocates data/BSS before taking the XIP lock, letting queued loaders pin RAM while the active loader may still need its RAM fallback. | Take the lock before reserving the initial image, and still reserve it before touching APROM. Release the lock on early ENOMEM. Add a concurrent-launch memory-pressure regression. |
| P3 | A [gray LCD transfer failure](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/kernel/console.c#L303) clears the launcher and exits, but the [monochrome fallback](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/kernel/console.c#L608) only runs when gray startup is refused synchronously. A transient error can leave the display blank until the next refresh; repeated gray failures can keep skipping mono. | Mark asynchronous gray failures and have the next daemon poll render in mono before retrying gray. A one-shot timeout test should cover the transition. |
| P3 | [Safe-save staging](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/lib/savefile.h#L53) does not skip candidates equal to a new destination. If the destination does not yet exist and matches a proposed temporary filename, writes reach the final name before publish. | Skip candidates equal to the normalized destination; test with an absent destination. Existing destinations are guarded by exclusive create. |
| P3 | [wget body error reporting](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/bin/wget.c#L308) maps every I/O error to “connection closed early,” including local output errors that [the writer propagates](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/bin/wget.c#L213). | Keep output errors distinct from a short network body and test both diagnostic paths. |

## Test and compatibility follow-up

- The [editor unit test](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/tests/host/test_ed.c#L28) uses a direct-write
  save stub, not the production `ed` staging helper. Keep the editor-core
  tests and add an integration test that calls production save with close
  failure and a pre-existing destination.
- The [Slide stack check](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/tests/host/test_games.py#L305) does not cover
  all frames in the new input callback path. Include callback, scoring,
  and device-call chains and measure stack high water on the board; the
  result is a coverage gap, not proof of overflow.
- The [grayscale SDK header](https://github.com/willie6666/nnnix/blob/614d1b9298c1994bade2dd47796a221a11c35254/sdk/include/nngray4.h) removes the
  source-visible `nngray4_masks()` helper. If source compatibility is
  intended, keep an inline wrapper over the precomputed masks.
- Existing targeted host executables passed during this review. The
  deep-path behavior was confirmed with a separate host syscall fake.
  No fresh board tests were run in this review. See the validation guide
  for the test setup and its limits.

## Validation recorded for 614d1b9

The NixOS clean build ran 65 host test entries and built standard, compact,
LDROM and SDK outputs. This was not a full board suite.

| Build | Firmware bytes | XIP bytes | Relevant app slot |
| --- | ---: | ---: | --- |
| Standard | 117,540 | 13,312 | Slide: 13,312, no room left |
| Compact, diagnostics off | 103,592 | 27,136 | Vox: 26,112, 1,024 left |

The compact image was programmed and verified through Nu-Link. It booted,
mounted littlefs and ran a shell pipeline. The result was read from the
LCD terminal buffer, not from the physical display. W5500 and CH376S were
not detected; this run did not verify live networking, USB, physical LCD
response or audio. The original APROM was restored and verified. LDROM,
CONFIG and the SPI filesystem were not reprogrammed by the flash tool.

## Follow-up fixes and verification

- Safe-save stages from the normalized directory, falls back to the
  littlefs root when the staging name is too long, and skips a staging
  name that equals the final name. The real editor on RAM-backed littlefs
  checks partial writes, close and rename errors, name collisions, and
  preservation of an existing destination. Wget distinguishes HTTP
  truncation from output and socket errors.
- SPI flash status stays read-only. Root mount and explicit recovery
  retry an invalid JEDEC result on the serialized filesystem path.
  Host tests cover a timeout followed by a valid probe and recovery
  without formatting an unavailable flash.
- The NXE loader reserves RAM after acquiring the XIP lock and before
  touching the APROM cache. Host tests cover a waiting loader, allocation
  failure, and successful RAM fallback.
- A failed gray transfer switches the launcher to mono; an unsuccessful
  mono redraw is retried. Gray is attempted again after leaving and
  returning to the launcher. The SDK's original `nngray4_masks()`
  helper is available again without changing the optimized page renderer.
- Slide admits incoming notes on the same timeline used for input
  scoring. Dense sequential charts and overlaps up to 24 active notes
  are covered in the simulator. The ARM stack estimate includes the
  input callback, scoring, chart reads and device call boundaries.
  It excludes kernel syscall frames and interrupts; a physical stack
  high-water measurement is still outstanding.

The clean NixOS build passed 69 host test entries and built the SDK and
2,276-byte LDROM binary. Slide passed 97 simulator/build checks, including
the dense and overlap fixtures. The largest measured app-side stack
path was 488 B; that is not an on-board high-water mark.

| Build | Firmware bytes | XIP bytes | Required slot |
| --- | ---: | ---: | --- |
| Standard | 117,668 | 13,312 | Slide: 13,312, no room left |
| Compact, diagnostics off | 103,736 | 27,136 | Vox: 26,112, 1,024 left |

Both firmware images were programmed and verified on the NUC140VE3CN.
Each booted, mounted littlefs on the SPI flash, and ran
`echo DOTOK | cat`. The output was read from the LCD terminal buffer
through Nu-Link, not by observing the physical display. W5500 and
CH376S were not detected, so live networking and USB were not verified.
Audio and Slide stack use were not measured on the board.
The full 128 KiB of the original APROM was restored and verified
after both runs. CONFIG0, CONFIG1 and LDROM status were unchanged.
