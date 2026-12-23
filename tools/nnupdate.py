#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Update nnnix over the network: upload an APROM image, have the board stage it
and restart through its LDROM bootloader, wait until it is back, show the result.
With --bin, also (or only) install the programs for /bin (build/bin/*.nxe:
`play`, `ed`, `grep`... are programs, not part of the firmware).
If DIR contains nsh.nxe, install /bin before rebooting so the Standard
firmware can start its shell; the old firmware must still be reachable.
With --help-dir, also (or only) install text topics in /usr/share/help.
With --vox-atlas, --vox-models or --vox-mobs, install optional Vox resources in /usr/share/vox.

  sudo python3 tools/nnupdate.py --iface eth1 build/nnnix.bin --bin build/bin
  python3 tools/nnupdate.py --host BOARD_IP --help-dir help

Updating the image needs the bootloader in LDROM (tools/flash.py --ldrom build/boot.bin). The
board keeps running the old firmware if anything before the restart fails.
Telnet temporarily enables HTTP for transfers when it was off. One updater at a
time holds /.nnupdate-lock across reboot. After an abrupt interruption, confirm
no updater is running before removing the stale directory with rmdir.
"""
import argparse
from contextlib import contextmanager
import http.client
import os
from pathlib import Path
import re
import secrets
import signal
import sys
import time
import zlib

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from flash import check_image  # noqa: E402
from mknxe import NATIVE_IMAGES, validate_nxe  # noqa: E402
from nntest import Namespace, Telnet  # noqa: E402

SHELL_PROMPTS = (Telnet.PROMPT, Telnet.RESCUE)

TRANSFER_ERRORS = (OSError, RuntimeError, http.client.HTTPException)
DEPENDENCY_ERRORS = TRANSFER_ERRORS + (ValueError,)


def open_shell(ns, host, **options):
    t = Telnet(ns, host=host, **options)
    try:
        prompt, _ = t.read_until_any(SHELL_PROMPTS)
        if prompt == SHELL_PROMPTS[1]:
            raise RuntimeError('board is at rescue$: close other sessions or foreground apps and retry; '
                               'if the shell is missing or invalid, restore /bin/nsh via nncp.py or USB, '
                               'then reconnect and rerun nnupdate (use service httpd start before nncp.py)')
        return t
    except TRANSFER_ERRORS:
        t.close()
        raise


class Direct:
    """The board is reachable from here: no namespace."""
    def call(self, fn, *args):
        return fn(*args)


def connect_http(host, timeout=30):
    # The listener is applied by kd on the next poll. Retry the TCP open
    # only, never replay a PUT whose request may already have reached it.
    deadline = time.monotonic() + 3
    while True:
        c = http.client.HTTPConnection(host, 8080, timeout=timeout)
        try:
            c.connect()
            return c
        except OSError as exc:
            c.close()
            if not isinstance(exc, ConnectionRefusedError) or time.monotonic() >= deadline:
                raise
            time.sleep(0.1)


def put(host, path, data):
    c = connect_http(host)
    try:
        c.request('PUT', path, body=data, headers={'Content-Length': str(len(data))})
        r = c.getresponse()
        r.read()
        return r.status
    finally:
        c.close()


def get(host, path):
    c = connect_http(host)
    try:
        c.request('GET', path)
        r = c.getresponse()
        if r.status != 200:
            raise RuntimeError(f'GET {path}: HTTP {r.status}')
        return r.read()
    finally:
        c.close()


def program_slot(name, data):
    text, _, stack = validate_nxe(data, native=name if name in NATIVE_IMAGES else None)
    if name == 'nsh' and stack > 1536:  # user/rescue.h NSH_NXE_STACK
        raise ValueError('shell requires more than 1536 bytes of stack')
    return (32 + text + 511) // 512 * 512


def read_programs(folder):
    files = sorted((f for f in folder.glob('*.nxe') if f.stem != 'lcd' and f.is_file()),
                   key=lambda f: (f.stem == 'nsh', f.name))
    if not files:
        raise RuntimeError(f'no programs (*.nxe) in {folder}')
    programs = []
    for f in files:
        if not re.fullmatch(r'[a-zA-Z0-9_.-]{1,31}', f.stem) or f.stem in ('.', '..') or f.stem.startswith('.http-'):
            raise RuntimeError(f'invalid program filename: {f.name!r}')
        data = f.read_bytes()
        try:
            program_slot(f.stem, data)
        except ValueError as exc:
            raise RuntimeError(f'{f}: {exc}') from exc
        programs.append((f.stem, data))
    return programs


def install_programs(ns, host, programs):
    t = open_shell(ns, host)
    try:
        t.cmd('mkdir /bin', timeout=FS_WRITE_TIMEOUT)        # an error if it is there already
        # Retired; do not leave an old command installed. The mob version of
        # vox was /bin/voxmob before it became /bin/vox.
        retired = ['/bin/lcd']
        if 'vox' in (name for name, _ in programs):
            retired += ['/bin/voxmob', '/bin/voxdetail']
        for path in retired:
            t.cmd(f'rm {path}', timeout=FS_WRITE_TIMEOUT)
        t.send('exit\r\n')
        t.wait_closed()
    finally:
        t.close()
    for name, data in programs:
        path = f'/bin/{name}'
        if name in NATIVE_IMAGES or name == 'nsh':
            install_native(ns, host, path, data)
        else:
            status = ns.call(put, host, path, data)
            if status not in (201, 204):
                raise RuntimeError(f'{path}: HTTP {status}')
    print(f'installed in /bin: {" ".join(name for name, _ in programs)}')


HELP_DIR = '/usr/share/help'
FS_WRITE_TIMEOUT = 25  # littlefs directory changes can include metadata compaction
HELP_NAME = re.compile(r'[a-z0-9_-]{1,27}\.txt')


def read_help(folder):
    files = sorted(f for f in folder.glob('*.txt') if f.is_file())
    if not files:
        raise RuntimeError(f'no help topics (*.txt) in {folder}')
    for f in files:
        if not HELP_NAME.fullmatch(f.name):
            raise RuntimeError(f'invalid help topic filename: {f.name!r}')
    return [(f.name, f.read_bytes()) for f in files]


def shell_status(t, command, timeout=5):
    output = t.cmd(command, timeout=timeout).strip()
    status = t.cmd('echo $?').strip()
    if not re.fullmatch(r'[0-9]{1,3}', status):
        raise RuntimeError(f'{command}: could not read shell exit status')
    return int(status), output


def checked(t, command):
    timeout = FS_WRITE_TIMEOUT if command.split()[0] in ('mkdir', 'rmdir', 'mv', 'cp', 'rm') else 5
    status, output = shell_status(t, command, timeout)
    if status:
        raise RuntimeError(f'{command}: {output or "exit " + str(status)}')


def close_shell(t):
    t.send('exit\r\n')
    t.wait_closed()


# A full transaction may span several HTTP batches and a board reset. A
# littlefs directory serializes cooperating hosts even while Telnet is closed.
UPDATE_LOCK = '/.nnupdate-lock'


@contextmanager
def update_lock(ns, host):
    acquired = False
    try:
        t = open_shell(ns, host)
        try:
            try:
                checked(t, f'mkdir {UPDATE_LOCK}')
            except TRANSFER_ERRORS as exc:
                raise RuntimeError(f'cannot acquire {UPDATE_LOCK}: {exc}; if an interrupted '
                                   f'update left it, confirm no updater is running before rmdir {UPDATE_LOCK}') from exc
            acquired = True
            close_shell(t)
        finally:
            t.close()
        yield
    finally:
        if acquired:
            failed = sys.exc_info()[0] is not None
            try:
                t = open_shell(ns, host)
                try:
                    checked(t, f'rmdir {UPDATE_LOCK}')
                    close_shell(t)
                finally:
                    t.close()
            except TRANSFER_ERRORS as exc:
                msg = f'could not release {UPDATE_LOCK}: {exc}; after recovery run rmdir {UPDATE_LOCK}'
                if not failed:
                    raise RuntimeError(msg) from exc
                print(f'nnupdate: {msg}', file=sys.stderr)


def wait_http(host):
    # GET is read-only. / is outside both file roots, so a 403 demonstrates
    # an actual serving worker without reading a file, not just TCP LISTEN.
    deadline = time.monotonic() + 12
    while True:
        c = None
        try:
            c = connect_http(host, timeout=2)
            c.request('GET', '/')
            r = c.getresponse()
            r.read()
            if r.status != 403:
                raise RuntimeError(f'HTTP readiness probe returned {r.status}, expected 403')
            return
        except (OSError, http.client.HTTPException) as exc:
            if time.monotonic() >= deadline:
                raise RuntimeError(f'HTTP did not become ready: {exc}') from exc
            time.sleep(0.2)
        finally:
            if c is not None:
                c.close()


@contextmanager
def maintenance_http(ns, host):
    """Enable HTTP over Telnet only for one pre- or post-reboot batch."""
    restore = False
    failed = False
    try:
        t = open_shell(ns, host)
        try:
            status = re.search(r'(?m)^httpd[ \t]+(on|off)[ \t]*\r?$', t.cmd('service'))
            if not status:
                raise RuntimeError('could not read HTTP service state')
            if status[1] == 'off':
                restore = True   # clean up even if the command's reply is lost
                checked(t, 'service httpd start')
            close_shell(t)
        finally:
            t.close()
        ns.call(wait_http, host)
        yield
    except BaseException:
        failed = True
        raise
    finally:
        if restore:
            try:
                t = open_shell(ns, host)
                try:
                    checked(t, 'service httpd stop')
                    close_shell(t)
                finally:
                    t.close()
            except TRANSFER_ERRORS as exc:
                if not failed:
                    raise RuntimeError(f'could not restore HTTP to off: {exc}') from exc
                print(f'nnupdate: could not restore HTTP to off: {exc}', file=sys.stderr)


def install_native(ns, host, path, data):
    # Keep the control connection that can undo publication, before any PUT.
    # Freeze the candidate outside both HTTP roots before verifying it. Neither
    # the backup nor the file actually renamed into /bin is HTTP-writable.
    t = open_shell(ns, host)
    nonce = secrets.token_hex(6)
    stage = '/home/.service-' + nonce
    private, backup = '/.nnnew-' + nonce, '/.nnold-' + nonce
    old = None
    published = keep_backup = False

    def unlink_if_present(shell, name):
        if not shell_status(shell, f'test -e {name}')[0]:
            checked(shell, f'rm {name}')

    def undo(shell):
        nonlocal keep_backup
        if old is not None:
            # cp leaves the protected backup intact until verified; first copy
            # into our private temp, then publish by same-filesystem rename.
            checked(shell, f'cp {backup} {private}')
            checked(shell, f'mv {private} {path}')
            if ns.call(get, host, path) != old:
                raise RuntimeError('restored file failed byte verification')
            keep_backup = False
        else:
            unlink_if_present(shell, path)

    try:
        if not shell_status(t, f'test -e {path}')[0]:
            checked(t, f'test -f {path}')
            old = ns.call(get, host, path)
            checked(t, f'cp {path} {backup}')
            checked(t, f'cp {backup} {stage}')
            if ns.call(get, host, stage) != old:
                raise RuntimeError(f'{path}: backup readback differs from original')
        status = ns.call(put, host, stage, data)
        if status not in (201, 204):
            raise RuntimeError(f'{path}: HTTP {status}')
        checked(t, f'mv {stage} {private}')
        checked(t, f'cp {private} {stage}')
        if ns.call(get, host, stage) != data:
            raise RuntimeError(f'{path}: staged readback differs from local image')
        # A lost reply is not proof the rename failed. From here on restore
        # even if the shell command itself raises.
        published = True
        checked(t, f'mv {private} {path}')
        if ns.call(get, host, path) != data:
            raise RuntimeError(f'{path}: installed readback differs from local image')
    except BaseException as exc:
        if published:
            keep_backup = old is not None
            try:
                undo(t)
            except TRANSFER_ERRORS:
                # Command may already have completed. Retry the idempotent
                # restoration, using the untouched backup and a fresh prompt.
                t.close()
                t = None
                try:
                    t = open_shell(ns, host)
                    undo(t)
                except TRANSFER_ERRORS as rollback:
                    where = f'; backup retained at {backup}' if keep_backup else ''
                    raise RuntimeError(f'{exc}; could not restore {path}{where}: {rollback}') from exc
        raise
    finally:
        failed = sys.exc_info()[0] is not None
        try:
            for name in (stage, private, *(() if keep_backup else (backup,))):
                try:
                    if t is None:
                        t = open_shell(ns, host)
                    try:
                        unlink_if_present(t, name)
                    except TRANSFER_ERRORS:
                        t.close()
                        t = None
                        t = open_shell(ns, host)
                        unlink_if_present(t, name)
                except TRANSFER_ERRORS as cleanup:
                    msg = f'could not clean {name}: {cleanup}'
                    if not failed:
                        raise RuntimeError(msg) from cleanup
                    print(f'nnupdate: {msg}', file=sys.stderr)
        finally:
            if t is not None:
                t.close()


def install_share_file(ns, host, t, path, data, prefix):
    # HTTP permits only /home and /bin. Use a same-filesystem move after
    # validating the staging bytes; read the installed bytes back via a copy.
    stage = '/home/.' + prefix + '-' + secrets.token_hex(6)
    backup = stage + '.old'
    kept = False
    publish_attempted = False
    try:
        status = ns.call(put, host, stage, data)
        if status not in (201, 204):
            raise RuntimeError(f'{path}: HTTP {status}')
        if ns.call(get, host, stage) != data:
            raise RuntimeError(f'{path}: staged readback differs from local file')
        if not shell_status(t, f'test -e {path}')[0]:
            checked(t, f'test -f {path}')
            checked(t, f'cp {path} {backup}')
            kept = True
        publish_attempted = True
        checked(t, f'mv {stage} {path}')
        checked(t, f'cp {path} {stage}')
        if ns.call(get, host, stage) != data:
            raise RuntimeError(f'{path}: installed readback differs from local file')
    except TRANSFER_ERRORS as exc:
        if publish_attempted:
            try:
                if kept:
                    checked(t, f'mv {backup} {path}')
                elif not shell_status(t, f'test -e {path}')[0]:
                    checked(t, f'rm {path}')
            except TRANSFER_ERRORS as rollback:
                where = f'; prior copy is at {backup}' if kept else ''
                raise RuntimeError(f'{exc}; could not restore {path}{where}: {rollback}') from exc
        raise
    else:
        if kept:
            checked(t, f'rm {backup}')
    finally:
        try:
            t.cmd(f'rm {stage}', timeout=FS_WRITE_TIMEOUT)
        except TRANSFER_ERRORS:
            print(f'nnupdate: could not clean {stage}', file=sys.stderr)


def install_share(ns, host, dest, files, prefix):
    t = open_shell(ns, host)
    try:
        for path in ('/usr', '/usr/share', dest):
            if shell_status(t, f'test -d {path}')[0]:
                checked(t, f'mkdir {path}')
        for name, data in files:
            install_share_file(ns, host, t, f'{dest}/{name}', data, prefix)
        t.send('exit\r\n')
        t.wait_closed()
    finally:
        t.close()
    print(f'installed in {dest}: {" ".join(name for name, _ in files)}')


def install_help(ns, host, files):
    install_share(ns, host, HELP_DIR, files, 'help')


def read_vox_atlas(path):
    with path.open('rb') as stream:
        data = stream.read(65541)
    sizes = {b'VXT1': 4100, b'VXT2': 65540}
    if len(data) != sizes.get(data[:4], -1):
        raise RuntimeError(f'{path}: expected a complete VXT1 or VXT2 atlas')
    return data


def read_vox_models(path):
    """Accepts only a complete VXM1 table of nonempty packed boxes."""
    with path.open('rb') as stream:
        data = stream.read(83)
    if len(data) != 82 or data[:4] != b'VXM1' or any((b & 15) > (b >> 4) for b in data[4:]):
        raise RuntimeError(f'{path}: expected a complete VXM1 model table with valid box bounds')
    return data


def read_vox_mobs(path):
    """Accept a complete VMB1 table with bounded dimensions and HUD labels."""
    with path.open('rb') as stream:
        data = stream.read(645)
    if len(data) != 644 or data[:4] != b'VMB1':
        raise RuntimeError(f'{path}: expected a complete VMB1 mob catalogue')
    for offset in range(4, len(data), 20):
        width = int.from_bytes(data[offset:offset+2], 'little')
        height = int.from_bytes(data[offset+2:offset+4], 'little')
        name, sep, tail = data[offset+4:offset+20].partition(b'\0')
        if not (1 <= width <= 4096 and 1 <= height <= 4096 and sep and
                1 <= len(name) <= 11 and all(32 <= c <= 126 for c in name) and not any(tail)):
            raise RuntimeError(f'{path}: invalid VMB1 dimensions or HUD label')
    return data


def firmware_identity(data):
    # Firmware pads the last word with the erased flash value, then records
    # the rounded size and CRC (kernel/fwupdate.c:image_pass).
    image = data + b'\xff' * (-len(data) % 4)
    check_image(image)
    return len(image), zlib.crc32(image)


def preflight_dependencies(ns, host, image, required, supplied):
    room = 128 * 1024 - (len(image) + 511) // 512 * 512
    needed = 0
    for name in required:
        try:
            module = supplied[name] if name in supplied else ns.call(get, host, '/bin/' + name)
            span = program_slot(name, module)
            cap = {'telnetio': 1024, 'httpd2': 4096}.get(name)
            # Service reservations are part of the new httpd2 firmware layout,
            # not of older versions that use the dynamic native allocator.
            if 'httpd2' in required and cap and span > cap:
                raise ValueError(f'{name} exceeds its {cap}-byte service slot')
            needed += cap if cap and "httpd2" in required else span
        except DEPENDENCY_ERRORS as exc:
            raise RuntimeError(f'install a valid {name}.nxe with --bin before this firmware update: {exc}') from exc
    if needed > room:
        raise RuntimeError(f'boot dependencies need {needed} B of XIP together; target has {room} B')


def update(ns, host, data):
    size, crc = firmware_identity(data)
    remote = '/home/.fw-' + secrets.token_hex(6) + '.bin'
    with maintenance_http(ns, host):
        print(f'uploading {len(data)} bytes to {remote}')
        status = ns.call(put, host, remote, data)
        if status not in (201, 204):
            raise RuntimeError(f'{remote}: HTTP {status}')
        if ns.call(get, host, remote) != data:
            raise RuntimeError(f'{remote}: readback differs from local firmware')

    t = open_shell(ns, host)
    try:
        before = t.cmd('uname').strip()
        print(f'running: {before}')
        t.send(f'fwupdate {remote}\r\n')
        try:
            t.read_until('restarting through the bootloader', 60)
        except OSError:           # Python 3.9's socket.timeout is not a TimeoutError
            raise RuntimeError('not staged: ' + t.text.strip().replace('\r\n', ' | ')) from None
    finally:
        t.close()                 # reset means no FIN
    print('staged; the bootloader is installing it')
    started = time.monotonic()
    time.sleep(3)
    while True:
        try:
            t = open_shell(ns, host, timeout=5, connect_within=5)
            break
        except (OSError, TimeoutError, ConnectionError):
            if time.monotonic() - started > 120:
                raise RuntimeError('the board did not come back within 2 minutes') from None
            time.sleep(1)
    try:
        after = t.cmd('uname').strip()
        info = t.cmd('fwupdate').strip()
        expected = f'update area: installed, {size} bytes, crc {crc:08x}'
        if not after.startswith('nnnix ') or expected not in info.splitlines():
            observed = info.replace('\r\n', ' | ')
            raise RuntimeError(f'could not verify installed update ({after}; {observed}); '
                               f'expected {expected}; source left at {remote}')
        checked(t, f'rm {remote}')
        t.send('exit\r\n')
        t.wait_closed()
    finally:
        t.close()
    print(f'back after {time.monotonic() - started:.0f} s: {after}\n' + info.replace('\r\n', ' | '))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('image', type=Path, nargs='?')
    parser.add_argument('--bin', type=Path, metavar='DIR', help='install DIR/*.nxe in /bin (before reboot if it contains native images or nsh.nxe)')
    parser.add_argument('--help-dir', type=Path, metavar='DIR',
                        help='install DIR/*.txt in /usr/share/help (after the update)')
    parser.add_argument('--vox-atlas', type=Path, metavar='FILE',
                        help='install FILE as /usr/share/vox/terrain.vxt')
    parser.add_argument('--vox-models', type=Path, metavar='FILE',
                        help='install FILE as /usr/share/vox/models.vxm')
    parser.add_argument('--vox-mobs', type=Path, metavar='FILE',
                        help='install FILE as /usr/share/vox/mobs.vmb')
    parser.add_argument('--host', default='198.18.0.2')
    parser.add_argument('--iface', help='temporarily use this unused adapter (requires root)')
    args = parser.parse_args()
    if not (args.image or args.bin or args.help_dir or args.vox_atlas or args.vox_models or args.vox_mobs):
        parser.error('nothing to do: give an image, --bin DIR, --help-dir DIR, --vox-atlas FILE, --vox-models FILE, or --vox-mobs FILE')
    if args.iface and args.host != '198.18.0.2':
        parser.error('--iface uses the isolated 198.18.0.0/30 test network')
    if args.iface and os.geteuid() != 0:
        parser.error('--iface requires root for the temporary network namespace')
    try:
        data = args.image.read_bytes() if args.image else None
        help_files = read_help(args.help_dir) if args.help_dir else None
        vox_files = []
        if args.vox_atlas:
            vox_files.append(('terrain.vxt', read_vox_atlas(args.vox_atlas)))
        if args.vox_models:
            vox_files.append(('models.vxm', read_vox_models(args.vox_models)))
        if args.vox_mobs:
            vox_files.append(('mobs.vmb', read_vox_mobs(args.vox_mobs)))
        if data is not None:
            try:
                firmware_identity(data)
            except SystemExit as exc:
                raise RuntimeError(str(exc)) from None
        programs = read_programs(args.bin) if args.bin else None
        before_update = data is not None and programs and any(name in ('nsh', *NATIVE_IMAGES) for name, _ in programs)

        def run(ns):
            if data is not None:
                required = [name for name in NATIVE_IMAGES if
                            b'/bin/' + name.encode() + b'\0' in data]
                # A Standard shell may depend on no native service (old
                # firmware). Diagnostic has its own shell and no such marker.
                if required or b'/bin/nsh\0' in data:
                    required.append('nsh')
                if before_update or required:
                    with maintenance_http(ns, args.host):
                        if before_update:
                            # Reject an incomplete bundle before changing even
                            # the old board's working copies. Then verify the
                            # files actually installed, not just the inputs.
                            preflight_dependencies(ns, args.host, data, required, dict(programs))
                            install_programs(ns, args.host, programs)
                        preflight_dependencies(ns, args.host, data, required, {})
                update(ns, args.host, data)
            after_bin = args.bin and not before_update
            if after_bin or help_files is not None or vox_files:
                with maintenance_http(ns, args.host):
                    if after_bin:
                        install_programs(ns, args.host, programs)
                    if help_files is not None:
                        install_help(ns, args.host, help_files)
                    if vox_files:
                        install_share(ns, args.host, '/usr/share/vox', vox_files, 'vox-atlas')
        def locked(ns):
            with update_lock(ns, args.host):
                run(ns)
        if args.iface:
            with Namespace(args.iface) as ns:
                locked(ns)
        else:
            locked(Direct())
    except (OSError, RuntimeError, TimeoutError, ConnectionError, http.client.HTTPException) as exc:
        print(f'nnupdate: {exc}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    # Give SIGTERM the same unwinding/rollback path as Ctrl-C. Abrupt
    # process/power loss leaves a visible lock instead of racing a new job.
    def interrupted(_signum, _frame):
        raise KeyboardInterrupt()
    signal.signal(signal.SIGTERM, interrupted)
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit('nnupdate: interrupted')
