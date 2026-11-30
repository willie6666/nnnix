# 2026-10-20 board verification data

For [the review and fixes report](../../REVIEW_2026-10-20.md). The installed
image is 105,800 bytes, CRC-32 `ffe12e25`; 106/106 board checks pass.

- `update-serial.log`: the UART log of staging from the old kernel, and the
  LDROM writing and verifying the new APROM.
- `board.log` / `board-results.json`: 62/62 main regressions.
- `deep.log` / `deep-results.json`: 18/18 cancellation, redirection,
  disconnection and console off.
- `extra.log` / `extra-results.json`: 15/15 nested scripts and LCD bitmaps.
- `targeted.log` / `targeted-results.json`: 11/11 targeted regressions of this
  round, including the two NXE probes' 693 division and 14 USB assertions. The
  partial byte counts of cp/mv show that the cancellation came before the
  destination was fully written.
- `division.c` / `usbflags.c`: the probe sources; division's expected table
  comes from host integer arithmetic, and on the board it calls the kernel
  helpers in the SDK library table.
- `self-update-serial.log`: the new kernel staging the same image and
  restarting; the APROM CRC matched, so the rewrite was skipped.
- `before.json` / `after-install.json` / `final-health.json`: version, memory,
  settings and the final state.
- `fixture-restoration.json`: the byte-by-byte comparison of the fixtures
  before and after the tests.
- `*-board.py`, `board-check.py`, `targeted.py`, `finalize.py`: the drivers
  used in this round.

The tests run from the repository's root with `PYTHONPATH=tools`, one after
another, since they share the serial port, the LCD and the test network; they
cannot run in parallel. The drivers write to `build/board-review-2026-10-20`.
The probes use the same Cortex-M0, ROPI/RWPI and sdk/nxe.ld flags as
sdk/Makefile, link sdk/crt0.c and are turned into NXE with tools/mknxe.py. The
remote test peer uses port 24461. `finalize.py` needs the
fixture-manifest.json and fixtures/ backup created by its own run; do not
replay this round's JSON listing as the next run's user file state.

The full 2 MiB SPI flash backup and the old firmware extracted from the update
area are `build/board-review-2026-10-20/spiflash-before.bin` and
`firmware-before.bin`. These user data backups are not in Git.
`prior-image.json` records the old image's size and CRC.

No deliberate crash, watchdog, power loss during installation or physical
unplugging was tested; HID, keypad and SW_INT were injected as diagnostic
events. Malformed packets, faulty SPI replies and sequence wraparound are
covered by the host fault models.
