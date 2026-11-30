# 2026-10-20 second code review

This round follows the earlier fixes and the `launch` implementation. It
reviewed the kernel, drivers, file systems, network, shell, loadable programs,
SDK and host tools. Clang's static analyzer ran on the project's 96 C
translation units, and the fixes were verified with fault models, UBSan, host
integration tests and the NUC140 itself. The upstream littlefs is unchanged
and was checked on the RAM flash model.

## Fixes

| Problem | Fix and effect |
| --- | --- |
| Finished background jobs were reaped only by the lowest-priority idle task; with the CPU kept busy they could hold memory and devices indefinitely | The existing kd now reaps detached zombies every 50 ms, with no new task or resident buffer. |
| When a standalone program ended, logins could reopen before its children had released the shared image and heap | `launch` gained a cleanup phase: logins resume only after every user task without a terminal has been reaped; it reuses the existing state variables. |
| TCP writes and the W5500's wait for SEND_OK did not check for cancellation | Both waits check for it; a cancelled connection is closed at once instead of waiting for the send and the FIN. |
| A shared socket's write lock could not be cancelled; dropping a run of UDP packets from other sources could also delay cancellation | The write lock is cancellable and UDP checks each round, reporting EINTR. |
| A cancelled program returning straight from main could report success | Ending a task makes every cancelled user task report 130. |
| A null or empty path, or a zero-length output buffer, caused bad accesses | Path normalization checks its arguments first; `chdir(NULL)` and `chdir("")` report ENOENT, and nothing is written to too small an output buffer. |
| `/dev` and `/proc` ignored O_DIRECTORY, so a failed directory open could take the LCD or the input device | ENOTDIR is reported before a device is claimed or `/proc` text is allocated. |
| spawn did not check for a null request, a null argv or null string pointers in it | It reports EINVAL instead of dereferencing them. |
| printf's width parsing could overflow a signed integer, a negative `*` width was not left-justified, and output errors were ignored | Width overflow and INT_MIN are checked and negative widths are supported; the first write error is kept, later writes stop and a negative value is returned. |

The built-in `sysctl -h` help and error messages were shortened so 24 KiB of
XIP space remains after the fixes; no function or setting was removed. The
SDK documentation now also says that system calls and the library share the
program's stack, so it must be sized for the deepest call and local arrays.

## Verification and limits

| Item | Result |
| --- | --- |
| Firmware | 106476 bytes; CRC-32 `526aefad`; installed on the NUC140 through the existing bootloader |
| Host tests | 104585 custom checks, 60 shell integration tests and 6 remote-server tests pass |
| Board tests | 149/149: 17 new, 37 launch, 62 main regressions, 18 in-depth, 15 extra |
| Cancelling a stuck TCP write | about 0.089 s from SW_INT to the standalone program ending; the heap fully recovers |
| Resources | static 2880 B, MSP 512 B, heap 12992 B, XIP 24576 B, the same as before the changes |

With one ordinary telnet shell, the free heap and the largest free block are
both 7352 B. `launch` still passes its tests for the 1840 B saving and for a
6000 B buffer, which fails to allocate otherwise, being allocated and checked
in standalone mode. The final check compared the original settings, the
`/home`, `/usb` and `/etc` listings and the contents of the 12 files the tests
overwrite; `/etc/rc` is absent again, as it was, and the temporary test
programs were removed. Details are in
[final-health.json](audit-2026-10-20-round2/final-health.json).

The test results, firmware identification and the board's final state are in
[the evidence folder](audit-2026-10-20-round2/). `regressions-before.json`,
`cancel-before.json` and `stdio-before.log` keep the failures from before the
fixes. The new board test confirmed reaping under load three times in a row,
and tested a TCP peer that never reads.

The static analyzer still reports 41 warnings, mostly output structures
written through SVC that it cannot follow, plus model limits around the
editor's initialization invariants and the automatic cleanup when a program
exits. The paths concerned were checked by hand; a clean analysis is not
taken as proof that there are no bugs. The Cortex-M0 has no MPU, so any bad
pointer can still corrupt the whole system; these argument checks are not
memory isolation.

The first two versions of the new integration test program had too little
stack: they tripped the stack guard of the test's main program and of its
sending child respectively, and the board restarted. The fault records are
kept as `probe-stack-incident*`. The final test program uses 2048 B and its
sending child 1536 B; no stack of the system or of the existing games grew.
The board failure from before the driver fix is also kept: it shows that a
cancellation check in net_send alone does not cover the W5500's inner wait.
The final verification started from a clean restart.

Deliberate HardFault, watchdog timeout and power-loss update tests were not
repeated. These results do not replace a long stress test once real games
are finished.
