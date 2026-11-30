# LCD timing comparison and nanoDLA measurements

This round updated the NUC140 firmware, installed `lcdphase` and captured the
LCD's SPI. **The evidence supports "the host sends complete data on time"; it
does not show directly that the panel's scan uses every intermediate state,
and the crystal's optical response was not measured.**

## Wiring and tools

The nanoDLA's USB goes to the NanoPi M6; GND to the NUC140's GND, D0 to GPD8
(CS), D1 to GPD9 (CLK), D2 to GPD11 (MOSI). Only the digital serial interface
is measured; the analyzer cannot be connected to the glass's COM/SEG drive
lines.

According to [the LCD circuit in Nuvoton's manual](https://www.nuvoton.com.cn/export/resource-files/UM_Nu-LB-NUC140_EN_Rev2.0.pdf),
this wiring carries no scan sync signal. The protocol matches the
[UC1601 data sheet](https://www.orientdisplay.com/wp-content/uploads/2022/08/uc1601.v1.0d1.pdf),
but the real controller is still unconfirmed. The data sheet's A0/A1 are two
internal scan settings; 76 and 95 Hz are its nominal values, **not
measurements on this board**. The S9 serial interface only writes, so the
panel's scan position cannot be read through these three lines.

The nanoDLA ran in the fx2lafw-compatible mode described by
[its project](https://github.com/wuxx/nanoDLA), with sigrok-cli 0.7.2.
Sampling first at 24 MHz measured a whole frame at about 4.61 ms and SCK at
about 3.14 MHz; reading the CP210 UART on the same USB hub at the same time
made 24 MHz time out with no data, so the six comparison sets used 12 MHz,
6,000,000 samples = 0.5 s each. Intervals are computed from the analyzer's
nominal sample clock, without absolute time base calibration.

## Six SPI captures

The program set a full black/white cycle of 25,000 µs (40 Hz), 50% each. S0
and S1 keep the same SPI clock and only change the controller setting. Each
word within a CS is 9 clocks, the top bit the command/data flag.

| Capture | Complete CS | Words per CS | CS mean µs | Black / white mean µs | Full cycle mean µs |
| --- | ---: | ---: | ---: | ---: | ---: |
| apo-s0-40 | 40 | 1 | 4.72 | 12501.08 / 12481.99 | 24983.04 |
| apo-s1-40 | 40 | 1 | 4.71 | 12501.39 / 12482.48 | 24983.92 |
| inv-s0-40 | 40 | 1 | 4.86 | 12499.00 / 12480.29 | 24979.29 |
| inv-s1-40 | 40 | 1 | 4.87 | 12500.93 / 12481.81 | 24982.72 |
| ram-s0-40 | 40 | 1048 | 4601.06 | 12501.70 / 12479.85 | 24981.59 |
| ram-s1-40 | 40 | 1048 | 4601.09 | 12501.73 / 12480.05 | 24981.70 |

The six sets hold 240 complete CS periods, 80 of them whole RAM frames; no
transfer was other than a whole number of 9-bit words. Each RAM frame is 24
page/column commands and 1,024 data bytes, with the expected page addresses
and data flags; black and white are all FF and all 00.

- APO: alternates only A5/A4, about 4.7 µs each; the whole picture is not
  resent at each black/white edge.
- INV: alternates only A7/A6, about 4.9 µs each.
- RAM: alternates writing a 1,024-byte black or white frame, about 4.60 ms,
  still shorter than each 12.5 ms half cycle.

APO at 250 Hz (a 4 ms full cycle) was also captured for 0.5 s: 251 complete
words, no format errors, a mean cycle of 3,996.39 µs, black/white about
2,004.69 / 1,991.70 µs. So SPI still keeps up with faster command switching;
that does not mean the panel can show 250 separate black/white cycles.

Each set ran for about 6 seconds. Five had no lateness over 100 µs; RAM S1 was
once 1,870 µs late and reset its time base, next to the kernel's periodic
statistics output. The schedule is not a hard real-time guarantee, and a
half-second capture does not prove zero jitter over long periods. The raw
UART logs are in the same folder.

## How to read "skipped frames"

LCD RAM writes, the internal row-by-row scan and the crystal's change in
transparency are three different things. If two writes fall between two
scans of the same row, the intermediate RAM state may never appear on that
row, and the crystal may not have finished changing either. This can happen
without any SPI failure.

APO and INV, however, do not keep rewriting the picture, and the measured
commands are far shorter than the switching interval. So "SPI had not
finished when the next picture overwrote it" cannot fully explain the
whole-panel flicker. The internal scan running out of step with the external
switching may produce moving bands or slow brightening and darkening; that is
an inference, still to be confirmed with optical measurements or a scan sync
signal. This CS/CLK/MOSI capture alone cannot measure brightness or prove
that the scan phase is locked.

## The new test program

```sh
make sdk
python3 tools/nncp.py --host 192.168.2.214 put sdk/build/lcdphase.nxe /bin/lcdphase
```

On the board's shell:

```sh
launch lcdphase -a            # every 8 seconds: S0/40, S1/40, S1/50, S0/50
lcdphase -m inv -t 10         # A6/A7 inversion for comparison
lcdphase -m ram -t 10         # resending black and white frames for comparison
lcdphase -p 25000 -d 50       # the full cycle in microseconds
```

| Key | Effect |
| --- | --- |
| F | the S0 / S1 scan setting |
| M | APO, INV, RAM in turn |
| Space | the next A/B condition |
| the NUC140 board's keypad 1-4 | one of the four A/B conditions |
| A / D | the full cycle 50 µs longer / shorter |
| Q / E | the full cycle 1 µs longer / shorter |
| Left / Right | a lower / higher rough switching rate |
| Up / Down | the black duty 5% higher / lower |
| USB keyboard 1-4 | 0%, 44%, 56%, 100% black duty |
| USB keyboard 5 | 50% (added in the later write-order version) |
| T | start / stop the automatic rotation |
| Escape / Enter / SW_INT | leave |

`-q` draws no title, for waveform comparisons; otherwise a changed setting
first shows the normal title for 250 ms, left out of the timing statistics.
RAM switching mode refuses any setting with a half cycle under 6 ms, where a
transfer would always overrun. This is a tool for comparing rates and scan
settings; it has no sync feedback and does not lock to the scan.

The program uses a 2,048-byte frame buffer and a 2,048-byte stack. Its stack
peaked at about 704 B, and running standalone with the diagnostic task 3,280 B
of heap remained; afterwards it was back to 7,984 B with nothing left behind.
The new kernel mode cache adds 4 B of static memory; because of heap alignment
8 B less heap is available than in the previous version.

`sys_lcdmode()` now combines `NN_LCD_ALL_ON=1`, `NN_LCD_INVERT=2` and
`NN_LCD_FAST=4`, and only the task holding `/dev/lcd` for writing may use it.
Scan commands are sent only when the setting changes, so A0/A1 are not resent
at every PWM edge. Closing, exiting normally and being killed all restore
A4/A6/A0 and then redraw the terminal.

## Decoding, verification and records

```sh
sigrok-cli -d fx2lafw -c samplerate=12m --samples 6000000 -o lcd.sr
python3 tools/lcd_capture.py lcd.sr --output lcd.json
python3 tests/host/test_lcd_capture.py
```

`lcd_capture.py` uses NumPy to decode 9-bit MSB-first SPI, drops CS periods
cut off at the start or end of a capture, checks page addresses and data
flags, and times commands and whole frames separately. An ordinary 8-bit SPI
decoder setting would mix this board's D/C bit into the data.

Note that sigrok-cli may end a capture when stdin reaches EOF; automated
captures from Python need to keep the pipe open with `Popen(stdin=PIPE)`, as
`scripts/nanodla_capture.py` does, and then `wait()` for the fixed number of
samples. A return code of 0 still needs a check that the output file and
samples exist. PulseView must release the device before it can be used.

Verification: `make host-test`'s 41 C test programs and 7 Python test files
pass, with 240,458 checks in the printed summaries (plus unittest-style
tests); 7 new synthetic waveform tests cover the D/C bit, whole frames,
truncated CS, missing clocks, repeated states and the timing statistics. 15
API probes pass on the board: invalid arguments return 2, Ctrl-C returns 130,
and SW_INT ends the non-default scan and inverted modes. The existing
`graycal` and the WenQuanYi font demo from USB work, and SPI timeouts are
still 0.

The installed firmware is 106,772 B, CRC32 `77454ccc`, written to APROM and
verified by the LDROM bootloader. `/etc/rc` keeps `dhcp`, and the console
stays ask/small.

The raw `.sr` files open in PulseView; the JSON and UART logs are in
[lcd-timing-2026-10-20/](lcd-timing-2026-10-20/). The network was briefly
unreachable before the measurements and recovered after a restart through the
debugger; the cause is unknown, and it is not counted as LCD timing evidence.

## Seen by eye

On 2026-10-21 the user reported the 44% and 56% of RAM/S1/40 Hz as
acceptable, but with a slow diagonal refresh moving left to right. A
comparison keeping this setting and changing only the RAM write order was
added; see [the diagonal refresh test](LCD_ORDER_2026-10-21.md). The banding
is not gone, so whole-panel PWM is not a game default.
