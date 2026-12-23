# Firmware and testing

Run commands from the repository root. See the [build requirements and wiring](../README.md#building-and-running)
and the [user guide](USER_ENV.md) for using the board after it boots.

<a name="standard-and-compact-firmware"></a>

## Standard and Diagnostic firmware

| Profile | Purpose | Image | Build | Flash through Nu-Link | Inspect (resets the board) | Size report |
| --- | --- | --- | --- | --- | --- | --- |
| **Standard** | Daily use, including Vox | `build/compact/nnnix.bin` | `make standard` | `make flash-standard` | `make status-standard` | `make size-standard` |
| **Diagnostic** | Full board tests and debugging | `build/nnnix.bin` | `make diagnostic` | `make flash-diagnostic` | `make status-diagnostic` | `make size-diagnostic` |

These are new names for the existing builds. Older docs called today's
Standard **compact** and today's Diagnostic **standard**. Artifact paths
and build identifiers such as the `-compact` suffix have not changed.
`make compact`, `make flash-compact` and `make status-compact` still select
Standard. Bare `make`, `make all`, `make flash`, `make status`, `make size`
and `make test` still select Diagnostic. Prefer the explicit names so it's
clear which profile you are using.

Both builds produce the same NXEs in `build/bin/` and load `mkfile`,
`sum`, `sysctl`, `netstat`, `nc`, `ntpdate` and `date` from `/bin`.
The SDK ABI is the same. Both profiles use link-time optimization; Standard omits
diagnostic transfer benchmarks, the raw SPI flash dump, scheduler demos,
fault-injection commands, minute-by-minute driver counters and audio ISR
timing traces. Playback, timeouts, error reporting, and `/proc/meminfo` remain
available in both profiles. Standard's larger XIP region fits Vox. It also fits
Slide and its separate picker while both programs are loaded. Vox nearly
fills it, so its address form is a separate program that ends first.
`make standard` checks these cases. Slot sizes include alignment and headers.
A slot that fits does not guarantee enough run-time RAM: start from the
launcher or use `launch PROGRAM` to free the shell's RAM. The
`size-standard` target reports the combined Slide and picker XIP footprint. When updating an older
installation manually, install `/bin/picker` before replacing `/bin/slide`;
the old `/bin/slidepick` is no longer used and can be removed.

`head` and `tail` now share `/bin/head`. Run `make programs` first to
clear an old generated `build/bin/tail.nxe`; installation does not delete
an existing `/bin/tail`. To reclaim that file's storage, install the new `/bin/head`
and `/bin/nsh`, start a new Standard shell (or boot the updated Diagnostic
firmware), and remove only the old stock `/bin/tail`. Keep a custom
`/bin/tail`, or the stock file if you still use an older Diagnostic
image. A real `/bin/tail` takes precedence; with no file, the new shell
runs `/bin/head` in tail mode for both `tail` and `/bin/tail`.

Diagnostic listens on TCP port 5000. Standard does not listen there by
default; Telnet, HTTP file transfer and network firmware updates don't
need that listener. Use Diagnostic for the full board suite. To build
Standard with TCP diagnostics but without enforcing the Vox size check:

```sh
make COMPACT_DIAG=1 build/compact/nnnix.bin
```

This replaces the same Standard artifact. Pass `COMPACT_DIAG=1` again to
`make status-standard` when inspecting a board running that variant.
Running `make standard` without the flag restores the default build.
`make COMPACT_DIAG=1 standard` and `make COMPACT_DIAG=1 flash-standard`
still enforce the Vox size check.

Cold NXE loads validate the source before evicting inactive APROM cache
entries, then validate the bytes streamed during the installation. If the
backing file becomes unreadable or changes after preflight, the new program
is not started, but evicted inactive entries may have to be rebuilt from
their original files. A failed load does not overwrite active images.

For a single report covering both profiles and all NXEs, run
`make standard diagnostic boot`, then `python3 tools/nnbudget.py`. Use
`--write baseline.json` before a change and `--base baseline.json` afterwards.
The host CI does the same comparison against its base revision when
available. These are linked sizes, heap capacity and stack reservations,
not measurements of heap usage, stack watermarks, SPI timing or interrupt
latency.

## Installing or inspecting

Standard starts in the menu by default, unless the boot script chooses
a different console mode. Its full shell is the loadable `/bin/nsh`
on littlefs; Diagnostic still has a built-in shell. Standard runs the
existing `/etc/rc` through the installed shell; no script migration is
needed. Keep `/etc/rc` unchanged, and install any commands it uses before
the first Standard boot. If the shell cannot load, the boot script is
skipped and the board keeps its default settings.

### First install or upgrade to Standard

1. Run `make standard` to build the image and current programs. On a fresh
   board, or if you cannot use Telnet and HTTP on the installed firmware,
   first boot Diagnostic (`make diagnostic flash-diagnostic`). Leave the
   littlefs partition intact when recovering existing files.
2. With the previous working firmware still running, install the package:

   ```sh
   python3 tools/nnupdate.py --host BOARD_IP --bin build/bin
   ```

   This installs `telnetio.nxe` as `/bin/telnetio`, `httpd2.nxe` as
   `/bin/httpd2`, and `nsh.nxe` as `/bin/nsh` (last), with exact readback.
   Older `/bin/httpd` and `/bin/httpio` are left in place for old firmware. The command does not
   flash or reboot. An older image with a built-in shell keeps using that
   shell even after the new file is installed.
3. Run `make flash-standard` only after installation succeeds. Use Console
   from the menu or connect through Telnet, then run `uname` to check the
   new image. Start Vox from Games, or use `launch vox` to leave the
   current shell before loading it. Other open shells still hold their
   XIP slot. If the menu says “App space in use”, close other Console or
   Telnet sessions and retry. A deferred launch that fails is shown in
   the menu and logged; a Telnet user can reconnect and run `dmesg`.

For an LDROM network update, `nnupdate.py build/compact/nnnix.bin --bin build/bin
--host BOARD_IP` installs the package **before** reboot. The updater
checks the required shell, native modules and their placement budgets.
It holds `/.nnupdate-lock` across the reboot to serialize cooperating
hosts. After a crash, ensure no updater is still running before clearing a
stale lock with `rmdir /.nnupdate-lock` on the board. If a killed process
left the temporary HTTP listener enabled and you are finished transferring
files, use `service httpd stop`. If the upload fails before reboot, no new
firmware has booted.

The guarded file operations used by File Manager and the graphical editor
require current firmware and matching `/bin/picker` and `/bin/edit`. Install
them together when upgrading. Do not use older copies of these programs to
work around a rejected disk change, and do not use the updated apps for USB
writes until the matching firmware has booted.

### Recovering the shell

If Standard cannot start `/bin/nsh`, the basic `rescue$` prompt is not
the full shell: no variables, quoting, redirection or scripts, and only
`ls`, `cp`, `rm`, `mkdir`, `dhcp`, `service`, `help` and `exit`. With a
prepared USB drive, copy `nsh.nxe` to the drive as `NSH.NXE`, then type
`mkdir /bin` and `cp /usb/NSH.NXE /bin/nsh` in rescue. Exit and reopen
Console (or reconnect) to use the full shell; reboot to run the boot
script. From rescue, `service httpd start` is available if `/bin/httpd2`
is intact. The boot script has not run, so the board has its built-in
address; `dhcp` asks for one on the LAN and the console log shows it.
If HTTP is reachable and `/bin` exists, another option is
`python3 tools/nncp.py --host BOARD_IP put build/bin/nsh.nxe /bin/nsh`.
If neither recovery route is available, flash Diagnostic and repeat the
normal install. Do not format littlefs just to restore the shell.

### Board tools

- `make flash-standard` and `make flash-diagnostic` program APROM over Nu-Link, verify,
  reset and run. They do not program CONFIG0, LDROM or the SPI filesystem.
  Cancel an unwanted staged firmware update with `fwupdate -c` before
  flashing if the bootloader is enabled.
- `make status-standard` and `make status-diagnostic` reset the board and use
  addresses from the matching local build. They are not live, non-disruptive
  queries. When calling `tools/board_status.py` directly, pass `--standard`
  or `--diagnostic`. The script defaults to Diagnostic, and its old
  `--compact` option still selects Standard.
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
- HTTP PUT uses private upload slots and commits complete files by rename.
  On the first processed request after enabling HTTP, it only reclaims
  exact slots bearing the server's littlefs ownership marker. Old temp
  filenames and files left by a cut before marker creation are not
  presumed safe to delete. The USB editor recovery journal is not
  accessible over HTTP.
- Keep Telnet, HTTP and TCP diagnostics on a trusted LAN. They do not
  authenticate clients.

## Direct Ethernet and internet sharing on macOS

When the Ethernet adapter is connected directly to the NUC140 and the Mac
uses Wi-Fi (or a separate Ethernet interface) for internet access, use:

```sh
networksetup -listallhardwareports
./tools/nnmacshare.sh status ETHERNET_IF BOARD_MAC UPLINK_IF
sudo ./tools/nnmacshare.sh start ETHERNET_IF BOARD_MAC UPLINK_IF
```

Replace the placeholders with the direct USB Ethernet interface (for example,
`en5`), the board MAC shown by nnnix `ifconfig`, and the Mac uplink
(default `en0`). Use this on a dedicated cable only, not on a shared LAN.
Turn off macOS Internet Sharing before starting. The helper runs in the
foreground, offers DHCP only to that MAC on the selected interface, and uses
`172.31.252.0/24` for the direct link. It refuses an overlapping route, another
DHCP server, or an already configured Ethernet interface.

Leave the terminal open, then run `dhcp` and `ifconfig` on the board. The Mac
gateway should be `172.31.252.1` and the board should get an address from
`.10` to `.30`. Use `host example.com` to check DNS. Press Ctrl-C in the Mac
terminal to stop and remove the temporary interface address and NAT rules.
The helper does not replace `/etc/pf.conf` or `/etc/bootpd.plist`.

## Integrity checks and limits

A warm XIP launch verifies the source NXE text and relocation CRC as well as
the occupied APROM slot. A cache hit still avoids erasing and programming
APROM, but reads the source; a damaged source is not accepted just because
an earlier copy is cached.

LDROM checks the stored recovery payload. With a completed update record
and valid APROM vectors, it reports an APROM checksum mismatch but does
not restore over that image: Nu-Link may have deliberately installed a
different firmware. A staged update can still be retried, and invalid
vectors can still trigger recovery. This is integrity checking, not image
authentication.

Diagnostic `/proc/meminfo` adds heap exhaustion, fragmentation and worst
allocation-list scan counters. These are build/runtime diagnostics, not
measurements of maximum interrupt latency. The mutex implementation does
not provide priority inheritance; the host contention test documents its
wake and cancellation behavior without claiming a real-time bound.

USB guards rely on connection events the CH376 controller reports. The
host models cover observed media changes and close/write failures; they
cannot establish physical hot-swap behavior, power-loss timing or on-board
stack high-water marks.

DHCP builds packets directly in the W5500. An interrupted write discards
the pending datagram and the next attempt opens a fresh socket. DHCP does
not report a lease as bound until its address is accepted and applied.
The client deliberately keeps broadcast renewal and limits lease duration
to 20 days for rollover-safe timers. A static address set while the chip
is absent is saved in RAM for the next attachment; a failed live register
update reports an error and restores the last accepted configuration.

The SPI bus serializes pin changes with active bus transactions. W5500
operations distinguish controller generations after observed resets or
unplug events. The host tests simulate those observations; they cannot
detect or qualify a glitch invisible to the controller and poll probes.

## Tests without or with a board

`make host-test` runs unit tests, fault models, synthetic media and network
fixtures, and local simulators. It does not contact or flash the board.
Use `make host-test VOX_CAPTURE_DIR=build/mc` to also replay a local capture;
that directory must contain both nonempty `capture.bin` and
`capture.events`. Host tests do not establish physical LCD response,
audio timing, peripheral behavior or power-loss recovery on a real board.

`make test` is the Linux on-target suite. It flashes the **Diagnostic** image
and runs checks that can reset the board, modify test files and intentionally
trigger faults. Connect Nu-Link and the kernel serial log (by default
`/dev/ttyUSB0`). Cable a spare Ethernet adapter directly to the W5500.
The suite temporarily moves the adapter into a private network namespace,
so the adapter must have no IPv4 address and must not carry the default
route. The default interface is `eth1`; use
`sudo python3 tools/nntest.py --flash build/nnnix.bin --iface ADAPTER` after
building with `make diagnostic sdk` to choose another adapter.
Do not run it on a board or interface in use. Record the image or revision
and the checks actually run when reporting a partial board smoke test.
