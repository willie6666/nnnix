# User environment: shell, editors, clock, network and apps

The LCD/keyboard and telnet consoles use the same `nsh`. On Diagnostic the
shell and its built-in commands are part of the firmware; on Standard the
shell is the program `/bin/nsh` with the same built-ins. Other commands
(`play`, `ed`, `edit`, the text tools, the network tools, the games and
more) are programs in `/bin` (see [Programs](#programs)). Scripts are text
files on littlefs or the USB drive.

## Command help

At the prompt, `help` lists the built-ins and programs installed in
`/bin`. `help cp`, `help test` (or `help '['`), and `help shell` show
individual topics. Use `help mkfs` or `help fwupdate` to see brief
recovery guidance even if the filesystem did not mount.

Detailed help is optional. On the computer, install the repository's
[help files](../help/) to littlefs on the external SPI flash:

```sh
python3 tools/nnupdate.py --host BOARD_IP --help-dir help
```

The installer uses the normal Telnet and HTTP services on a trusted LAN,
not the TCP diagnostics listener or LDROM. It can be combined with
`--bin build/bin`. Flashing APROM does not install, remove or update help
files; rerun the command when you change firmware versions. To add a
topic, put a plain text file such as `cp.txt` in `/usr/share/help`. Names
before `.txt` may use lowercase ASCII letters, digits, underscore and
hyphen, up to 27 characters. The shell streams these files as text; it
never runs them as scripts.

## Quoting and variables

```
set NAME "hello world"
echo "$NAME"
echo '${NAME}'
env
unset NAME
echo $?
```

`set NAME VALUE` sets one of eight variables local to the current shell. Names
start with a letter or underscore and may then contain digits. Double quotes
allow `$NAME` and `${NAME}` expansion; single quotes preserve literal text.
`$?` is the previous command's status (0 for success). An unset variable expands
to an empty string. Except for standalone `"$@"`, expansion stays in one argument, including when unquoted;
there is no field splitting or globbing. A backslash escapes the next character
outside single quotes. Adjacent quoted and unquoted fragments form one word.

An unquoted `#` at the start of a word begins a comment. `<`, `>` and `>>` may
touch a word, as in `cat</home/in.txt>/home/out.txt`. Quoted operators are literal
text. There can be at most ten arguments after the command and four
redirections. Syntax errors are rejected before files are opened.
`jobs`, `kill` and `wait` honor redirections too; a failed open prevents the
command from running. A failed final close (including USB write-back) makes
an otherwise successful command return 1 and prints `redirection close failed`
on standard error. An existing failure or cancellation status is preserved.

The interactive terminal accepts up to 94 characters per line. Script lines
may contain up to 127 bytes; expanded words share a 192-byte buffer. Excess
arguments, unclosed quotes and oversized expansions produce an error rather
than executing a partial command. General semicolon command lists are not supported;
script conditions may end in `; then` or `; do` as shown below.

## Pipes, background jobs and Ctrl-C

```
ls / | grep usb
help | grep kill | wc
hexdump /dev/zero | head -n 2
sleep 30 &
jobs
kill %1
wait
```

A pipeline has up to three commands joined by `|`; a trailing `&` runs it in the
background. Every command of a pipeline or job runs in its own task with a
1152-byte stack, connected by 128-byte kernel pipes, so each stage costs about
1.2 KiB of RAM while it runs. A plain command without `|` or `&` runs inside
the shell and costs nothing extra. Commands that change the shell itself (`cd`,
`set`, `unset`, `env`, `sh`, `source`, `exit`, `jobs`, `kill`, `wait`) cannot be
used in a pipeline or in the background.

A background job reads `/dev/null` unless its input is redirected; its output
still goes to the terminal. `jobs` lists running jobs, `kill %N` stops job N
(`kill PID` stops any program task), and `wait` waits for all jobs. Finished jobs
are reported before the next prompt. Logging out stops the session's jobs.

Ctrl-C stops the foreground command or pipeline. A loaded program executing
its own code can be ended at a saved scheduling point, even if it never makes
a system call. A task inside kernel code finishes its current kernel operation
before exiting, so cancellation does not abandon locks. Sleeping or waiting
on a pipe, the terminal or a child is interrupted.
Writing to a pipe whose reader has gone also ends the writer, like SIGPIPE.
Disconnecting telnet or selecting `console=off` also cancels foreground
scripts and programs before the session and its jobs are reclaimed. Programs
handed off with `launch` run independently of that session (see below).

While a command is busy, the terminal buffers up to 16 bytes of type-ahead.
If this overflows, it clears the buffered input and discards through the next
CR, LF or Ctrl-D;
it never executes a truncated command. Ctrl-C is still recognized when the
buffer is full or an arrow-key escape sequence is incomplete. This small
type-ahead limit does not change the 94-character interactive line limit.

## Running without a shell

```
launch snake
launch /bin/mygame level1
launch /usb/GAME.NXE "two words"
```

`launch PROGRAM [ARG...]` loads an NXE program, then ends the entire calling
shell, including any nested scripts. It copies the arguments and working
directory. After the shell, its stack and its terminal session/scrollback have
been reclaimed, the kernel daemon starts the program. No launcher task stays
in RAM. If loading fails, the shell stays available and reports the error.
Commands after a successful `launch` in a script are not executed.

The program uses `/dev/lcd`, `/dev/input`, `/usb`, and network sockets as usual.
It has no controlling terminal: read input from an explicitly opened file or
device (or use dup2 to connect it to stdin). Stdout and stderr go to the UART kernel log. Redirections,
pipelines, background `&`, and use as an `if`/`while` condition are rejected.
The ordinary command and `sys_exec()` behavior is unchanged.

Use the LCD launcher or local LCD Console for `launch`. UART0 is log output, not an interactive console. If a Telnet session or its
terminal jobs are still open, or while an HTTP transfer is running, `launch`
returns `busy` rather than interrupting that work. Log out of the remote
sessions or finish the transfer, then retry locally. While the program runs,
new Telnet logins, HTTP transfers and automatic LCD shell creation are
suspended. The calling
shell's other background jobs are cancelled when it exits, as with logout.
After the standalone program and its cancelled children have been reaped,
logins resume according to the original
`sysctl` settings. With `console=ask`, the launcher returns. With `on`, a
new shell starts automatically. SW_INT still stops a game holding `/dev/input`
or `/dev/lcd`, including a game spinning without system calls.

`launch` can be the last command in `/etc/rc` to start an application at boot.
The same handoff closes the boot script and releases the init task before
running the program.

The program's initial data/bss and stack must fit while loading, before the
shell is released. To use the additional space, allocate large working buffers
with `malloc` after the program starts.

## Scripts and boot

```
sh /home/setup.sh
sh /home/nsh-examples/argv.sh hello "two words"
source /usb/SETUP.SH
```

`sh`, `source` and `.` all run a file in the current shell: variables and the
working directory are shared. Up to three scripts may be nested. This uses a
stack of file descriptors, not recursive shell tasks. `exit` in a script stops
that script and returns to its caller. LF, CRLF and a final line without a
newline are accepted. An overlong or binary line stops the script without
executing its truncated prefix. A script invocation itself cannot be redirected;
individual commands in the script can use redirection.

The reader hands unread buffered bytes back to the parent before starting a
nested file. If that seek fails, the child does not start: the command returns
1 and prints `cannot rewind parent script`. The parent's remaining buffered
commands are preserved.

Pass up to nine positional arguments with `sh FILE ARG...` (also `source` and
`.`). Each invocation gets its own argument list, including when no arguments
are supplied; the caller's list is restored when a nested script ends.

| Expansion/command | Meaning |
| --- | --- |
| `$0` | Script path as passed to `sh` (at the prompt: `nsh`) |
| `$1` through `$9` | Positional arguments; a missing argument expands to empty |
| `$#` | Number of arguments remaining |
| `"$@"` | All remaining arguments as separate words, preserving spaces and empty arguments |
| `shift [N]` | Drop the first N arguments; default 1, 0 is allowed |

Braces are also accepted (`${1}`, `${#}`, `"${@}"`). `"$@"` must occupy a whole
word; embedding it in a prefix/suffix or using it as a redirection target is
unsupported. With no arguments it adds no words. Other expansions still
produce a single word. There is no globbing or field splitting. `shift` rejects
negative, nonnumeric or excessive counts without changing the list; it cannot
run in a pipeline/background job or outside a script. `$0` never shifts.

The example scripts in `examples/scripts` are not installed automatically.
Copy them to the board once (HTTP must be on, and the folder must exist):

```
mkdir /home/nsh-examples                                     # on the board
python3 tools/nncp.py --host BOARD_IP put examples/scripts/argv.sh /home/nsh-examples/argv.sh
```

`examples/scripts/argv.sh` prints each argument with `printf '%s\n' "$@"`.
It preserves spaces and empty arguments. Use `sh /home/nsh-examples/argv.sh
hello "two words"` to try it; the output goes to the calling terminal.

Scripts support `if`/`elif`/`else`/`fi`, `while`/`do`/`done`, `break` and
`continue`. A condition is a command or pipeline: status 0 is true. Variables
in a loop's condition and body are expanded again on every iteration.

```
set COUNT 0
while [ "$COUNT" -lt 5 ]; do
    if [ "$COUNT" -eq 2 ]; then
        echo halfway
    else
        echo "count: $COUNT"
    fi
    inc COUNT
    sleep 1
done
```

Save this in a text file with `ed`, HTTP PUT or `tools/nncp.py`, then run
`sh /home/counter.sh`. The repository has ready-to-run examples in
`examples/scripts/counter.sh` and `examples/scripts/netcheck.sh`. Output goes
to the calling terminal: run from the LCD shell to display text there.

`then` and `do` can alternatively be on the next line. The other control words
occupy their own lines (comments and indentation are allowed); `then COMMAND`,
one-line compound statements, general `;` lists, `&&` and `||` are unsupported.
Control flow is available in `sh`/`source` files and `/etc/rc`; typing a control
word at the interactive prompt explains that a script file is required.
`test`, `[`, `true`, `false` and `inc` also work at the prompt or in pipelines
(`inc`, like `set`, changes this shell and cannot run in a pipeline/job).

| Condition | Meaning |
| --- | --- |
| `[ "$X" = ready ]`, `[ "$X" != ready ]` | String equality/inequality |
| `[ -n "$X" ]`, `[ -z "$X" ]` | Nonempty/empty string |
| `[ "$N" -eq 3 ]` | Integer equality; also `-ne`, `-lt`, `-le`, `-gt`, `-ge` |
| `[ -e /home/config ]` | Path exists |
| `[ -f /home/config ]`, `[ -d /home ]` | Regular file/directory |
| `[ -s /home/config ]` | Exists and has nonzero size |
| `[ ! -e /home/config ]` | Negate a test |
| `true`, `false` | Always succeed/fail |

Spaces around `[` and `]` are required. `test EXPR` is equivalent to `[ EXPR ]`.
Tests return 0 for true, 1 for false, 2 for an invalid expression. Quote values
that may be empty. `inc NAME [AMOUNT]` adds a signed integer (default 1), starting
an unset/empty variable at zero. For example `inc COUNT -1` decrements it.
Integers are signed 32-bit; invalid values and overflow are rejected without
changing the variable. There is no arithmetic expansion or automatic `NAME=VALUE`
assignment; continue to use `set NAME VALUE`.

Control nesting is limited to eight blocks across the three nested script
files. Loops seek back to their condition in the file; the whole script is
never loaded into RAM. A sourced file cannot close or break a caller's block.
`break`/`continue` affect the innermost loop in that file and take no argument.
Structural errors and missing `fi`/`done` stop the current script with status 2.
Ctrl-C stops the entire script chain with status 130, including a loop of only
`true`; each iteration yields to other tasks. A completed `if` returns its last
executed body command's status (0 if no branch ran), and a completed `while`
returns its last body status (0 if no iteration ran). Conditions can use commands
such as `ping`, but cannot invoke `sh`/`source` or `exit`/`logout`.

The optional `/etc/rc` runs once at boot, before starting the LCD and telnet
shells. Its unredirected output goes to the serial kernel log. It is absent by
default; upgrading firmware does not create or overwrite it. For example:

```
echo 'echo boot-script-ok > /home/boot.txt' > /etc/rc
reboot
cat /home/boot.txt
```

Variables in `/etc/rc` belong to the boot script, not to later interactive
sessions. Logins (LCD and telnet) start once `/etc/rc` has finished, or after
10 s if it is still running. A typical network setup is shown under
[Network](#network) below.

## Text tools

These are programs in `/bin` (see [Programs](#programs)).

| Command | Behaviour |
| --- | --- |
| `wc [FILE...]` | Count newline characters, whitespace-separated words and bytes |
| `head [-n COUNT] [FILE...]` | Print the first lines (default 10) |
| `tail [-n COUNT] [FILE...]` | Print the last lines (default 10); from a pipe or the terminal, keeps up to 2 KiB (512 B or 64 B with low memory) |
| `grep [-nv] [--] TEXT [FILE...]` | Literal substring search; `-n` line numbers, `-v` the lines without TEXT, `--` before a TEXT starting with `-` |
| `hexdump [FILE]` | 16 bytes per row, offset, hexadecimal and printable ASCII |

With no file argument these read fd 0, which can be redirected. `grep` returns
0 for a match, 1 for no match and 2 for an error. It accepts lines up to 192 bytes
(including the newline); an oversized line is reported explicitly. Other tools
stream fixed-size chunks regardless of file size. `sleep` rejects non-numeric
or overflowing durations instead of accepting a partial number.

## HTTP file transfer

W5500 socket 4 serves one HTTP transfer at a time on TCP port 8080. A worker and
its small buffers exist only during the connection; the LCD and telnet shells
keep running while a client transfers a file or waits to send a header.

On Standard, use `service httpd start` before manual file transfers
and `service httpd stop` when done. `nnupdate.py` does this itself.

From a host with a route to the board:

```
python3 tools/nncp.py put local.bin /home/local.bin
python3 tools/nncp.py get /home/local.bin copy.bin
```

On the NanoPi, with the unused `eth1` adapter cabled directly to the W5500:

```
sudo python3 tools/nncp.py --iface eth1 put local.bin /home/local.bin
sudo python3 tools/nncp.py --iface eth1 get /home/local.bin copy.bin
```

`--iface` puts the adapter in a temporary `198.18.0.1/30` network namespace and
restores it afterwards. Like the test harness, it refuses an adapter with an
IPv4 address or the default route. `--host` and `--port` select a board reachable
over an already configured route. The client uses only Python's standard
library. Downloads go to a local temporary file and replace the destination
only after the declared byte count is received.

The server supports `GET` and `PUT` for literal paths below `/home/`. Names may
contain ASCII letters, digits, `.`, `_` and `-`, up to 31 bytes per component and
63 bytes per absolute path. Dot components, encoded URLs, query strings and
the reserved `.http-` temporary-file prefix are rejected. Parent directories
must already exist. A PUT needs `Content-Length`, allows at most 2 MiB, and may
use `Expect: 100-continue`. Chunked uploads are not implemented. Requests and
responses use one connection each; header and idle timeouts release a stalled
worker. Request headers are limited to 2 KiB total and 126 bytes before CRLF per line.

A PUT writes a new temporary littlefs file, closes it, then atomically renames
it into place. Disconnects and errors remove that temporary file and keep an
existing destination intact. Loss of power before the rename may leave a
`.http-*.tmp` file, which can be removed from the shell; it cannot be fetched
over HTTP. The server returns 201 for a new file, 204 for replacement and 200
for a download. TCP half-close is supported, including when FIN arrives before
the kernel daemon accepts the buffered request.

HTTP framing follows the relevant subsets of
[RFC 9112](https://www.rfc-editor.org/rfc/rfc9112.html#section-6.3) and PUT uses
the creation/replacement status codes in
[RFC 9110](https://www.rfc-editor.org/rfc/rfc9110.html#section-9.3.4).
W5500 CLOSE_WAIT data transfer is described in the
[WIZnet datasheet](https://docs.wiznet.io/img/products/w5500/W5500_ds_v110e.pdf).


## Editor: ed

```
ed [-s] [FILE]
```

A line editor in the style of UNIX `ed`, which suits the 21x8 LCD. `*` is the
command prompt; `-s` turns off the prompt and byte counts for scripts, such as
`ed -s /home/notes < /home/edits`. The text lives in one heap block, so the
size of a file that can be edited is bounded by free RAM: growing the buffer
needs the old and the new block at once, so about 2 KiB with one telnet session
open. "? out of memory" leaves the text unchanged.

| Addresses | |
| --- | --- |
| `N` `.` `$` | line N, the current line, the last line |
| `+N` `-N` | relative to the current line (`+` alone is +1) |
| `/text/` | next line containing the literal text, wrapping around |
| `A,B` `,` `;` | a range; `,` is `1,$` and `;` is `.,$` |

| Commands | |
| --- | --- |
| (address only) | print that line; an empty line prints the next one |
| `p` `n` `z` | print, print with line numbers, print a page of 7 lines |
| `a` `i` `c` | append after, insert before, change; input ends with a line holding only `.` |
| `d` `j` | delete lines, join lines |
| `s/old/new/[g][p]` | replace literal text (any delimiter), all occurrences with `g` |
| `=` | line number (`$` by default) |
| `w [FILE]` `wq` | write the buffer (or a range); write and quit |
| `q` `Q` | quit; `q` warns once about unsaved changes, `Q` does not |
| `e FILE` `r [FILE]` `f [FILE]` | edit another file, read a file in after a line, show or set the file name |

Errors print `? ` and a reason. End of input behaves like `q`. There are no
regular expressions, undo, marks, `m`/`t` or `!`.

## Clock

```
date                      local time, or UTC without /etc/tz
date -u                   UTC
date +%s                  seconds since 1970-01-01 UTC
date -s '2026-10-16 14:30[:00]'   set the clock (local time)
ntpdate pool.ntp.org      set the clock from an (S)NTP server (name or IP)
echo +8 > /etc/tz         local offset: +8, -5, +05:30 or +0530
```

The NUC140 RTC runs from the board's 32.768 kHz crystal. It keeps counting
through resets and firmware updates but not through power loss: the chip has no
backup supply, so after power-up the clock starts from its reset value (2005)
until `date -s` or `ntpdate` sets it. If the crystal does not start within 5 s,
the kernel log says so and the time is kept with the system timer instead.
`ntpdate` takes an IPv4 address or a DNS name, tries three times
with a 2 s timeout, and steps the clock; it does not slew it. It takes only an
answer from that server's port 123 that gives back the request's transmit time
(a server's reply, NTP version 3 or 4, stratum 1-15).

To set the clock at every boot, put this in `/etc/rc` in place of a plain
`dhcp`. It runs in the foreground because a script's background jobs end with
it; without a lease `ntpdate` is skipped and boot takes no longer than before:

```
if dhcp; then
  ntpdate pool.ntp.org
fi
```

### Clock

`clock` (**Apps > Clock**, or `launch clock`) shows the date, weekday and time.
While it is open it runs `/bin/ntpdate pool.ntp.org` at the start and every
hour, tries again after a minute if there was no answer, and waits for a
network if there is none. The bottom line tells the zone and when the time was
last set. Dashes mean that nothing has set the time since power-up.

| Key | Keypad | |
|---|---|---|
| Left, Right | 4, 6 | time zone, an hour at a time, saved in `/etc/tz` |
| Space, Enter | 5 | set the time from the network now |
| Esc, q | 1 | leave |

## Network

```
ifconfig                                   show the interface
ifconfig eth0 192.168.1.50/24 gw 192.168.1.1 dns 192.168.1.1
dhcp [-t SECONDS]                          get an address (default: wait 20 s)
netstat                                    the eight W5500 sockets
service [telnetd|httpd start|stop]         network services
nc HOST PORT        nc -l PORT             TCP client / server for one connection
nc -u HOST PORT     nc -u -l PORT          the same over UDP
host NAME                                  look a name up (DNS)
wget [-q] [-S] [-O FILE] URL               fetch over HTTP
```

At power-up the board uses the static address `198.18.0.2/30` (no gateway),
so it is reachable before `/etc/rc` runs, and both services are on. `/etc/rc`
can then configure the network, for example:

```
service telnetd stop
ifconfig eth0 192.168.1.50/24 gw 192.168.1.1
dhcp -t 15
service telnetd start
```

`dhcp` waits for the Ethernet link, then asks for a lease; if no server answers
(three tries over 14 s) the current address stays. A lease is renewed at half
its time (at most daily) by the kernel daemon, retried every minute if the
server is gone. When the lease ends without a renewal, or the server refuses
one, the address is removed (RFC 2131: it may belong to someone else by now)
and the client asks for a new lease, every 30 s until one comes. An address
that was set with `ifconfig` (or the static boot address) is never removed. Requests ask for broadcast replies, because the W5500
only accepts unicast frames for its current address. `ifconfig` with an address
stops DHCP.

`service telnetd stop` stops accepting logins; sessions already open continue.
The diagnostic test service on TCP port 5000 has no run-time stop command.
It is enabled on Diagnostic firmware and disabled by default on Standard.
See [firmware profiles](OPERATIONS.md#standard-and-diagnostic-firmware).

Socket plan (W5500 buffer per direction): 0 diagnostics (4 KiB, when enabled), 1-3 telnet (2 KiB
each), 4 HTTP (2 KiB), 5 and 6 for programs such as `nc` and `ntpdate` (2 and
1 KiB), 7 DHCP (1 KiB). So two `nc`/`ntpdate` commands can run at once.

`ping` is a program in `/bin`:

```
ping 198.18.0.1                 until Ctrl-C; one request per second
ping -c 4 example.org           four ICMP Echo requests; IPv4 or DNS name
ping -c 2 -W 1 198.18.0.1       wait at most one second per reply (default 2)
```

It checks the reply's checksum, identifier, sequence and payload, and reports
round-trip time in milliseconds and packet loss. Exit status is 0 if at least
one reply arrived, 1 on total loss/error, 2 for invalid arguments, 130 on Ctrl-C.
`-c` accepts 1-65535, `-W` 1-60 seconds. Replies from routers reporting ICMP
errors currently appear as timeouts. One ICMP socket can be open at a time;
another `ping` reports busy. It uses one program socket (5 or 6); TCP/UDP can
use the other. The W5500's IPRAW ICMP mode temporarily disables its automatic
reply to incoming pings; closing the socket restores it. This is described in
[WIZnet's IPRAW application note](https://docs.wiznet.io/img/products/w5500/w5500_ap_ipraw_v110e.pdf).
The SDK exposes it as `NN_SOCK_ICMP`: connect with port 0, read/write whole
ICMP messages without an IPv4 header; listening is unsupported.

`nc` connects (or waits for one connection) and then copies standard input to
the socket and the socket to standard output. With the terminal as input it
runs interactively until the peer closes, Ctrl-D or Ctrl-C; typed lines are
sent as you press Enter. With a file or pipe as input it sends it while it
prints what arrives (a child task does the sending, so a peer that echoes
cannot stall it), then keeps printing until the peer closes (UDP: until 2 s of
silence):

```
echo hello | nc 198.18.0.1 7000
nc -l 7000 > /home/upload.bin
nc -l 1234 | play                 # a video sent to port 1234 plays as it arrives
```

From the terminal into a file or a pipe (the last two) `nc` only receives,
until the peer closes or Ctrl-C: nothing typed is sent, and no sending task
takes its 1 KiB. Its messages go to the terminal, never into the data.

To show a GNOME computer's screen on the LCD and work that computer from the
board's keyboard and mouse, first run `python3 tools/nnremote.py PORT` in the
computer's GNOME desktop session, then `remote COMPUTER-IP PORT` on the board.
With no USB keyboard, use `launch remote -i` and enter the IPv4 address
and port in two keypad prompts. Cancelling either prompt leaves without
connecting; the interactive form does not save the address.
The board connects to the computer's listening TCP port; one connection carries
the pictures one way and the input the other (see docs/NNV.md,
"This computer's screen on the LCD").
The board's keypad **1** toggles absolute desktop / relative game mouse
motion; **R** on the LCD marks relative mode. **2 / 8 / 5** still zoom, and
**SW_INT** exits remote. `nnremote.py PORT --relative` starts in relative mode.

A UDP read returns one datagram. On a listening socket its sender becomes the
destination of the next write, so `nc -u -l PORT` answers whoever spoke last. A
connected socket (`nc -u HOST PORT`, and the DNS and NTP clients) keeps its
destination and drops datagrams from anyone else; such a read returns
`SYS_EAGAIN` when nothing else is waiting. W5500 sockets do not
answer a SYN when no socket listens: a stopped service or closed port looks
like a timeout, not a refusal, from the other side.

### Internet through the computer

`tools/nnshare.py` lets the board use the internet through the computer its
cable goes to (the USB Ethernet adapter, `eth1` by default):

```
sudo python3 tools/nnshare.py on       # start (in the background)
sudo python3 tools/nnshare.py status
sudo python3 tools/nnshare.py off      # stop and undo everything
sudo python3 tools/nnshare.py on --dry-run    # only show what it would change (run --dry-run too)
```

It gives the adapter 198.18.0.1/30 (unless it has it), turns IPv4 forwarding
on (unless it is), adds nftables tables `nnshare` (NAT for 198.18.0.0/30 to
every other interface), and runs a DHCP server on the adapter and a DNS relay
on 198.18.0.1 to the computer's own resolver. `off` undoes exactly what `on`
changed. Then on the board:

```
ifconfig eth0 198.18.0.2/30 gw 198.18.0.1 dns 198.18.0.1
wget http://example.org/
```

`dhcp` works too (it gets the same address), but a lease outlives `nnshare off`
by up to an hour and then the board removes its address, so the fixed setting
is the better one; it can go in `/etc/rc`. `make test` refuses to run while
sharing is on: both would serve DHCP and DNS on the test network.

Only one `nnshare` runs at a time (it holds `/run/nnshare.lock` from its first
change to its last undo). `off` signals the server only when the pid, the start
time and the token recorded in `/run/nnshare.json` all match it, so a stale
record never stops another process; when the server is gone, `off` undoes what
it recorded. If the DHCP server or the DNS relay fails, sharing stops and
everything is undone (the log says why, `status` shows it). If a step of the
undo fails, the record stays with what failed: `status` shows it, `off` tries
again, and `on` refuses to start until it has.

`host`, `wget`, `ping` and `ntpdate` share the resolver in
`lib/dns.c`. They ask the DNS server of the network
settings (`ifconfig ... dns IP`, or the one DHCP gave) for an A record, over
UDP, three tries of 2 s; a CNAME in the answer is followed. A dotted address
needs no lookup. `wget` fetches an `http://` URL:

```
wget http://example.org/              saves index.html in the current directory
wget -O /home/page.txt http://host:8080/page.txt
wget -O - http://host/notes.txt | grep todo      prints it (-O -: no progress lines)
wget -S -q -O /dev/null http://host/             only the reply's header lines
```

It asks with HTTP/1.0 and `Connection: close`, so the body ends at
`Content-Length` or when the server closes; a chunked body is decoded too
(chunked wins over a `Content-Length`). A reply whose length is not a plain
number, is given twice differently, or uses a transfer coding other than
`chunked` is refused, and so is a chunked body whose sizes or separators are
malformed. Up to five redirects are followed; a relative `Location` (`/path`,
`page.html`, `../up`, `?query`, `//host/path`) is resolved against the current
URL, and `.`/`..` segments are taken out of every URL's path (a fragment, `#...`,
is never sent). The exit status is 0 for a 2xx reply saved whole, 1 otherwise
(`wget: the server answered 404`, a body cut short or malformed, no such host,
an address off the local network while no gateway is set). It takes about 2 KiB of RAM while it runs (its stack, a
256-byte receive buffer, the URLs and header lines); a file arrives at about
55 KiB/s when it goes to the flash file system. `https://` is not supported.

Programs use sockets through system calls (`socket`, `connect`, `listen`,
`sockinfo`, then `read`/`write`/`close` like files; see `lib/sys.h`). `connect`
and `listen` do not wait: programs poll `sockinfo` for the state, which keeps
Ctrl-C working while they wait.


## Binary output and raw LCD pixels

`printf FORMAT [ARG...]` is a shell built-in. It writes bytes to standard
output, including NUL, and adds no newline. Use single quotes around escapes
so nsh preserves the backslashes:

```
printf '\x00\x7f\xff' > /home/bytes.raw
printf '%B' 0 127 255 >> /home/bytes.raw
set BYTE 128
printf '%B' "$BYTE" >> /home/bytes.raw
printf '%s\n' "$@"
```

| Conversion | Meaning |
| --- | --- |
| `%s` | Literal argument, without interpreting its escapes |
| `%b` | Argument with the escape sequences below interpreted |
| `%B` | nsh extension: one numeric byte, 0-255 |
| `%c` | First byte of the argument; empty/missing emits NUL |
| `%d`, `%i` | Signed 32-bit decimal number |
| `%u`, `%x`, `%X` | Unsigned 32-bit decimal/lowercase hex/uppercase hex output |
| `%%` | A literal percent sign; consumes no argument |

Escapes in the format and `%b` arguments: ``, `\a`, `\b`, `\f`, `\n`,
`\r`, `\t`, `\v`, `\xHH` (one or two hex digits), `\0OOO` (up to three
following octal digits), and `\OOO` (up to three octal digits). `\0` emits NUL.
Octal values above 255, malformed escapes, unknown conversions, widths,
flags and floating-point formats are rejected. `%B` and unsigned conversions
accept decimal or `0x` hexadecimal input; signed conversions accept decimal.
The format is reused while arguments remain. Missing string arguments are
empty and missing numeric arguments are zero. A format without conversions
is written once. Shell variables/arguments remain NUL-terminated strings;
NUL is created only when printf writes output.

The complete invocation is validated before output: invalid input returns
2 and writes no data. Opening a redirected output file still happens first,
so `>` can truncate that file even if validation fails. Write errors return
1, interruption returns 130. Diagnostics go to stderr. Output is streamed
through a 32-byte buffer, without a heap allocation, and works in pipelines
and background jobs.

`/dev/lcd` remains a raw 1024-byte framebuffer. There is no `lcd` command or
`/bin/lcd`; bytes are pixels, with byte `x + 128*(y/8)` containing pixel (x,y)
in bit `y%8`. Writing ASCII does not draw a font. The example
`sh /home/nsh-examples/raw-box.sh` (copied as above) generates all pixels itself using
`if`, `while` and `printf '%b'`, batching 32 bytes per append to
`/home/.nsh-box.raw`. No precomputed bitmap is needed. An optional argument
chooses a different output file. It then displays the filled rectangle with:

```
cat /home/.nsh-box.raw /dev/tty > /dev/lcd
```

Reading the terminal keeps the display open after the frame is copied.
Ctrl-D on an empty line exits normally; Ctrl-C or SW_INT cancels the script
with status 130 and restores the terminal, keeping the login alive. The
small generated bitmap stays for reuse. `cat` also stops immediately on an
interrupted input, without moving on to another file. The display returns to
the terminal as soon as its last writing descriptor closes, so a standalone
`printf '\xff' > /dev/lcd` only flashes. See `examples/scripts/RAW_LCD.md`.

## LCD launcher

The logo animates during startup. Once logins open, the default `console=ask`
mode displays a 3×2 grid. The board keypad works without USB input. Use **2/8**
for up/down, **4/6** for left/right, **5** to open or select, and **1** to go back.
A held keypad button counts once. The IP at the top follows the current interface.

The launcher is drawn in four shades of gray, the same way as
[nngray4.h](GRAYSCALE.md) (95 Hz scan, three phases), by a short-lived kernel
task that stops when a program, the console or `/dev/lcd` takes the screen.
Where there is no room for it (the menu is busy, or the heap is short), it falls
back to one bit. A USB keyboard works too: the arrows move, **Space** opens,
**Esc** or **Backspace** goes back, and **Enter** still opens the console. A
USB mouse shows a pointer: what it is over is selected, the left button opens,
the right button or a click on the top bar goes back. The wheel scrolls the
visible list only when it has a scrollbar; it does not move the selection or
change a setting. The pointer hides when a key is pressed.

| Tile | Actions |
| --- | --- |
| Games | Launch Slide (its own menu of folders and songs), Snake, Tetris, Flappy or Vox (the list scrolls to its fifth row; Vox opens a server connection screen). Slide starts at volume 7 (keypad 3/9 change it) with VR1 setting the pitch (keypad 6: auto play, then VR1 off, then on again). Use 1 to leave a game or go back through Slide's screens. SW_INT stops the running game. |
| Apps | Video Player opens a mouse- and keypad-friendly library of `.nnv` files and folders (each lists only its own videos). The default source is `/usb/video` if present, otherwise `/usb`; add sources or remove links without deleting the media. **File Manager** starts at `/`; open `usb`, then `video` or `slide`. It opens `.nnv` in Video Player and `.nns` in Slide, returning to the same folder afterward. It also opens `.txt` in the graphical text editor. Press 7 or click **NEW** to create a file or folder in the current directory; existing names are not overwritten. Highlight a file and press 6 or click **DEL**, then confirm permanent deletion. Folders cannot be deleted here. On USB, use FAT 8.3 names. Stopwatch uses 5 to start/pause and 9 to reset. Key tester highlights the last key pressed, including 1, so use SW_INT to go back. **Clock**, the fifth entry, shows the date and time ([below](#clock)). |
| Console | Open `nsh`. At the local prompt, 5 opens text entry and 9 submits the line. Enter on a USB keyboard opens Console. Type `exit` or press SW_INT at an empty prompt to return. |
| Network | Select IP and use 4/6 for addresses, MAC and lease details. DHCP requests a lease. Set static IP edits the IP, mask, gateway and DNS. Services toggles Telnet and HTTP. Only enable them on a trusted LAN. |
| Devices | View module responses. Press 5 for the expected pins and 4/6 to change devices. |
| System | Check uptime, clock, free heap and SPI flash. Change console font or scrollback (0/512/1024 bytes), or toggle VR1 pitch control (on by default) for the next Slide launch. |

The graphical editor accepts printable ASCII with LF line endings, up to 1 KiB and
95 columns per line. Use 2/8 or the wheel to move, 5 or click a line to edit using
the keypad editor, 3 to insert a blank line above the selected one, 6 to insert
one below it, 7 to delete the selected line, 9 to save, or 1 to exit. A new
line is selected, ready for 5. These actions also appear in the mouse footer.
Unsaved changes require confirmation before discarding. Saves replace internal
littlefs files atomically; USB text files are replaced through a recovery
journal, `/home/.usbedit`.

In the static IP editor, **4/6** move between octets. **2/8** add or subtract one,
and **3/9** add or subtract ten. Press **5** to review, then **5** again to apply.
**1** cancels. DHCP also asks for confirmation. Changing addresses can interrupt
network sessions. All menu settings last until reboot. The menu leaves `/etc/rc`
untouched, so the boot script still controls startup networking.

**SPI OK** means the chip answered a probe. **INT H/L** is a sample of the
interrupt line's logic level. Neither proves continuity of every wire. The CH9350
uses receive-only UART. **RX seen** records a parsed frame since startup and
**Unknown** means no frame has arrived. An idle keyboard or mouse may be silent.
Check the [wiring table](../README.md#hardware) if a module does not respond.

## The LCD console

The text on the LCD comes in two sizes, and lines that scrolled off the top
can be looked at again:

| Keys | Effect |
| --- | --- |
| Ctrl+- (or Ctrl and the keypad's -) | small text: 32 columns by 10 rows |
| Ctrl+= (Ctrl++), Ctrl+0 | normal text: 21 columns by 8 rows |
| PageUp, PageDown (with or without Shift) | a screen back or forward in the scrollback |
| Shift+Up, Shift+Down | a line back or forward |
| any other key | back to the live screen (and the key is typed) |

Changing the size keeps the text at the bottom: rows that no longer fit go to
the scrollback, and getting taller brings the latest ones back. A row written
at 32 columns keeps its end when the text is normal again, out of sight until
the next switch. While the screen is scrolled back it stays put, even when
programs print; the scrollback lives while the console shell does (512 bytes
by default, `sysctl console_history`). `sysctl console_font=small` in
`/etc/rc` starts with the small text.

## Settings and RAM

nnnix has about 13 KiB of heap. Shells are what use it up: each one, on the LCD
or over telnet, costs about 1.5-1.7 KiB (stack, task and shell state) while it
runs. `sysctl` turns such features off, or makes them start only when needed:

```
sysctl                     list the settings
sysctl -h                  explain them
sysctl console=ask         LCD launcher with optional shell (the default)
sysctl idle_logout=600     log out terminals idle for 10 minutes; 0 never
sysctl telnet_max=1 httpd=off
free                       heap, and how much of it is task stacks
free -l                    also the lowest free since boot or `free -r` (which starts it again)
```

| Setting | Values | RAM effect |
| --- | --- | --- |
| `console` | `off`, `ask`, `on` | `ask` (default) shows the launcher and starts a shell on demand. `on`: a shell always, restarted after logout. `off`: no shell; a running one logs out at once |
| `idle_logout` | seconds, `0` = never | a terminal without input for that long reads as end of file, so its shell logs out and frees its RAM. Busy commands are not interrupted. With `console=on` a new console shell starts right away |
| `telnet_max` | `0`-`3` | how many telnet sessions are accepted at once; sessions already open stay |
| `telnetd`, `httpd` | `on`, `off` | the same as `service ... start/stop`; Telnet allocates per session; Standard HTTP reserves a 1,152 B task stack and pins its XIP slot while enabled, even when idle |
| `watchdog` | `0`, `2`, `7`, `26` | seconds without the kernel daemon before the chip resets (default 26; 0 turns it off) |
| `console_font` | `normal`, `small` | the LCD's text: 21x8 with the 5x7 font, or 32x10 with a 3x5 one (also Ctrl+- and Ctrl+= on the keyboard). No RAM effect |
| `console_history` | bytes, `0`-`8192` | the LCD's scrollback, allocated while the console shell runs (default 512, about 30 lines); `0` keeps none. A size that does not fit in RAM is refused (`out of memory`) and the old scrollback kept |

Settings last until the next reset; put them in `/etc/rc` to apply them at boot,
for example:

```
sysctl console=ask idle_logout=900 telnet_max=2
```

On Standard, the port 23 listener is small and resident, but the Telnet
transport in `/bin/telnetio` loads into XIP only when a client connects.
All live terminals share its APROM slot. Once the final terminal and its
jobs exit, the slot can be reused without an immediate flash erase.
`sysctl telnetd=off` stops new logins; it does not kill existing shells.
`sysctl telnetd=on` allows new logins again. Neither the on/off setting nor a
local `launch` disables DHCP or outgoing connections. Diagnostic retains
built-in Telnet and HTTP handlers.

Standard boots with Telnet on and HTTP off. Use `service httpd start`
(or `sysctl httpd=on`) before an ordinary `nncp.py` or curl transfer,
then `service httpd stop` when done. On Standard, starting loads
`/bin/httpd2`, including the listener and handler. The service holds one
task stack and its XIP slot until stopped. Stopping drains an active transfer;
`launch` waits for an idle service to unload before allocating the next
program and restores enabled services afterward. The HTTP allowlist and
owner-checked PUT staging still apply; Standard refuses to replace native
service images through PUT. Use HTTP and Telnet only on a trusted LAN.

Before upgrading Standard, supply the matching `httpd2.nxe`, `telnetio.nxe`,
`menuui.nxe` and `nsh.nxe` using `nnupdate.py --bin build/bin`. The normal
launcher uses `/bin/menuui` when no local application owns the LCD; its
XIP pages are released before a game loads. If it is missing or broken,
the firmware still shows a minimal recovery screen and allows Console access. The updater reads back
staged bytes before the system shell moves the native image into place,
then checks required service images on SPI Flash before rebooting.
`nnupdate.py` uses Telnet to open HTTP only for transfers, restoring
it to off afterward if it was off before. If HTTP was already on it
leaves that setting alone. Diagnostic keeps its previous defaults. To recover missing or damaged service images without network
access, use a local console and USB storage, or boot Diagnostic.


Other memory is fixed: the kernel daemon, the file system task and the idle
task (about 3 KiB of stacks), and about 2.4 KiB of static data. `ps` shows each
task's stack size and the most it has used; `/proc/stacks` keeps the highest
use per stack size, also of tasks that have ended.


## File system notes

- `/usb` uses 8.3 names (case is ignored) and at most six path components,
  for example `/usb/a/b/c/d/e/file.txt`; deeper paths give "name too long".
  Several open files on the USB drive see each other's writes (the CH376S has
  one file open at a time; nnnix switches between them). An error while the
  drive writes back a file's size is reported by `close`, so `cp` and `mv`
  report it too, and `mv` then keeps the source.
  USB truncation of an existing nonempty file is refused: the controller
  would have to erase and recreate it, which could lose the original.
  This affects shell `>` and copy-overwrite; new or empty files and append
  still work. The graphical editor safely replaces supported small text
  files through its recovery journal.
- A regular USB file with a short name can be renamed within its own
  directory with `mv` or `rename()`. The new name must not exist; a
  case-only rename does nothing. The controller updates the existing FAT
  directory entry rather than copying the file. Close any handles for the
  source and destination paths first. USB directory renames and long-name aliases are not supported.
  When the controller cannot inspect the preceding directory entry to
  rule out a long-name alias, it refuses the rename rather than risking
  damage. Moves of ordinary files between directories can still copy
  and remove the source after a successful copy. This is not atomic
  replacement: the graphical editor uses a recoverable two-rename transaction instead.
  The Standard firmware's emergency rescue prompt has no `mv`: use cp,
  verify the destination, and remove the source separately.
- `cp` refuses to copy a file onto itself, also under another name (`./x`,
  `../dir/x`, or a different case on `/usb`); `mv` onto itself does nothing.
  It copies plain files only: a directory or a device as the source is
  refused before the destination is opened, so an existing destination stays
  as it was.
- When the USB module loses its power or stops answering, files open on
  `/usb` fail from then on (their data since the last close may be lost);
  the next use mounts the drive again. Old handles remain invalid even after
  repeated reconnects reuse the module's generation number. A diagnostic
  controller remount also invalidates old handles; reopen the file to use
  the current drive.
- If the file or USB connection changes while File Manager or the editor is
  open, reopen the folder or document before making changes. File Manager
  disables USB deletion while an editor save needs recovery; reconnect the
  original drive and reopen File Manager (or run `edit --recover`). Do not
  unplug the drive while a write is in progress. Host simulation does not
  validate which physical disconnect events the controller reports.
- At boot a blank flash is formatted. If the flash holds something that does
  not mount (damage, another format), it is left alone and `/` is unavailable;
  `mkfs /` then formats it. `mkfs` refuses while `/` is mounted.

## Programs

Commands that are not built in are loaded from `/bin/NAME` (or from a path
that contains `/`, such as `/usb/tool.nxe`); `help` lists both. The system's
programs, built from `bin/` and `user/` by `make standard` or
`make diagnostic` into `build/bin/`, are:

| Kind | Programs |
| --- | --- |
| Shell (Standard) | `nsh` |
| Files and text | `mkfile`, `sum`, `wc`, `head` (also `tail`), `grep`, `hexdump`, `ed`, `edit`, `picker`, `textinput` |
| System and network | `date`, `sysctl`, `netstat`, `nc`, `ntpdate`, `host`, `ping`, `wget`, `remote` |
| Media and games | `play`, `snake`, `tetris`, `flappy`, `slide`, `vox`, `voxsetup`, `clock` |
| Services (Standard, loaded by the firmware) | `telnetio`, `httpd2`, `menuui` |

Install them all at once. On an existing board, do this before flashing,
because the startup script and the Standard shell depend on them:

```
python3 tools/nnupdate.py --host BOARD_IP --bin build/bin
sudo python3 tools/nnupdate.py --iface eth1 --bin build/bin  # isolated test adapter
```

Other programs are NXE files built with the SDK on the NanoPi and uploaded
over HTTP:

```
make -C sdk
sudo python3 tools/nncp.py --iface eth1 put sdk/build/hello.nxe /bin/hello
```

A program's code runs from the chip's flash: the first run writes it into the
APROM above the firmware (a few tenths of a second, during which the buzzer's
sound stutters), later runs and reboots find it there. Only its data, stack and
allocations take RAM. `cat /proc/xip` shows what the area holds. Each run
checks the code found there against the CRC taken when it was written (a copy
that changed is dropped and written again: `damaged` in `/proc/xip`), and the
file's header and data against its own CRC, so a damaged or altered file is
refused (`not an executable`). Programs built before NXE version 3 must be
rebuilt.

They behave like built-in commands in pipelines, with redirection and `&`,
and Ctrl-C or `kill` stops them; their RAM (code, data, stack, and anything
they allocated) comes back when they end. A file that is not a valid NXE
program, or was damaged in transfer (CRC check), is refused with "not an
executable". See [sdk/README.md](../sdk/README.md) for writing programs.

### Keyboard, mouse and keys for programs (games)

A program that opens `/dev/input` (read only) gets the input devices for
itself: the USB keyboard and mouse (through the CH9350) and the board's 1-9
keypad. Until it closes the file (or ends), the keyboard types nothing into
the console. One program at a time: another gets `busy`. Each read returns
whole 8-byte events (`struct nn_input_event` in `lib/sys.h`), waiting for the
first; opened with `O_NONBLOCK`, a read with nothing waiting returns
`SYS_EAGAIN` at once, which suits a game loop.

| type | code | value | also |
| --- | --- | --- | --- |
| `NN_INPUT_KEY` | the HID usage (`NN_KEY_UP`, `NN_KEY_A` + n, ...; Shift, Ctrl, Alt are keys `0xe0`-`0xe7`) | 1 pressed, 0 released | `ch`: the character it types (with Shift and Caps Lock) |
| `NN_INPUT_MOUSE` | buttons (`NN_MOUSE_LEFT`, `_RIGHT`, `_MIDDLE`) | the wheel (signed) | `dx`, `dy`: motion (`dy` > 0 is down); motion is merged while nobody reads |
| `NN_INPUT_PAD` | the keypad's key, 1-9 | 1 pressed, 0 released | |
| `NN_INPUT_KNOB` | the ADC channel (7: the knob VR1 on PA7) | the position's low 8 bits | `ch`: its top 4 bits; `NN_KNOB_POSITION(e)` gives 0-4095 |

Every event has `ms`, the low 16 bits of the uptime. Keys do not repeat. The
queue holds 32 events; more are dropped until the program reads.

The board's **SW_INT** button is not an input: it ends the program holding
`/dev/input`, or, if none does, the one holding `/dev/lcd`. It works also on a
program stuck in a loop that never makes a system call (ended where it was
preempted), so a game that hangs cannot take the board's keyboard and display
with it. The kernel log says `input: SW_INT: ending pid N`. The keypad and
SW_INT are read every 20 ms; with no program holding `/dev/input` or
`/dev/lcd`, their presses go to the [LCD launcher](#lcd-launcher).

The knob VR1 is read with them while a program holds `/dev/input` (the ADC
is powered only then; `drivers/adc.c`, ADC7 at HCLK / 8): each scan reads
the conversion the last one started, the samples are smoothed, and an event
comes when the program opens the file and then when the position moves by 8
or reaches an end. A newer position replaces one still in the queue.

For a shell writing pixels through `cat ... > /dev/lcd`, SW_INT requests
a terminal interrupt instead of killing the protected shell. The command
closes the display and the foreground scripts stop while the login stays
alive. The log says `input: SW_INT: interrupting pid N`.

`keys` (`sdk/examples/keys.c`) prints the events (Esc or SW_INT ends it; `keys N`
after N), the knob as `knob 7 at N`.

### Games

`snake`, `tetris` and `flappy` (in `/bin`, from `bin/`) play on the LCD with
the USB keyboard or the board's keypad, the same keys in all three (a mouse
button is the action key too):

| | keyboard | keypad |
| --- | --- | --- |
| directions | arrows, or W A S D | 2 4 6 8 |
| action (turn in tetris, flap in flappy) | Space, Enter (the letter A is left) | 5 |
| quit | Esc, q | 1 |

- `snake`: eat the dots, grow, do not hit the walls or yourself; faster as it
  grows.
- `tetris`: left and right move (held, they repeat), up or the action key turns (moving
  aside if a wall is in the way), down drops faster; rows clear for 40, 100,
  300 or 1200 points times the level, which rises every 10 rows.
- `flappy`: the action key or up flaps; through the gaps, which narrow a little as the
  score grows.

After a game over, any key plays again and quit ends it; the best score of the
run is printed when it ends. A game takes about 4 KiB of APROM and 2.5 KiB of
RAM (its 1 KiB stack, a 1 KiB picture and its state) while it runs. They are also built for
the host (`make build/host/sim_tetris` ...): `tests/host/game_sim.c` runs one
on a simulated clock with keys from the command line and saves the screen as
PBM pictures.

### vox: a Minecraft 1.8 client

`vox` joins a Minecraft Java Edition 1.8.x server (protocol 47) and shows
the world in 3D on the LCD. The server must be in offline mode with
compression off; `tools/mcserver.sh` runs such a server on a computer
([the test server](VOX.md#the-test-server): Paper 1.8.8, the default terrain, survival mode on Easy).
Use Standard: run `make standard`, then follow the [installation order](OPERATIONS.md#installing-or-inspecting).
Stage the shell and service images from the working firmware or Diagnostic
before switching to Standard; install the Vox programs from the same build
([below](#installing-vox)). Existing worlds
retain their settings. Use `gamemode survival nnnix` on the server console
while the player is online if an existing player is still in creative mode.

Open **Games > Vox** in the launcher, or run `launch vox` from the shell,
to enter the server's IPv4 address, TCP port and the player's name on the LCD.
When you press **Connect** with valid values, they are remembered for the next
launch, even if the connection fails. Cancelling or entering an invalid
value does not change what is saved. Direct command-line connections
do not change it either.

The form is a program of its own, `/bin/voxsetup`: it and the game do not fit
in program flash together, so it ends before it starts `/bin/vox`. If
connecting fails, the LCD shows the error for a moment and Vox ends; open it
again to retry with the same values or to edit them.

Without saved values, the form uses the first line of `/etc/vox`
(`IP [PORT [NAME]]`), or port `25565` and player name `nnnix`.
It saves the IP and port in `/home/.vox-server` and the name in
`/home/.vox-name`, and leaves `/etc/vox` alone. Delete these two files to
return to the defaults.

| Action | Keyboard | Board keypad |
| --- | --- | --- |
| Select a row | Up/Down | 2/8 |
| Open the IPv4, port or name editor | Enter on the field, or click the field | 5 on the field |
| Enter a character | Type digits or dots in the editor | Tap 1–9; hold 2 for 0, 3 for a dot in IPv4 |
| Move the cursor or delete repeatedly | Arrow keys, Backspace, Delete | Hold 1, then 8 (EDIT), or 2 to delete |
| Keep or discard the draft | Enter or Esc | Hold 1, then 5 or 9 |
| Connect | Enter on Connect, or click Connect | 5 on Connect |
| Leave the form | Esc, or right-click | 1 (also interrupts a connection in progress) |

The fields launch the same `/bin/textinput` [nine-key editor](#textinput-enter-text-with-the-board-keypad) as Console, including its cursor controls and grayscale. A keypad number used to open a field never enters that number. Edits take
effect only on confirmation. The pad recognizes a hold after 500 ms and
applies it on release.

From a shell you can also specify the server directly and skip the screen:

```sh
launch vox 192.168.2.224
launch vox 192.168.2.224 25566
launch vox 192.168.2.224 25566 nnnix
launch vox -q 192.168.2.224      # start with the finer picture (F3)
```

`launch` ends the shell first; the game does not fit in program flash beside
it. When `/bin/voxsetup` is not installed, Vox without an address uses
`/etc/vox`.

With the test server's view-distance=3, Vox holds the startup screen until
all 49 chunks in the initial 7×7 view arrive. A stalled or missing chunk
fails the load instead of revealing an incomplete view. The persistent
Minecraft world remains on the server and is streamed as the player moves.

The view uses fixed 2×2 LCD sampling, including when walking
or turning. F3 switches to finer 2×1 sampling; press it again to
return to 2×2. Sampling only affects the image, not aim, collisions, entities
or packet handling.

Blocks near the player have their own shapes and textures: slabs, stairs,
fences, doors, glass, torches, redstone and more
([terrain, atlas and mobs](VOX_TERRAIN_ATLAS.md)). Animals and monsters are
drawn as gray boxes of the right size, at most four at a time. Point at one
within three blocks and its name appears; mine or left-click attacks it.

| | keypad | keyboard |
| --- | --- | --- |
| forward, back | 2, 8 | up, down (W, S) |
| turn left, right | 4, 6 | left, right |
| step left, right | | A, D (or [ and ]) |
| jump or respawn | 5 | Space |
| mine the block, or attack the mob, at the cross | hold 3 | hold = or left mouse |
| place or use the held item | 1 | Page Down or right mouse |
| next slot | 9 | mouse wheel in either direction |
| select a slot | | 1 to 9 |
| toggle backpack | 7 | E |
| move cursor in backpack | 2/4/6/8 | arrows or WASD |
| swap under cursor with selected slot | 5 | Space or Enter |
| swap under cursor with a specific slot | | 1 to 9 |
| chat | | T, type, Enter to send or Esc to cancel |
| look around | VR1 (up and down) | the mouse |
| end | SW_INT | Esc, q |

VR1's middle is level; it takes effect only once it is turned, so a knob
left anywhere does not tilt the view at the start; its ends look straight up
and down. The mouse looks as far (88.6 degrees each way). Looking up, the
picture is sky above the window; looking down, the usual window origin is
four blocks below the feet. Frame time depends on view angle, terrain and
flash I/O. See [how Vox works](VOX.md) for the renderer and the gray display.

There is no auto-jump: a block one high takes a jump (Space or 5). Blocks at
most half a block high are walked onto, as in 1.8: bottom slabs, stairs the
right way up, beds, cakes and daylight sensors. Where vox only has a
whole block for one of these, the first time the player walks into one it asks the
server what it is (a dig abort, which the server answers with the block)
and steps up a moment later; it remembers the last one asked about.

The four seven-segment digits show HP on the left and food on the right.
For example, `1807` means 18 HP and 7 food. The driver scans one digit per ms
on PC7 through PC4 and PE0 through PE7. A single writer can open `/dev/seg`
and write four ASCII digits. Closing its last descriptor blanks the display.

While mining, the LEDs PC12 to PC15 fill as the block breaks: the first at
once, one more each quarter of the time it takes. vox asks the server what
the block is (a cancel before each start, which the server answers with
the block) and works out the time as 1.8 does, from the block's hardness and
the tool held (tools/voxdig.py): dirt by hand 0.75 s, stone 7.5 s, stone
with a wooden pickaxe 1.15 s; five times longer in the air. It does not know
Efficiency or Haste: with those it still takes the time without them.
Until the server answers, vox goes by what the block probably is. When the
time is up the block goes from the picture at once; it comes back if the
server does not agree.
A one-byte write to `/dev/seg` starts such a bar: the time in 64 ms, 0 clears it.

The top line shows the held item, or the mob at the cross, then the frame
rate and the mode (S or C). The bottom line shows nine abbreviated items, with the
selected slot inverted. E opens the 27 backpack slots above the nine
hotbar slots. The footer shows the cursor item's name, numeric ID and
count. Esc returns to play. The server controls health, hunger, block
changes and item ownership. Hold mine until the block breaks.

T opens the last three lines of chat. Enter sends up to 63 printable ASCII
characters. Backspace edits. The last two lines appear for six seconds
during play. The first 320 bytes of each JSON component are read. The
client extracts text and plain arguments, omits styling and translation
keys, and substitutes ? for characters outside the LCD font.

Each run adds a line to `/home/vox.log`: why it ended, how many of the 49
chunks had come, the 3D frames drawn, and `gray late`, the missed gray
deadlines that restarted the phase schedule with a view on screen. To measure
the frame rate, see [tests and measurements](VOX.md#tests-and-measurements).
The HUD updates every eight 3D frames.

It draws only the blocks around the player: a 32 by 32 window, 12 blocks
high. Beyond the window the picture ends at the horizon.
Vox keeps a bounded terrain cache in `/.nnvoxa`, `/.nnvoxc*` and `/.nnvoxd`:
the 7 by 7 columns the server has in view (1 KiB per section, so about 49 KiB
on a superflat world and at most 784 KiB), the exact shapes for blocks near
the player (at most 480 KiB more, and a few KiB for each of the other
columns), and staging files.
Columns the server unloads
are removed. A new connection or dimension starts with an empty cache. When there is too little free flash
at launch, it plays without keeping columns. Moving the window can pause
briefly while it loads the next columns. A failed save invalidates that
column rather than loading its older blocks later. Earlier versions used
`/home/.vox-v2` and `/home/.vox-detail`; the form removes these caches when it
starts a game. The still older `/home/.vox` is not read or modified.
Run `make size-standard` for the built Vox slot and static RAM sizes. Its
task stack is 1,280 B, in addition to the program data and OS overhead. Use Games > Vox or
`launch vox` to release the shell's memory. The client handles the backpack,
crafting tables, furnaces and supported container windows, including large
chests. The host integration suite covers furnaces and large chests. Other
players, items on the ground and projectiles are not drawn. Item metadata is
read, and nested NBT tags are skipped; the server keeps the full stack.

#### Installing vox

`make standard` builds the programs and `build/mobs.vmb`, the names and sizes
of the mobs (without it they are all drawn alike). With Standard running:

```sh
python3 tools/nnupdate.py --host BOARD_IP --bin build/bin --vox-mobs build/mobs.vmb
```

This installs all programs and removes `/bin/voxmob` and `/bin/voxdetail`,
the names under which this version of Vox was tried before it replaced the
plain one. To copy the game alone, install all three of its programs:

```sh
python3 tools/nncp.py --host BOARD_IP put build/bin/vox.nxe /bin/vox
python3 tools/nncp.py --host BOARD_IP put build/bin/voxsetup.nxe /bin/voxsetup
python3 tools/nncp.py --host BOARD_IP put build/bin/textinput.nxe /bin/textinput
```

The launcher of an older firmware starts `/bin/vox`, which opens the form
itself, so either can be updated first.

### picker: select a file or folder

```sh
picker                         # select a file or folder, starting here
picker -f -e .txt /home        # select a text file
picker -d /usb                 # select a folder
```

Left-click a row or press 5 to open it. **This folder** selects the current
folder when the mode allows it. Right-click goes up, or cancels at the root;
1 or Esc cancels anywhere. The wheel scrolls only if a scrollbar is visible. For large folders,
use keypad 3/9 or click the PREV/NEXT buttons at the bottom when shown.

A selection prints its absolute path without opening or changing the file.
Cancelling prints nothing. Programs can use the
[SDK pipe protocol](../sdk/README.md#choosing-a-file-or-folder).

### textinput: enter text with the board keypad

```sh
textinput -t "player"       # English letters and digits
textinput -n 12345          # decimal digits
textinput -p 25565          # TCP port 1–65535
textinput -i -l "Server IPv4" 172.31.252.1   # IPv4 address with a custom title
```

The LCD shows a 3×3 guide with white keys, a pale mode badge and a dark-gray highlight on the held key. The highlights switch to plain black and white if grayscale is unavailable.
In letter mode, tap the same key repeatedly to cycle through its letters.
For example, tap 2 twice to get B; wait briefly or tap 1 to commit it
before pressing 2 again. When no letter is pending, tapping 1 inserts a
space. In digit mode, tap 1–9 for digits and hold 2 for zero. In IPv4 mode,
hold 3 for a dot. Hold 1 and release to open the menu. In text fields, 3
selects **abc**, 7 **ABC**, 6 **123**, and 4 **SYM**. All four choices
stay visible, including the current layer. 2 deletes repeatedly without
closing this menu; 5 confirms and 9 cancels.

Choose 8 (**EDIT**) to move the cursor or delete repeatedly. 4/6 move one
character left/right, 2/8 jump to the start/end, 5 deletes to the left
(**DEL**), and 7 deletes to the right (**FWD**). Press 1 to resume typing
at the cursor, or 9 to return to the menu. USB arrows, Home/End,
Backspace and Delete also work; Enter confirms, Escape cancels.

With a mouse, move to reveal the pointer and controls. Click the grid to
type; click a letter group repeatedly to cycle its characters. Click
**MENU** or right-click to change layers or open **EDIT**. The bottom
buttons provide **DEL**, **OK**, and **X** to cancel, plus **0** for digits
and a dot for IPv4. Clicking **SPACE** inserts a single space.

On confirmation the editor writes the text plus a NUL byte to stdout.
See [the SDK example](../sdk/README.md#entering-text-with-the-board-keypad)
if calling it from another program.

**Console without a USB keyboard:** open Console from the launcher and press
5 at the local command prompt. The editor starts with the line already typed.
Confirming puts the edited text back on the command line without running it;
press board key 9 separately to submit it. Cancel preserves the original line.
For example, enter `ls /home` with SYM for the slash. The shortcut does not
apply to Telnet or to programs reading terminal input.

### slide: a melody game for a slide instrument

`slide` opens its menu of folders and songs; `slide DIR` lists the charts in
DIR to choose one (`slide .` the current folder); `slide FILE.nns` plays one
straight away. A song scrolls its melody
from right to left. Hold the pitch cursor
on each note while it crosses the dotted line at the left, and blow for as
long as the note lasts; some notes glide from one pitch to another. The
buzzer plays what you blow through `/dev/tone` (below), three octaves above the
chart by default; Up/Down (keypad 2 / 8) on a song's title screen change that.
Lower is less shrill but sounds out of tune: below about 1400 Hz this buzzer
hardly sounds a note's own frequency, only its harmonics.

| | mouse | keyboard | keypad |
| --- | --- | --- | --- |
| pitch | move up and down | Up/Down or W/S: a semitone a press, repeating while held | 2 / 8 |
| blow | a button held | Space, Enter, Left/Right, A/D held | 4 or 5 held |
| next of knob off, knob on (VR1 sets the pitch), auto play | | F2 | 6 |
| volume | the wheel | - and = (and the keypad's - +) | 9 / 3 |
| stop the song, then quit | | Esc, q | 1 |

The dotted rows mark C3, C4 and C5, two pixels a semitone. A note scores
by the share of it blown within 3/4 of a semitone (PERFECT 90%, NICE 75%,
OK 60%, else MISS); notes of 60% or more build a combo worth up to twice
the points. The grade is from the average share: S 90, A 80, B 70, C 60,
D 50. In auto play the song plays itself, and its result says AUTO in place of
a grade; keypad 6 or F2 changes to it and back at any time, also during a
song (in the song list only F2: 6 is Find there). Options: `-a` auto play from the start, `-q` silent, `-v 0-10` volume (0, silent: turn it up with the volume keys; the title screen beeps each
change and the end reports the last one), `-x 1-10` scroll speed (4), `-k` the knob on from the start, `-r` the knob
turned the other way, `-w WAVE` the sound (`direct`; the
waves of `/dev/tone` below), `-s 1-64` mouse sensitivity (1/64 semitone per
count, 4), `-o 0-3` octaves above the chart (3). The volume steps are /dev/tone
volumes 0 12 20 28 36 45 54 64 75 87 100, meant to sound about equally apart
with the direct wave, where each note's is adjusted (`bin/buzzer.h`) so that they
sound about equally loud: the buzzer resonates at 2.8-3.1 kHz; `sh /home/vol.sh` on the board plays steps 1-10.

Charts come from trombone-game `.tmb` files on the computer: JSON ones (custom
charts and the Tootmaker's) and the game's own `trackdata.tmb` (.NET
BinaryFormatter; the title from `metadata_en.tmb` beside it):

```
python3 tools/mkslide.py -o ode.nns path/to/trackassets/ode     # a track folder or a .tmb
python3 tools/mkslide.py -d charts path/to/trackassets/*        # one 8.3 name per track (_1, _2 if two match)
python3 tools/mkslide.py info charts/ode.nns
python3 tools/nncp.py put charts/ode.nns /home/ode.nns
```


or copy them to the USB drive and play `launch slide /usb/ode.nns`. A chart is
80 bytes plus 12 a note (2-9 KiB); its header carries title, artist,
difficulty and year (format version 2; version 1 files, without the last
three, still play). Charts and recordings belong to their authors: keep
converted files out of this repository. The format is in `tools/mkslide.py`.
Charts must have at least one note, an exact file size, and nondecreasing
note starts. Every note must have a positive duration and fit within the
declared chart time (at most 2,147,352,575 ms). Slide validates note timing
while streaming, without loading the whole chart into RAM.
Slide can score at most 24 simultaneously active notes. If more than 24
overlap, excess notes only start earning credit when an earlier note ends;
they do not receive credit for the time before admission. A crowded display
may also show upcoming notes late even when the active notes fit.

Workshop charts are the same JSON `.tmb`, in
`steamapps/workshop/content/1059990/ID/`; their folders are numbers, so name
the output: `mkslide.py -o badapple.nns .../3515924663`.

`mkslide.py index charts -s path/to/trackassets` writes `charts/index.html`, a
page to look the charts up on the computer: title, artist, year, genre,
difficulty (from each track folder's metadata, with the title and artist also
in `-l LANG`, `zh-Hant` by default), length, tempo and note density, searchable
and sortable, each with the `slide` command to copy (`-b` sets the board folder,
`/home/slide` by default).

The menu, in four-level gray like the launcher, lists folders and songs.
Choosing a folder opens its song list, and choosing a song opens it straight
away. The list is kept in `/etc/slide`, one path a line (lines that do not
start with `/`, and past 16, are skipped). Without that file the menu shows
Internal (`/home`) and the USB chart folder (`/usb/slide`) when it exists,
or the USB root (`/usb`) otherwise. Existing sources are not changed
automatically. A row that is not there now (a USB drive taken out) shows
"Not here".

| | keypad | keyboard | mouse |
| --- | --- | --- | --- |
| choose | 2 / 8 | Up / Down | move |
| open the folder or song | 5 | Enter, Space | click |
| remove from the menu (5 again to confirm; the files stay) | 4 | Left | |
| leave | 1 | Esc, q | right-click |

The last row, **Add folder/song**, opens the general-purpose `/bin/picker`
at `/` with a `.nns` filter. It shows folders first, then matching files. Move the mouse
pointer to a row, then left-click or press 5 to open a folder, add a file,
or choose **This folder**. Choose `..`, press 4, or right-click to go up.
At the root, right-click cancels; 1 or Esc cancels anywhere. The wheel
moves the viewport only if there is a scrollbar.
Slide saves the chosen path to `/etc/slide`; the picker itself does not edit
that file. To use the picker from another program, see the
[SDK example](../sdk/README.md#choosing-a-file-or-folder).

The song list:

| | keypad | keyboard | mouse |
| --- | --- | --- | --- |
| choose | 2 / 8 (repeating) | Up / Down | move |
| a page down (past the end: the top) | | Page Down | |
| scroll speed (faster, past 10 back to 1 / slower) | 7 | ] / [ | |
| order: title, level, length, notes | 4 | Left / Right | |
| knob on / off | 6 | F2 | |
| play | 5 | Enter, Space | click |
| volume | 3 / 9 | - / = | |
| sound (wave) | | Tab | |
| search titles and file names | 6 opens the shared keypad editor | type; Backspace | |
| clear the search, then leave | 1 | Esc | right-click |

Rows show the title and level, the chosen one inverted; below it, its artist,
level, length and notes. After 0.4 s on a chart the buzzer plays its melody
from the first note, 12 s at a time. After a song, Esc goes back to the list.
The list keeps 20 bytes a chart (name, the title's first six letters for
sorting, level, length, notes; up to 250) and reads whole titles from the
files for the rows on screen and while searching (0.25 s after the last key).
In the song list, key 6 opens `/bin/textinput` with the current search already
filled in. Cancelling keeps the previous search; F2 still toggles the knob.
The devices are opened first and 1 KiB of heap is kept for the kernel; with
less memory than the list needs it holds as many charts as fit and says how
many were left out (`launch slide` frees the shell's memory).

With the knob enabled (keypad 6, F2, or `-k`), VR1 can set the pitch
across 28 semitones around middle C (`-r` reverses it). Moving the mouse
vertically or using Up/Down takes over immediately, even with VR1 enabled.
Turn the knob deliberately to take over again; small ADC fluctuations
do not override manual input.

Scroll speed: levels 1-10 are 30 40 50 60 70 80 90 100 120 150% of the
chart's own speed (from its note spacing), 4 by default; keypad 7 (or `]`)
goes one faster and past 10 back to 1, `[` one slower, on the list, the title
and while playing ("SPEED n" for a second). The LCD's crystal is slow (it
smears from about 20 frames a second; writing a frame takes 4.6 ms, so faster
writes or a faster controller scan do not help), so slower notes, which move
fewer pixels a frame, keep glides readable.

Use Standard for Slide. `make size-standard` reports the combined XIP
footprint of `slide` and `picker` while the picker is open.
The game uses about 4.1 KiB of heap while a song plays. Backing tracks are
not played yet.

### Tones: /dev/tone and `tone`

`/dev/audio` (8 kHz samples through a 98 kHz PWM) makes melodies hard to
hear on the magnetic buzzer. `/dev/tone` plays one tone at a time. Each write
is one or more little-endian 32-bit words (`lib/sys.h`):

| word | effect |
| --- | --- |
| 9600-2000000 | a frequency in 1/100 Hz (96 Hz-20 kHz), sounding until the next word or the close |
| 0 | silence |
| `NN_TONE_VOLUME(0-100)` = 0x80010000 + v | the volume |
| `NN_TONE_WAVE(0-6)` = 0x80020000 + w | the waveform |

Anything else is `invalid argument`. Opening starts silent, wave 0, volume 100.

| wave | sound |
| --- | --- |
| 0 `direct` | PWM4 switched at the note itself, as the board's own examples do: loudest, no interrupts. The volume is the share of on time, (v / 100)^2 of half the period (100: a square wave), so quiet notes are narrow pulses and sound thinner. |
| 1 `square`, 2 `pulse` (25%), 3 `saw`, 4 `triangle`, 5 `sine`, 6 `soft` (a saw's first six harmonics) | synthesized: TIMER0 at 32 kHz steps a 64-entry wave into the 98 kHz PWM. The volume scales the wave, so the timbre stays; notes rise in 4 ms and fall in 8 ms, without clicks. The interrupt takes up to 72 cycles (about 5% of the CPU while open). |

The buzzer follows only full on and off: the synthesized waves' levels through
the 98 kHz PWM stay quiet until close to full scale (heard on the board: volumes
up to 70 almost silent, 100 loud), so for volume use `direct`.

A new frequency starts at the end of the current period, so glides have no
clicks. `/dev/tone` shares the buzzer with `/dev/audio` and `/dev/adpcm`: one
of the three is open at a time (`busy`).

`tone [-w WAVE] [-v 0-100] HZ MS [HZ MS ...]` (an SDK example,
`sdk/examples/tone.c`) plays a sequence, 0 Hz a rest. The numbers may also
come as one quoted argument, because the shell takes at most 11:

```
tone 523 300 659 300 784 300 1047 600
tone -w soft -v 40 "659 230 0 20 659 230 0 20 698 250 784 500"
```

`tune [-v 0-100] [-n]` (`sdk/examples/tune.c`) checks the tuning. It counts
down 3 seconds to start a recorder (a phone next to the buzzer), then plays
notes from slide's pitch table for about 30 seconds. On the computer,
`python3 tools/tunecheck.py RECORDING` prints how many cents each note is off,
how much it wanders and how strong its harmonics are. The notes come from the
chip's internal oscillator, which may be off by about 1% (17 cents), all notes alike.

## Firmware updates

For network firmware updates, the nnnix bootloader must already be installed
in LDROM and CONFIG0 must select it at power-on. From a Linux test peer
with a dedicated adapter, one command updates the firmware:

```
sudo python3 tools/nnupdate.py --iface eth1 build/compact/nnnix.bin --bin build/bin
```

The example installs Standard; use `build/nnnix.bin` to install Diagnostic.
On a trusted LAN, use `--host BOARD_IP` instead of `--iface eth1`; the LAN
form does not need root. It uploads the image to a temporary `/home/.fw-*.bin` and runs
`fwupdate` on the board:

```
fwupdate FILE        stage FILE and restart through the bootloader, which installs it
fwupdate -n FILE     stage only: installed at the next boot through the bootloader
fwupdate -c          cancel a staged image
fwupdate             the update area, the bootloader and CONFIG0
reboot -p            restart like power-on (through the bootloader)
```

The image goes to an area at the end of the SPI flash, outside the file
system, and is read back before it counts as staged. The bootloader then
writes APROM and verifies it; if a reset or power loss interrupts that, it
starts over at the next power-on; if APROM already holds the staged image, it
is only marked installed. The old firmware keeps running if anything fails
before the restart. Only one update operation runs at a time. `reboot` (without `-p`) restarts APROM directly.

A staged image is also installed after programming APROM with Nu-Link (the
programmer resets the chip through the bootloader): `fwupdate -c` first if that
is not wanted. `tools/flash.py --boot aprom` sets CONFIG0 back to the factory
setting (start in APROM); `--show` reads CONFIG0, CONFIG1 and LDROM.
