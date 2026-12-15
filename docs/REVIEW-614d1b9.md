# Follow-up review of 614d1b9

Scope: changes from `ee48721` to `614d1b9`. Five reviewers examined
areas other than their own implementation. The review below records
regression risks and test gaps; it does not apply the proposed fixes.

## Findings to fix before merging

| Priority | Finding | Suggested change |
| --- | --- | --- |
| P2 | [Staging in a deep working directory](../lib/savefile.h#L39) checks the length of the input spelling after discarding the resolved path. A short relative destination can fit the VFS path limit but its longer relative temporary name does not. This affects `cp`, cross-filesystem `mv`, `ed`, and `wget` on littlefs. | Generate the temporary name from the normalized directory and use the existing root fallback when it would exceed the limit. Regression: with a 56-byte cwd, a syscall fake accepted the 58-byte destination and rejected the 66-byte staging path. |
| P2 | [SPI flash probing](../drivers/spiflash.c#L80) caches a failed initial JEDEC read indefinitely. The cached size is used for both [root mount and recovery](../fs/rootfs.c#L93). A transient boot-time error can therefore leave the flash unavailable until reset. | Keep menu/status reads side-effect-free, but retry an invalid probe on the serialized fsd mount/recovery path. Test that a second successful probe recovers from an initial timeout. |
| P2 | [Slide input](../bin/slide.c#L425) can advance scoring before the [main loop admits a note](../bin/slide.c#L476). A crowded note window or delayed frame can lose held, on-pitch credit for a note that is only loaded afterward. | Admit/evict notes before scoring each event interval, or drain timestamped events in order after preparing the scoring window. Test a held note admitted late under a full window. The existing timestamp-wrap regression covers a different case. |
| P2 | [NXE loading](../kernel/exec.c#L168) allocates data/BSS before taking the XIP lock, letting queued loaders pin RAM while the active loader may still need its RAM fallback. | Take the lock before reserving the initial image, and still reserve it before touching APROM. Release the lock on early ENOMEM. Add a concurrent-launch memory-pressure regression. |
| P3 | A [gray LCD transfer failure](../kernel/console.c#L303) clears the launcher and exits, but the [monochrome fallback](../kernel/console.c#L608) only runs when gray startup is refused synchronously. A transient error can leave the display blank until the next refresh; repeated gray failures can keep skipping mono. | Mark asynchronous gray failures and have the next daemon poll render in mono before retrying gray. A one-shot timeout test should cover the transition. |
| P3 | [Safe-save staging](../lib/savefile.h#L53) does not skip candidates equal to a new destination. If the destination does not yet exist and matches a proposed temporary filename, writes reach the final name before publish. | Skip candidates equal to the normalized destination; test with an absent destination. Existing destinations are guarded by exclusive create. |
| P3 | [wget body error reporting](../bin/wget.c#L308) maps every I/O error to “connection closed early,” including local output errors that [the writer propagates](../bin/wget.c#L213). | Keep output errors distinct from a short network body and test both diagnostic paths. |

## Test and compatibility follow-up

- The [editor unit test](../tests/host/test_ed.c#L28) uses a direct-write
  save stub, not the production `ed` staging helper. Keep the editor-core
  tests and add an integration test that calls production save with close
  failure and a pre-existing destination.
- The [Slide stack check](../tests/host/test_games.py#L305) does not cover
  all frames in the new input callback path. Include callback, scoring,
  and device-call chains and measure stack high water on the board; the
  result is a coverage gap, not proof of overflow.
- The [grayscale SDK header](../sdk/include/nngray4.h) removes the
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
