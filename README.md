# nnnix

**NuvotoN NUC UNIX**: a tiny UNIX-like operating system for the Nuvoton NUC140 (Cortex-M0, 16 KiB SRAM,
128 KiB flash) on the NU-LB_002 board.

Goals: three consoles (telnet, LCD + USB keyboard, serial), preemptive multitasking, file systems on SPI
flash and a USB drive, and stand-alone loadable programs. See the
[documentation index](docs/README.md) for user guides and design notes.

## Status

The kernel, shell, file systems, network, loadable programs and network firmware updates are done. Programs
built with the SDK run from `/bin`, in place from the chip's flash: their code is written once into the APROM
above the firmware, so a program takes RAM only for its data and stack. The daily-use **Standard** firmware
keeps even the shell and the Telnet, HTTP and launcher code in `/bin` to leave room for apps such as Vox, a
Minecraft 1.8 client, and Slide, a melody game. An LDROM bootloader installs new firmware sent over the
network (power-loss safe).

```
nnnix$ ls / | grep usb
usb/
nnnix$ hexdump /dev/zero | head -n 2
00000000  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00  |................|
00000010  00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00  |................|
nnnix$ sleep 30 &
[1] 16
nnnix$ jobs
[1] running  sleep
nnnix$ kill %1
[1] done  sleep
nnnix$ dhcp
dhcp: 192.168.1.50/24 from 192.168.1.1, lease 86400 s
nnnix$ ntpdate 192.168.1.1
2026-10-16 14:30:05 +0800
ntpdate: offset 3 s
nnnix$ echo hello | nc 192.168.1.10 7000
```

nnnix runs a shell on the board's own LCD with a USB keyboard, and up to three more over telnet. Files live on
the onboard 2 MiB SPI flash (littlefs) and on a USB drive:

```
nnnix$ ls /
dev/
hello.txt          12
home/
proc/
usb/
nnnix$ mkfile /home/big.bin 32k
32768 bytes in 593 ms (55200 B/s)
nnnix$ cp /home/big.bin /usb
nnnix$ sum /home/big.bin /usb/big.bin
31782b52 32768 /home/big.bin 128 ms
31782b52 32768 /usb/big.bin 225 ms
nnnix$ df
FS      KiB   used   free
/       2048     48   2000
/usb 15343968      8 15343960
nnnix$ cat /proc/tasks
pid name prio state stack_used stack_size cpu_ms
1 idle 7 1 80 384 43374
2 fsd 4 3 1028 1536 780
3 kd 2 3 716 1024 1060
4 nsh 5 3 696 1152 10
```

