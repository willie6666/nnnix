# Firmware and testing

Run commands from the repository root. See the [build requirements and wiring](../README.md#building-and-running)
and the [user guide](USER_ENV.md) for using the board after it boots.

## Standard and compact firmware

| Image | Build | Flash through Nu-Link | Inspect (resets the board) |
| --- | --- | --- | --- |
| Standard | `make all` | `make flash` | `make status` |
| Compact | `make compact` | `make flash-compact` | `make status-compact` |

`make all` builds the standard image at `build/nnnix.bin` and the NXE
programs at `build/bin/`. `make compact` builds `build/compact/nnnix.bin`
with link-time optimization, builds the same NXEs, and checks that the Vox
slot fits above the firmware in APROM. It does not install anything.
`make size` reports the standard budget; `make compact` reports the compact
budget. Slot sizes include alignment and headers, and fitting the slot
does not guarantee enough free RAM at run time. Use the launcher or
`launch vox` to free the shell's RAM.

To check that the standard build still reserves enough APROM for Slide,
run `python3 tools/nnsize.py --require slide build/nnnix.bin` after
`make all`. The compact build automatically checks the Vox slot.

Both profiles load `mkfile`, `sum`, `sysctl`, `netstat`, `nc`, `ntpdate`
and `date` from `/bin`. The compact profile omits diagnostic transfer
benchmarks, the raw SPI flash dump, scheduler demos and fault-injection
commands. The SDK ABI is the same.

The compact profile does not listen on TCP port 5000 by default. Telnet,
HTTP file transfer and network firmware updates do not need that listener.
Use standard firmware for the full board suite. To build compact with
TCP diagnostics but without enforcing the Vox size check:

```sh
make COMPACT_DIAG=1 build/compact/nnnix.bin
```

This replaces the same compact artifact. Pass `COMPACT_DIAG=1` again to
`make status-compact` when inspecting a board running that variant. Running
`make compact` without the flag restores the default build. With the flag,
`make compact` and `make flash-compact` still enforce the Vox size check.

## Installing or inspecting

When upgrading from a standard image that had those seven commands built in,
install the new programs while the old firmware is still running, before
flashing and rebooting. In particular, `/etc/rc` may use `sysctl` or `ntpdate`
on its first boot. Build with `make all`, then run:

```sh
python3 tools/nnupdate.py --host BOARD_IP --bin build/bin
```

This command alone does not flash or reboot. Do not pass the firmware image
in the same invocation for this migration: a combined update installs
`--bin` after the reboot. On a fresh littlefs, install the programs after
first boot. Boot and recovery commands such as `cat`, `dmesg`,
`ifconfig`, `service`, `mkfs` and `fwupdate` remain available without `/bin`.

- `make flash` and `make flash-compact` program APROM over Nu-Link, verify,
  reset and run. They do not program CONFIG0, LDROM or the SPI filesystem.
  Cancel an unwanted staged firmware update with `fwupdate -c` before
  flashing if the bootloader is enabled.
- `make status` and `make status-compact` reset the board and use addresses
  from the matching local build. They are not live, non-disruptive queries.
- On Linux with Nu-Link access already granted, prefix the Nu-Link command
  with `NNNIX_OPENOCD_NO_SUDO=1`. This makes OpenOCD use the current user's
  permissions, without a fallback to sudo. It does not grant USB access
  and does not change the root requirement for network namespaces.
- Install programs separately with `python3 tools/nnupdate.py --host BOARD_IP --bin build/bin`,
  or install one with `python3 tools/nncp.py --host BOARD_IP put build/bin/vox.nxe /bin/vox`.
  Both commands use HTTP; `nnupdate.py` uses Telnet to check the board and
  run update commands. Pass an image to `nnupdate.py` only for an intended
  firmware update on a board with the LDROM bootloader enabled. See [Firmware updates](USER_ENV.md#firmware-updates).
- Install or refresh optional command help with
  `python3 tools/nnupdate.py --host BOARD_IP --help-dir help`.
  This can run alone or with `--bin build/bin`. It stores the text in
  `/usr/share/help` on littlefs and does not stage firmware or reboot.
  See [Command help](USER_ENV.md#command-help).
- Keep Telnet, HTTP and TCP diagnostics on a trusted LAN. They do not
  authenticate clients.

## Tests without or with a board

`make host-test` runs unit tests, fault models, synthetic media and network
fixtures, and local simulators. It does not contact or flash the board.
Use `make host-test VOX_CAPTURE_DIR=build/mc` to also replay a local capture;
that directory must contain both nonempty `capture.bin` and
`capture.events`. Host tests do not establish physical LCD response,
audio timing, peripheral behavior or power-loss recovery on a real board.

`make test` is the Linux on-target suite. It flashes the **standard** image
and runs checks that can reset the board, modify test files and intentionally
trigger faults. Connect Nu-Link and the kernel serial log (by default
`/dev/ttyUSB0`). Cable a spare Ethernet adapter directly to the W5500.
The suite temporarily moves the adapter into a private network namespace,
so the adapter must have no IPv4 address and must not carry the default
route. The default interface is `eth1`; use
`sudo python3 tools/nntest.py --flash build/nnnix.bin --iface ADAPTER` after
building `make all sdk` to choose another adapter.
Do not run it on a board or interface in use. Record the image or revision
and the checks actually run when reporting a partial board smoke test.
