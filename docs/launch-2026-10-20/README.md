# launch verification records

This folder holds the host and board verification records of the final
106476-byte firmware (CRC32 `57789967`). The feature and its use are described
in [the report](../LAUNCH_2026-10-20.md).

- `launch-results.json`: 37/37, including resource use without a shell,
  background jobs and the boot handoff.
- `board-results.json`: 62/62, the existing SDK, XIP, network, audio/video,
  USB, keyboard/mouse and shell regressions.
- `deep-results.json`: 18/18, cancellation, disconnection and redirection.
- `extra-results.json`: 15/15, LCD/USB nested scripts and resource recovery.
- `final-health.json`: the final settings, network, heap, stacks, file
  listings and TX byte check.
- `final-host-tests.log`: 104528 checks, 60 shell cases, 6 remote-server cases.

The test drivers use the project's `tools/nntest.py` and `tools/console.py`,
run from the repository's root with `PYTHONPATH=tools`, and write to
`build/launch-2026-10-20/`. The probes are built with the SDK's Cortex-M0,
ROPI/RWPI settings and the loader's default 1024 B stack. `oom.c`'s valid
8192 B of bss is used to confirm the ENOMEM rollback in the preparation phase.

`deep-board.py` checks the completion of a redirected wait on a newly started
sleep job: the previously killed job may already have reported completion at
an earlier prompt, so the notice cannot be assumed to appear at a later wait.
`launch-board.py` checks the total free memory and the coalescing after logout
separately; another resident shell may split the free space.

The existing fixtures were backed up before the run and compared byte by byte
afterwards. `/etc/rc` did not exist before and was deleted after the tests;
the backups and the old firmware stay in the ignored build folder, not here.
Back up the board's fixtures before reproducing the tests. `before.json`
records the board's state before the feature was added; `install-final.log`
and the UART log record the final installation.

Keyboard, mouse and SW_INT were injected through the diagnostic API. No
deliberate crash, watchdog, power loss, interrupted update or physical
unplugging was tested.