- Preemptive multitasking: fixed priorities with round-robin among equals (10 ms slice; a preempted task resumes its slice), PendSV switching, 1 ms tick, sleep and timeouts
- Synchronisation: wait queues, mutexes, semaphores (can be given from interrupts); SPI bus lock and CH376S device lock
- System calls: entered with `svc`; the kernel function runs in the caller's own task context, so it may block; user-side interface in `lib/sys.h`
- Terminals: canonical line editing (backspace, Ctrl-U, Ctrl-C, Ctrl-D, arrow keys ignored) over a byte backend
- [LCD launcher](docs/USER_ENV.md#lcd-launcher) in four shades of gray, with an animated boot logo, six icon tiles, games, Video Player, network settings and module diagnostics. Use the board keypad to move (2/8/4/6), select (5) or go back (1); or a USB keyboard (arrows, Space to open, Esc or Backspace to go back); or a USB mouse (a pointer selects what it is over, left click opens, right click or a click on the top bar goes back, the wheel moves).
- Console tty0: onboard 128x64 LCD as a text terminal plus the USB keyboard (Shift, Caps Lock, Ctrl, arrows, auto-repeat); select Console or press Enter to start a shell. Logout releases its RAM and restores the launcher. Two text sizes, 21x8 (5x7 font) and 32x10 (3x5 font): Ctrl+- and Ctrl+=; a scrollback: PageUp/PageDown, Shift+Up/Down ([docs/USER_ENV.md](docs/USER_ENV.md#the-lcd-console))
- Run-time settings (`sysctl`): console off/ask/on, idle logout, telnet session limit, telnetd/httpd on or off,
  watchdog timeout (a hardware watchdog resets the board if the kernel daemon stops running)
- Kernel daemon `kd`: one event loop for the network, keyboard, telnet and diag listeners, the console shell and module supervision
- `launch PROGRAM [ARG...]`: run an NXE without its parent shell; kd starts it after shell/session cleanup and restores logins after exit ([usage](docs/USER_ENV.md#running-without-a-shell))
- SDK file fonts: `libnnfont.a` reads Unicode glyph pixels from compact NNF
  files; `fontdemo` displays WenQuanYi Bitmap Song 12×12 text on the LCD
  ([API, font conversion and demo](docs/FONTS.md)).
- `textinput`: a reusable phone-style editor for English, digits and IPv4 using the nine onboard keys ([usage](docs/USER_ENV.md#textinput-enter-text-with-the-board-keypad), [SDK example](sdk/examples/inputdemo.c))
- `vox`: a Minecraft 1.8 survival client for the **Standard firmware**. It joins a server on the computer (offline mode, no compression), draws the blocks around the player in 3D on the LCD with the animals and monsters among them, and supports mining, fighting, a 36-slot inventory including nine hotbar slots, and keyboard chat ([usage](docs/USER_ENV.md#vox-a-minecraft-18-client), [how it works](docs/VOX.md))
- Four shades of gray on the 1-bit LCD: three pictures a cycle at the panel's 95 Hz scan, used by the launcher,
  the apps and Vox; `nngray4.h` gives SDK programs the same loop, and `grayshow` demonstrates it
  ([method and test programs](docs/GRAYSCALE.md))
- File systems: VFS with `/` (littlefs on the SPI flash), `/usb` (CH376S FAT drive), `/dev`, `/proc`; per-task file descriptors and working directory; littlefs and CH376S work runs in the `fsd` task
- Network: interrupt-driven W5500, socket layer with self re-arming listeners, telnet server with three sessions
- Shell `nsh`: built in `help echo printf ps free uptime dmesg uname sleep clear reboot exit ls cat cp mv rm mkdir rmdir
  touch pwd cd df mkfs fwupdate ifconfig dhcp service test [ true false inc launch`. Loadable programs in `/bin`
  include `mkfile sum sysctl netstat nc ntpdate date wc head tail grep hexdump ed edit play wget host ping remote
  picker textinput snake tetris flappy slide vox clock`. Both support shell redirection `< > >>`.
- M5 shell: quotes/escapes, per-session variables (`set`, `unset`, `env`, `$NAME`, `${NAME}`, `$?`),
  `sh`/`source` scripts and optional `/etc/rc` at boot; streaming `wc head tail grep hexdump`
- Script control flow: `if`/`elif`/`else`, `while`, `break`/`continue`, string/integer/file
  tests and `inc` counters; eight nested blocks, streamed from files with Ctrl-C cancellation.
  Script arguments: `$0`-`$9`, `$#`, `"$@"`, `shift`, with separate lists for nested files.
  Examples are in [`examples/scripts`](examples/scripts).
- HTTP transfers: TCP port 8080, GET/PUT under `/home`, temporary-file uploads committed by atomic rename;
  `tools/nncp.py` transfers binary files with no third-party host dependencies
- Pipes (`a | b | c`), background jobs (`&`, `jobs`, `kill`, `wait`) and Ctrl-C
- `ed` line editor; `date` with the on-chip RTC on the 32.768 kHz crystal, `/etc/tz`, `ntpdate`
- Loadable programs (`sdk/`, [sdk/README.md](sdk/README.md)): NXE files built position-independent
  (`-fropi -frwpi`: code PC-relative, data through r9). The loader keeps their code in the APROM above the
  firmware (the size is reported by `make size-standard` or `make size-diagnostic`; see `kernel/xip.c`), written once and found again by its CRC after a reboot, checked
  against the CRC of what was written each time it is used, oldest
  first giving way to new ones but never while running; with no room left the code goes to RAM. Data and bss
  get RAM per run; the C library is the firmware's own (a function table), so `hello` needs 24 bytes of RAM
  besides its stack
- Pictures and videos on the LCD ([docs/NNV.md](docs/NNV.md)): `/dev/lcd` gives a program the display as a
  1024-byte frame (the console text returns when it closes), `/dev/audio` plays 8 kHz sound on the buzzer
  (PWM on PB11, timer interrupt), `/dev/adpcm` the same from NNV's ADPCM records, decoded in the interrupt; `tools/mknnv.py` converts pictures and videos through ffmpeg into NNV, a
  delta-coded format of our own with optional ADPCM sound; `play` shows them (all of Bad Apple at 30 fps;
  `play -s` adds the sound, though the buzzer carries rhythm far better than pitch); `nc -l 1234 | play`
  plays a video streamed over the network (all of Bad Apple: 0 frames late); `remote` shows a GNOME
  computer's screen (`tools/nnscreen.py`) and works it with the board's keyboard and mouse
  (`tools/nninput.py`); start `python3 tools/nnremote.py PORT` on the computer,
  then `remote COMPUTER-IP PORT` on the board (or `launch remote -i` for keypad entry); the board's keypad zooms in at the pointer,
  and keypad **1** toggles relative mouse motion for programs that lock the pointer (**R** on the LCD)
- Input for programs (games): `/dev/input` gives one program the USB keyboard and mouse and the board's 1-9
  keypad as press/release events (`sdk/examples/keys.c`); the board's SW_INT button ends the program
  holding the keys or the display, even one stuck in a loop
- Binary output in scripts: built-in `printf` supports byte escapes and `%B`
  (numeric byte 0-255). `sh /home/nsh-examples/raw-box.sh` generates a frame
  with `if`/`while`, then writes it through `cat ... > /dev/lcd`; Ctrl-D,
  Ctrl-C or SW_INT restores the console. No LCD-specific command is needed.
- Games on the LCD: `snake`, `tetris`, `flappy` and `slide` (`bin/`, sharing `bin/game.c`), with the keyboard,
  mouse or keypad; they also run on the host with a simulated clock and screenshots (`tests/host/game_sim.c`).
  `slide` plays melodies converted from trombone-game charts by `tools/mkslide.py`, from a gray menu of
  folders and songs kept in `/etc/slide` (a picker adds them)
- Firmware updates: `fwupdate FILE` (or `tools/nnupdate.py` from the NanoPi) stages an image in the SPI flash;
  the LDROM bootloader (`boot/`) installs it and repeats an installation that a reset or power loss cut short
- Network: `ifconfig`, a DHCP client with lease renewal in the kernel daemon, `netstat`, `service` (telnetd,
  httpd), `nc` (TCP/UDP, client/server); sockets are files for programs (`socket`, `connect`, `listen`);
  `ping` (ICMP Echo, IP address or DNS name), `host` (DNS lookups) and `wget` (HTTP downloads with redirects and chunked replies) as programs
- Memory: first-fit kmalloc with coalescing, long-lived blocks (login shells) from the top of the heap; each
  task's struct shares its stack's block; the boot runs on a temporary stack in the heap, so the main stack only
  needs room for interrupts; task stacks get red-zone and canary checks and an overflow panics
- Crash records: HardFaults and panics are saved in `.noinit` and reported after the reboot; the boot log shows the reset cause
- Drivers: CH376S (USB drive, FAT), W5500 (hardware TCP/IP), CH9350 (USB keyboard/mouse, interrupt-driven receive)

### Tests

`make host-test` runs unit tests, fault models, simulators of the games, the apps and Vox, and the Python tools'
tests on the build machine, without a board. `make test` flashes Diagnostic and runs the on-target suite over an
isolated Ethernet link (Linux). See [Firmware and testing](docs/OPERATIONS.md#tests-without-or-with-a-board).

## Hardware

NU-LB_002 Rev 2.1 (NUC140VE3CN). The same SPI1 wiring was verified on Rev 2.2
with the W5500 (DHCP, Telnet and HTTP) and CH376S (USB drive mount).
Use **GPC8–GPC11** beside the red potentiometer on Rev 2.2. The similarly
numbered GPA8–GPA11 pins have different functions.
The original setup uses an MB-102 5 V supply that shares ground with the board.

| Module | NUC140 pins |
| --- | --- |
| CP2102 (log) | PB1 UART0 TX -> RXD |
| CH9350 (USB keyboard/mouse, state 2, 115200) | TX -> PB4 UART1 RX; the firmware holds PB5/PB6/PB7 high to keep the onboard LIN transceiver idle |
| CH376S (SPI; P_S jumper removed, RD/WR tied to GND) | SCK (D5) PC9, SDO/MISO (D7) PC10, SDI/MOSI (D6) PC11, SCS (D3) PC8, INT PB14 |
| W5500 | SCK PC9, MISO PC10, MOSI PC11, CS PB10, INT PB2, RST PB8 |
| Onboard LCD | SPI3: CS PD8, CLK PD9, MOSI PD11 |
| Onboard buzzer | PB11 (low: on), driven as PWM4 for `/dev/audio` and `/dev/adpcm` |
| Onboard keys | SW_INT PB15 (ends the program holding the keys or the display); 1-9 keypad PA0-PA5 (`/dev/input`) |
| Onboard SPI flash (W25Q16, 2 MiB) | SPI2: CS PD0, CLK PD1, MISO PD2, MOSI PD3 |

For modules marked D0–D7, see the [CH376S pin definitions](https://robu-prod-media.s3.ap-south-1.amazonaws.com/uploads/2020/09/CH376S-USB-Module-U-Disk-Read-Write-Module-1.pdf#page=3).
D7 is the SPI data output to the MCU. SD_DO is a separate signal for an SD card.
The [Nu-LB-NUC140 manual, p. 28](https://www.nuvoton.com/resource-files/UM_Nu-LB-NUC140_EN_Rev2.0.pdf#page=28)
numbers the expansion header pins from 1. PC8–PC11 correspond to **JP6 pins 9–12**.
PB2, PB8, PB10 and PB14 correspond to **JP5 pins 3, 9, 11 and 15**.
The onboard SD slot shares PC8–PC11. Leave it empty for the SPI tests.

Known constraints of this hardware:

- The CH376S needs byte-by-byte SPI transfers; back-to-back 32-bit transfers corrupt data. It also has only one
  file open at a time, so `/usb` reopens and seeks when several files are in use.
- PB4/PB5 are shared with the onboard LIN transceiver, which must stay idle with PB5 held high, so the CH9350
  link is receive only.
- PB0 (UART0 RX) may be driven by the onboard RS-232 transceiver, so the serial console is log output only.
- Writing APROM while running from it needs the FMC's APUEN bit and an ISP command that runs from a copy in RAM
  (`arch/nuc140/fmc.c`); nothing may be fetched from APROM meanwhile, so each 512-byte page erase stops the CPU
  for about 20 ms. Program slots above the firmware are written this way; the firmware itself is replaced by the
  LDROM bootloader.

## Building and running

### macOS with Nu-Link

With Xcode Command Line Tools and Homebrew installed, run these once in the repository root.
The Makefiles find Homebrew LLVM locally. The virtual environment supplies NumPy for host tests.

```sh
brew install llvm lld open-ocd python telnet
python3 -m venv .venv
.venv/bin/python -m pip install numpy
```

Connect the board's **Nu-Link** USB port. No serial adapter or sudo is needed on macOS.

```sh
make -j6 standard sdk boot  # Standard kernel, /bin, SDK examples and optional bootloader
make host-test
# Install /bin/nsh and programs on the previous firmware first (see below).
make flash-standard         # APROM only, verify, reset and run
make status-standard        # reset again, wait six seconds, read log and link/IP through Nu-Link
python3 tools/board_status.py --standard --command 'echo hello | cat'
```

The host suite uses deterministic synthetic Vox fixtures by default. To also
replay a local capture, use `make host-test VOX_CAPTURE_DIR=build/mc` with both
`capture.bin` and `capture.events` in that directory. On Linux, if your
account already has Nu-Link USB permissions (e.g. through udev), prefix the
flash or status command with `NNNIX_OPENOCD_NO_SUDO=1` to use those permissions.

**Use Standard for daily use and Vox; use Diagnostic for full board tests.**
`make standard` builds `build/compact/nnnix.bin` with link-time optimization
and checks that Vox fits in XIP. Standard starts in the menu and loads the full
shell from `/bin/nsh`. [Install the programs before flashing Standard](docs/OPERATIONS.md#first-install-or-upgrade-to-standard),
including on a fresh board (boot Diagnostic first). Flash with `make flash-standard` and
inspect it with `make status-standard`. Diagnostic builds to `build/nnnix.bin`
and leaves too little space for Vox. Both profiles use the same drivers,
launcher and program ABI. They also load `mkfile`, `sum`, `sysctl`, `netstat`,
`nc`, `ntpdate` and `date` from `/bin` on littlefs. When upgrading an existing
board, keep the existing `/etc/rc`; Standard runs it through the installed shell.

Standard omits diagnostic transfer benchmarks, the raw SPI flash dump,
scheduler demos and fault injection. It disables TCP diagnostics on port 5000
by default. Use `make flash-diagnostic` for the full diagnostic feature set.
See [profile names, legacy commands and the Standard diagnostics opt-in](docs/OPERATIONS.md#standard-and-diagnostic-firmware).
Firmware flashing leaves the programs on the SPI filesystem intact.
Vox is three programs and a data file: see [installing vox](docs/USER_ENV.md#installing-vox).

All status commands **reboot the board** and require the matching local build.
The optional command uses the default LCD console, types one line (up to 63 bytes)
through its RAM input queue, then shows the visible text one second later.
Use `--wait 22` to see the end of an unsuccessful boot-time DHCP attempt.
The Linux network namespace tests (`make test`) and `nnshare.py` need a Linux host.
See [Firmware and testing](docs/OPERATIONS.md) for what each command changes.

On a trusted LAN only, put `dhcp` in the board's `/etc/rc` to request a lease at boot.
If the file is absent, create it once with
`python3 tools/board_status.py --standard --command 'echo dhcp > /etc/rc'`.
This overwrites an existing script. Check with `--command 'cat /etc/rc'` first.
Run `make status-standard` (or `make status-diagnostic` for Diagnostic) to
see the address, then substitute it for BOARD_IP below.
Telnet, HTTP and diagnostics are unauthenticated. Flashing APROM preserves the
onboard filesystem, including the boot script and previously installed commands.

```sh
telnet BOARD_IP
python3 tools/nnupdate.py --host BOARD_IP --bin build/bin
python3 tools/nncp.py --host BOARD_IP put sdk/build/hello.nxe /bin/hello
```

The program upload installs both `/bin/slide` and the general-purpose
`/bin/picker` used by **Add folder/song**. To try a short original practice chart in
**Games → Slide**, install the example once.

```sh
python3 tools/mkslide.py -o build/steps.nns examples/steps.tmb
python3 tools/nncp.py --host BOARD_IP put build/steps.nns /home/steps.nns
```

If the status command reports `W5500 not detected`, the board has not read the chip's
version over SPI. Check the shared signals and both chip-select pins against the
[hardware table](#hardware). To isolate a shared-bus problem, disconnect power
before changing wires and retest with only the W5500 connected. A detected
W5500 with `link down` points to the Ethernet connection. With `link up` and
the original `198.18.0.2` address, check the boot script and DHCP log.

### General commands and Linux test setup

Requires `clang`, `ld.lld`, `llvm-objcopy`, Python 3 and an OpenOCD (0.12) with Nu-Link support.

```sh
make standard     # build/compact/nnnix.bin and the programs for /bin: build/bin/*.nxe
make diagnostic   # build/nnnix.bin and the same programs for /bin
make host-test    # unit tests on the build machine
make size-standard  # section sizes, firmware bytes, XIP room and NXE slot requirements
make size-diagnostic
make flash-standard  # program APROM only through Nu-Link; flash-diagnostic selects Diagnostic
make test         # build the SDK examples, flash Diagnostic and run on-target tests (Linux, sudo for netns)
make -C sdk       # loadable programs: sdk/build/*.nxe (see sdk/README.md)
make boot         # LDROM bootloader: build/boot.bin
sudo python3 tools/nnupdate.py --iface eth1 build/compact/nnnix.bin --bin build/bin   # firmware and /bin over the network
sudo python3 tools/flash.py --ldrom build/boot.bin             # bootloader into LDROM (Nu-Link)
sudo python3 tools/flash.py --boot ldrom                       # CONFIG0: start in the bootloader
telnet 198.18.0.2 # log in (from the test network; see below)
python3 tools/console.py   # kernel log (/dev/ttyUSB0, 115200 8N1)
sudo python3 tools/nnshare.py on   # internet for the board through this computer (off: undo)
sudo python3 tools/nncp.py --iface eth1 put local.bin /home/local.bin
sudo python3 tools/nncp.py --iface eth1 get /home/local.bin copy.bin
```

Both profiles use `-Oz` for the kernel and `-Os` for the bootloader and most NXE code.
Slide and selected Vox objects also use `-Oz` to reduce XIP use.
Use `make OPT=-Os` to compare; switching `OPT` rebuilds all kernel objects automatically.
Changing compiler commands, tool versions found on `PATH`, or the flags used
by the firmware and app builds also refreshes the affected artifacts. Use a
clean build if an external wrapper changes behavior without changing its
reported version or command-line settings.
`python3 tools/nnsize.py build/compact/nnnix.bin --group remote,wget,ed` reports a chosen set of program slots.

`make test` flashes Diagnostic and needs a USB Ethernet adapter cabled straight to the W5500. The test moves it into an isolated
network namespace (198.18.0.1/30; nnnix is 198.18.0.2) and moves it back afterwards. The adapter must have
no IPv4 address and must not carry the default route. The default is `eth1`; pass `--iface` to
`tools/nntest.py` to change it.

Shell syntax, script limits, `/etc/rc`, the editor, the clock, network configuration and file transfer are
documented in [docs/USER_ENV.md](docs/USER_ENV.md). The board starts with the static address 198.18.0.2/30;
`/etc/rc` can switch to DHCP or another address at boot.

OpenOCD lookup order: `$NNNIX_OPENOCD_ROOT` (an extracted Debian openocd package root), then
`.tools/openocd/root` one level above the repository, then `openocd` on `PATH`.

## Layout

```
arch/nuc140/   startup, vector table, clock, pins, context switch, HardFault, linker script
kernel/        scheduler, synchronisation, system calls, kmalloc, klog, panic, kd (kernel daemon), tty, line editor, vt,
               console and its gray launcher, menu, input, launch, module supervision, diag service, firmware update,
               program loader and APROM slots (xip)
net/           socket layer, sockets for programs, interface config, DHCP client, telnet, HTTP server and transfers
drivers/       uart spi ch376 w5500 ch9350 hidkey kbd lcd fonts spiflash rtc adc audio
fs/            vfs and fsd, rootfs (littlefs), usbfs (CH376S), devfs, procfs, pipes, littlefs port
lib/           printf subset, string functions, calendar time, DNS, NNV, EABI division (no divide instruction on M0),
               system-call stubs (sys.h), user stdio
user/          nsh shell, parser, control flow, test and printf, built-in commands (file, network, settings), rescue prompt
bin/           the programs for /bin: play, ed, edit, text tools, wget, host, ping, remote, picker, textinput, the games,
               slide, vox and voxsetup (built like SDK programs)
help/          command help files for /usr/share/help
examples/      shell scripts and a practice Slide chart
fonts/         notice for the WenQuanYi font that `make fonts` downloads
third_party/   littlefs v2.11.3 (BSD-3-Clause), unmodified
tests/host/    host unit tests, simulators and tool tests (including a recorded CH9350 capture)
boot/          LDROM bootloader: installs staged firmware images, then starts APROM
tools/         flash.py (APROM, LDROM, CONFIG0), board_status.py, console.py, nntest.py, nncp.py (HTTP file transfer),
               nnupdate.py (firmware and program install), mknxe.py (ELF to NXE), nnsize.py and nnbudget.py (sizes),
               mknnv.py, mkslide.py, mknnf.py, the Vox tools and mcserver.sh, nnshare.py and nnmacshare.sh
               (internet for the board), nnremote.py (a computer's screen on the LCD)
sdk/           loadable program SDK: crt0, nnnix.h, nngray4.h, nnfont, linker script, Makefile, examples
docs/          user guides and design notes
```

## License

GPL-3.0-or-later; see [LICENSE](LICENSE). `third_party/littlefs` is BSD-3-Clause; see its `LICENSE.md`.
