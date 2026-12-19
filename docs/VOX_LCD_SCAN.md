# Vox: keeping the LCD phase alive during Flash I/O

Vox produces two planes for the 128×48 world view. The NUC140 display
still presents the same three Bayer-shifted 1-bit pictures in turn, at
10,549 µs per phase; neither the ray resolution nor the four shades
change. Previously one cooperative routine drew the view and UI. A
blocking read could leave a single high-contrast phase on the LCD while
walking. Faster game frames alone do not keep this deadline.

With the new LCDSCAN call, TIMER1 refreshes the world pages from the last
complete pair of planes per page. A seventh pair (128 bytes) stages
one page at a time: the game only publishes the index after both planes
are ready. The same crosshair and phase tables are used. Text, inventory
and other overlays remain on the foreground path and use the current
timer phase; timing of those pixels is still foreground-dependent.
Earlier firmware falls back to the cooperative renderer.

The interrupt is lower priority than audio, UART and SysTick. Foreground
LCD transfers mask only TIMER1 until the SPI transaction is finished.
The console deactivates the scan on release or owner exit, even for a
shared file descriptor. The game unbinds before freeing its plane buffer.
The scan uses TIMER1 HCLK, separate from the audio timer, per the
[NUC140 reference manual](https://www.nuvoton.com/resource-files/TRM_NUC130_NUC140%28CN%29_Series_EN_Rev2.05.pdf#page=145).

## Verification and integration constraints

- Host SPI test: all three phases compared byte-for-byte against Bayer
  duty and original crosshair math; plane pairs switch atomically,
  invalid slot indices are ignored, and stopping the mode stops scanning.
- Host game simulator: real loopback protocol packets and a walking
  fixture. During each artificial 34-ms Flash stall the simulated timer
  continues to publish at least three phases, with 10–11 ms between
  integer-millisecond timestamps. The legacy path is separately tested.
- Cortex-M0 build checks the 1,280 B application stack budget. This isn't
  a measurement of physical scan, interrupt jitter, or LCD appearance.
- The full build measured 95,588 B of firmware and 37,892 B of NXE text
  on Mac LLVM. It requires a 38,400 B XIP slot (512 B rounding including
  the slot header), but this firmware offers 35,328 B. The full software
  cannot be released to the board as-is; saving six XIP pages is still
  necessary. A test-only UI-light image fits, but must not replace the
  actual game. Hardware testing is separate from the simulator tests.

## Board replay (2026-12-19)

On NUC140VE3CN, an isolated protocol-47 replay loaded the same 49-column
fixture as the earlier FPS experiment. The hardware diagnostic omitted
inventory interactions and the legacy synchronous scan fallback, but
used the same world sampling, textures, cache, and timer as this branch.
The console scrollback was disabled for the trial only. This diagnostic
fit in XIP; it is not a candidate to replace Games → Vox.

| 6.5-second walk | FPS | p95 frame time | World phases sent | Timer IRQs over 0.5 ms late | Largest phase gap |
|---|---:|---:|---:|---:|---:|
| 1 | 7.51 | 154 ms | 619 | 0 | 11 ms |
| 2 | 7.48 | 157 ms | 621 | 0 | 11 ms |

The stationary run and turning run also logged no late IRQs. These are
counter/timing measurements and per-pixel simulator comparisons, not
optical verification of the physical panel. The initial two diagnostic
attempts failed before gameplay with the deferred loader's -12; the
slimmer diagnostic and the scrollback change were both in effect in the
successful runs, so this does not isolate which condition triggered -12.
