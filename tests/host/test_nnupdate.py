#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise nnupdate using local files and a simulated shell and HTTP server."""
from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, call, patch
import zlib

ROOT = Path(__file__).resolve().parents[2]
SIM = ROOT / 'build/host/sim_nsh'
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / 'tools'))
import nnupdate  # noqa: E402


def nxe(payload=b'\0\0\0\0', *, native=None, stack=0):
    head = struct.pack('<IHHIIIIHHII', nnupdate.NATIVE_IMAGES.get(native, 0x3145584e), 3, 2, len(payload), 0, 0, 1, 0, 0, stack,
                       zlib.crc32(payload))
    return head + struct.pack('<I', zlib.crc32(head)) + payload


# Nine bytes exercises the board's erased-value padding for the last word.
IMAGE = struct.pack('<II', 0x20004000, 9) + b'\0'


class Board:
    def __init__(self, root):
        self.root = root
        root.mkdir()
        (root / 'home').mkdir()
        (root / 'bin').mkdir()
        self.status = 0
        self.http = False
        self.corrupt_at = 0
        self.put_error = 0
        self.puts = []
        self.gets = []
        self.commands = []
        self.timeouts = []
        self.closed = 0

    def read_until(self, _prompt):
        return ''

    def read_until_any(self, prompts):
        return prompts[0], ''

    def send(self, line):
        self.commands.append(line)

    def wait_closed(self):
        pass

    def close(self):
        self.closed += 1

    def path(self, name):
        return self.root / name.lstrip('/')

    def cmd(self, command, timeout=5):
        self.commands.append(command)
        self.timeouts.append((command, timeout))
        if command == 'echo $?':
            return str(self.status)
        op, *args = command.split()
        if op == 'service':
            self.status = 0
            if not args:
                return f'telnetd  on\r\nhttpd    {"on" if self.http else "off"}\r\n'
            assert args in (['httpd', 'start'], ['httpd', 'stop'])
            self.http = args[1] == 'start'
            return ''
        if op == 'test':
            flag, name = args
            found = {'-e': Path.exists, '-f': Path.is_file, '-d': Path.is_dir}[flag](self.path(name))
            self.status = int(not found)
            return ''
        names = list(map(self.path, args))
        try:
            if op == 'mkdir':
                names[0].mkdir()
            elif op == 'rmdir':
                names[0].rmdir()
            elif op == 'rm':
                names[0].unlink()
            elif op == 'cp':
                shutil.copyfile(*names)
            elif op == 'mv':
                names[0].replace(names[1])
            else:
                raise AssertionError(command)
        except OSError as exc:
            self.status = 1
            return str(exc)
        self.status = 0
        return ''

    def put(self, _host, name, data):
        if not self.http:
            raise ConnectionRefusedError("HTTP is off")
        self.puts.append((name, data))
        if (not name.startswith(('/home/', '/bin/')) or
                name in ('/bin/httpd', '/bin/httpio', '/bin/telnetio', '/bin/menuui')):
            return 403
        if self.put_error:
            return self.put_error
        self.path(name).write_bytes(data)
        return 201

    def get(self, _host, name):
        if not self.http:
            raise ConnectionRefusedError("HTTP is off")
        if not name.startswith(('/home/', '/bin/')):
            raise AssertionError('GET outside the actual HTTP roots')
        self.gets.append(name)
        return b'wrong bytes' if len(self.gets) == self.corrupt_at else self.path(name).read_bytes()


class Update(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.here = Path(tmp.name)
        self.help_dir = self.here / 'help'
        self.help_dir.mkdir()
        self.bins = self.here / 'bin'
        self.bins.mkdir()
        self.image = self.here / 'image.bin'
        self.image.write_bytes(IMAGE)
        self.board = Board(self.here / 'target')
        self.log = io.StringIO()

    def run_cli(self, *args):
        with patch.object(sys, 'argv', ['nnupdate.py', '--host', 'board.test', *map(str, args)]):
            with redirect_stdout(self.log), redirect_stderr(self.log):
                return nnupdate.main()

    def target(self):
        return patch.multiple(nnupdate, Telnet=Mock(return_value=self.board),
                              put=self.board.put, get=self.board.get, wait_http=Mock())

    def test_help_stages_only_inside_http_roots_and_leaves_binary_text(self):
        self.board.path('/usr/share/help').mkdir(parents=True)
        self.board.path('/usr/share/help/a.txt').write_bytes(b'old help')
        (self.help_dir / 'a.txt').write_bytes(b'$(not-a-command)\n')
        (self.help_dir / 'z.txt').write_bytes(b'z\n')
        with self.target():
            self.assertEqual(self.run_cli('--help-dir', self.help_dir), 0, self.log.getvalue())
        self.assertEqual(self.board.path('/usr/share/help/a.txt').read_bytes(), b'$(not-a-command)\n')
        self.assertEqual(self.board.path('/usr/share/help/z.txt').read_bytes(), b'z\n')
        self.assertTrue(all(n.startswith('/home/.help-') for n, _ in self.board.puts))
        self.assertEqual(len(self.board.gets), 4)
        self.assertEqual(list(self.board.path('/home').iterdir()), [])
        self.assertEqual(self.board.closed, 5)
        moves = [timeout for cmd, timeout in self.board.timeouts if cmd.startswith('mv ')]
        self.assertTrue(moves)
        self.assertTrue(all(20 <= timeout <= 30 for timeout in moves))
        self.assertTrue(all(timeout == 5 for cmd, timeout in self.board.timeouts if cmd.startswith('test ')))


    def test_bad_help_readback_retains_old_content(self):
        (self.help_dir / 'a.txt').write_bytes(b'new help')
        path = self.board.path('/usr/share/help/a.txt')
        path.parent.mkdir(parents=True)
        for fail_readback in (1, 2):
            with self.subTest(fail_readback=fail_readback):
                path.write_bytes(b'old help')
                self.board.gets.clear()
                self.board.corrupt_at = fail_readback
                with self.target():
                    self.assertEqual(self.run_cli('--help-dir', self.help_dir), 1)
                self.assertEqual(path.read_bytes(), b'old help')
                self.assertEqual(list(self.board.path('/home').iterdir()), [])
        self.assertIn('staged readback differs', self.log.getvalue())
        self.assertIn('installed readback differs', self.log.getvalue())

    def test_failed_readback_does_not_leave_a_new_help_topic(self):
        (self.help_dir / 'new.txt').write_bytes(b'new topic')
        self.board.corrupt_at = 2
        with self.target():
            self.assertEqual(self.run_cli('--help-dir', self.help_dir), 1)
        self.assertFalse(self.board.path('/usr/share/help/new.txt').exists())

    @unittest.skipUnless(SIM.is_file(), 'build the nsh simulator for the help round trip')
    def test_repo_topics_install_and_run_in_simulated_shell(self):
        topics = ROOT / 'help'
        with self.target():
            self.assertEqual(self.run_cli('--help-dir', topics), 0, self.log.getvalue())
        dest = self.board.root / 'cp-help'
        result = subprocess.run([SIM, '--fs-root', self.board.root],
                                input=f'help cp > {dest}\necho status=$?\nexit\n',
                                text=True, capture_output=True, timeout=5, check=True)
        self.assertIn('status=0', result.stdout)
        self.assertEqual(dest.read_bytes(), (topics / 'cp.txt').read_bytes())

    def test_vox_atlas_validates_stages_verifies_and_restores(self):
        atlas = self.here / 'terrain.vxt'
        data = b'VXT1' + bytes(range(256)) * 16
        installed = self.board.path('/usr/share/vox/terrain.vxt')
        with self.target():
            for invalid in (data[:4], b'JUNK' + data[4:], data + b'!'):
                atlas.write_bytes(invalid)
                self.assertEqual(self.run_cli('--vox-atlas', atlas), 1)
                self.assertEqual(self.board.commands, [])
            atlas.write_bytes(data)
            self.assertEqual(self.run_cli('--vox-atlas', atlas), 0, self.log.getvalue())
            self.assertEqual(installed.read_bytes(), data)
            installed.write_bytes(b'previous file')
            self.board.corrupt_at = len(self.board.gets) + 2
            self.assertEqual(self.run_cli('--vox-atlas', atlas), 1)
        self.assertEqual(installed.read_bytes(), b'previous file')
        self.assertEqual(list(self.board.path('/home').iterdir()), [])
        self.assertTrue(all(name.startswith('/home/.vox-atlas-') for name, _ in self.board.puts))
        v2 = b'VXT2' + bytes(range(256)) * 256
        with self.target():
            atlas.write_bytes(v2[:-1])
            self.assertEqual(self.run_cli('--vox-atlas', atlas), 1)
            atlas.write_bytes(v2)
            self.assertEqual(self.run_cli('--vox-atlas', atlas), 0, self.log.getvalue())
        self.assertEqual(installed.read_bytes(), v2)

    def test_vox_models_rejects_invalid_before_connecting_and_uses_verified_staging(self):
        models = self.here / 'models.vxm'
        good = b'VXM1' + bytes([0xf0]) * 78
        target = self.board.path('/usr/share/vox/models.vxm')
        with self.target():
            for bad in (good[:-1], good + b'\0', b'VXM9' + good[4:], good[:4] + b'\x01' + good[5:]):
                models.write_bytes(bad)
                self.assertEqual(self.run_cli('--vox-models', models), 1)
                self.assertEqual(self.board.commands, [])
            models.write_bytes(good)
            self.assertEqual(self.run_cli('--vox-models', models), 0, self.log.getvalue())
            self.assertEqual(target.read_bytes(), good)
            self.board.corrupt_at = len(self.board.gets) + 2
            models.write_bytes(b'VXM1' + bytes([0xe1]) * 78)
            self.assertEqual(self.run_cli('--vox-models', models), 1)
            self.assertEqual(target.read_bytes(), good)
        self.assertEqual(list(self.board.path('/home').iterdir()), [])

    def test_vox_mobs_stages_verified_catalogue_and_rejects_bad_records(self):
        from mkvoxmob import compile_mobs

        path = self.here / 'mobs.vmb'
        good = compile_mobs()
        installed = self.board.path('/usr/share/vox/mobs.vmb')
        with self.target():
            for bad in (good[:-1], b'VMB2' + good[4:], good[:4] + b'\0\0' + good[6:],
                        good[:8] + b'\x1b' + good[9:], good[:8] + b'A'*16 + good[24:]):
                path.write_bytes(bad)
                self.assertEqual(self.run_cli('--vox-mobs', path), 1)
                self.assertEqual(self.board.commands, [])
            path.write_bytes(good)
            self.assertEqual(self.run_cli('--vox-mobs', path), 0, self.log.getvalue())
            self.assertEqual(installed.read_bytes(), good)
            self.board.corrupt_at = len(self.board.gets) + 2
            self.assertEqual(self.run_cli('--vox-mobs', path), 1)
            self.assertEqual(installed.read_bytes(), good)
        self.assertEqual(list(self.board.path('/home').iterdir()), [])

    def test_preflight_never_connects_for_invalid_local_inputs(self):
        with patch.object(nnupdate, 'Telnet') as telnet, patch.object(nnupdate, 'put') as put:
            self.assertEqual(self.run_cli(self.image, '--help-dir', self.help_dir), 1)
            self.assertIn('no help topics', self.log.getvalue())
            (self.help_dir / 'topic with spaces.txt').write_text('no')
            self.assertEqual(self.run_cli(self.image, '--help-dir', self.help_dir), 1)
            self.assertIn('invalid help topic filename', self.log.getvalue())
            self.image.write_bytes(b'not an APROM image')
            self.assertEqual(self.run_cli(self.image), 1)
            self.assertIn('implausible vector table', self.log.getvalue())
            self.image.write_bytes(IMAGE)
            (self.bins / 'date.nxe').write_bytes(nxe())
            (self.bins / 'nsh.nxe').write_bytes(nxe()[:-1])
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 1)
            self.assertIn('NXE length differs', self.log.getvalue())
            damaged = bytearray(nxe())
            damaged[-1] ^= 1
            (self.bins / 'nsh.nxe').write_bytes(damaged)
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 1)
            self.assertIn('NXE checksum mismatch', self.log.getvalue())
            telnet.assert_not_called()
            put.assert_not_called()

    def test_rescue_prompt_stops_all_writes_and_explains_recovery(self):
        (self.help_dir / 'test.txt').write_text('test')
        (self.bins / 'nsh.nxe').write_bytes(nxe())
        for args in ((self.image,), ('--bin', self.bins), ('--help-dir', self.help_dir)):
            with self.subTest(args=args):
                shell = Mock()
                shell.read_until_any.return_value = ('rescue$ ', 'Recovery commands:')
                with patch.object(nnupdate, 'Telnet', return_value=shell), patch.object(nnupdate, 'put') as put:
                    self.assertEqual(self.run_cli(*args), 1)
                    put.assert_not_called()
                shell.close.assert_called_once()
                shell.cmd.assert_not_called()
                shell.send.assert_not_called()
        self.assertIn('restore /bin/nsh via nncp.py or USB', self.log.getvalue())

    def test_vox_replaces_its_retired_names(self):
        for name in ('vox', 'voxmob', 'voxdetail'):
            self.board.path(f'/bin/{name}').write_bytes(nxe())
        (self.bins / 'wc.nxe').write_bytes(nxe())
        with self.target():
            self.assertEqual(self.run_cli('--bin', self.bins), 0, self.log.getvalue())
            self.assertTrue(self.board.path('/bin/voxmob').exists())    # no new vox came: keep it
            (self.bins / 'vox.nxe').write_bytes(nxe())
            self.assertEqual(self.run_cli('--bin', self.bins), 0, self.log.getvalue())
        self.assertTrue(self.board.path('/bin/vox').exists())
        self.assertFalse(self.board.path('/bin/voxmob').exists())
        self.assertFalse(self.board.path('/bin/voxdetail').exists())

    def test_reports_upload_failure(self):
        (self.help_dir / 'test.txt').write_text('test')
        self.board.put_error = 500
        with self.target():
            self.assertEqual(self.run_cli('--help-dir', self.help_dir), 1)
        self.assertIn('/usr/share/help/test.txt: HTTP 500', self.log.getvalue())
        self.assertNotIn('installed in', self.log.getvalue())

    def test_program_upload_mounts_names_and_installs_shell_last(self):
        names = 'date mkfile nc netstat ntpdate sum sysctl nsh'.split()
        for name in names:
            (self.bins / f'{name}.nxe').write_bytes(nxe())
        with self.target(), patch.object(nnupdate, 'update') as update:
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 0, self.log.getvalue())
            self.assertIn(('mkdir /bin', 25), self.board.timeouts)
            self.assertIn(('rm /bin/lcd', 25), self.board.timeouts)
            self.assertEqual(self.board.puts[:-1], [(f'/bin/{name}', nxe()) for name in names[:-1]])
            self.assertTrue(self.board.puts[-1][0].startswith('/home/.service-'))
            self.assertEqual(self.board.path('/bin/nsh').read_bytes(), nxe())
            update.assert_called_once()
            update.reset_mock()
            self.board.gets.clear()
            self.board.corrupt_at = 4
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 1)
            update.assert_not_called()
            self.assertIn('/bin/nsh: installed readback differs', self.log.getvalue())

    def test_standard_update_checks_telnet_before_reboot(self):
        self.board.path('/bin/nsh').write_bytes(nxe())
        self.image.write_bytes(IMAGE + b'/bin/telnetio\0')
        with self.target(), patch.object(nnupdate, 'update') as update:
            self.assertEqual(self.run_cli(self.image), 1, self.log.getvalue())
            self.assertIn('valid telnetio.nxe', self.log.getvalue())
            update.assert_not_called()
            self.board.path('/bin/telnetio').write_bytes(nxe())
            self.assertEqual(self.run_cli(self.image), 1)
            update.assert_not_called()
            (self.bins / 'telnetio.nxe').write_bytes(nxe(native="telnetio"))
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 0, self.log.getvalue())
            self.assertEqual(self.board.path('/bin/telnetio').read_bytes(), nxe(native="telnetio"))
            self.assertIn('/bin/telnetio', self.board.gets)
            update.assert_called_once()

    def test_upgrade_requires_both_native_services_before_update(self):
        self.board.path('/bin/nsh').write_bytes(nxe())
        self.image.write_bytes(IMAGE + b'/bin/telnetio\0/bin/httpio\0')
        with self.target(), patch.object(nnupdate, 'update') as update:
            self.board.path('/bin/telnetio').write_bytes(nxe(native='telnetio'))
            self.board.path('/bin/httpio').write_bytes(nxe(native='telnetio'))
            self.assertEqual(self.run_cli(self.image), 1)
            self.assertIn('valid httpio.nxe', self.log.getvalue())
            update.assert_not_called()
            (self.bins / 'httpio.nxe').write_bytes(nxe(native='httpio'))
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 0, self.log.getvalue())
            self.assertIn('/bin/httpio', self.board.gets)
            update.assert_called_once()

    def test_daemon_upgrade_requires_matching_images_before_update(self):
        self.image.write_bytes(IMAGE + b'/bin/telnetio\0/bin/httpd\0')
        with self.target(), patch.object(nnupdate, 'update') as update:
            self.board.path('/bin/telnetio').write_bytes(nxe(native='telnetio'))
            self.board.path('/bin/httpd').write_bytes(nxe(native='telnetio'))
            self.assertEqual(self.run_cli(self.image), 1)
            self.assertIn('valid httpd.nxe', self.log.getvalue())
            update.assert_not_called()
            self.board.path('/bin/httpd').write_bytes(nxe(native='httpd'))
            for prior in (None, nxe()[:-1], nxe(native='httpd')):
                if prior is not None:
                    self.board.path('/bin/nsh').write_bytes(prior)
                self.assertEqual(self.run_cli(self.image), 1)
                self.assertIn('valid nsh.nxe', self.log.getvalue())
                update.assert_not_called()
            (self.bins / 'nsh.nxe').write_bytes(nxe())
            (self.bins / 'httpd.nxe').write_bytes(nxe(native='httpd'))
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 0, self.log.getvalue())
            self.assertIn('/bin/httpd', self.board.gets)
            update.assert_called_once()

    def test_native_menu_is_validated_and_published_before_update(self):
        self.image.write_bytes(IMAGE + b'/bin/menuui\0/bin/nsh\0')
        self.board.path('/bin/nsh').write_bytes(nxe())
        self.board.path('/bin/menuui').write_bytes(nxe())
        with self.target(), patch.object(nnupdate, 'update') as update:
            self.assertEqual(self.run_cli(self.image), 1, self.log.getvalue())
            self.assertIn('valid menuui.nxe', self.log.getvalue())
            update.assert_not_called()
            candidate = nxe(native='menuui')
            (self.bins / 'menuui.nxe').write_bytes(candidate)
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 0, self.log.getvalue())
            self.assertEqual(self.board.path('/bin/menuui').read_bytes(), candidate)
            self.assertFalse(any(path == '/bin/menuui' for path, _ in self.board.puts))
            update.assert_called_once()

    def test_combined_order_and_no_implicit_help_install(self):
        (self.bins / 'date.nxe').write_bytes(nxe())
        (self.help_dir / 'test.txt').write_bytes(b'test')
        steps = Mock()
        with self.target(), patch.multiple(nnupdate, update=steps.update,
                            install_programs=steps.bin, install_help=steps.help):
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins, '--help-dir', self.help_dir), 0)
            self.assertEqual([c[0] for c in steps.mock_calls], ['update', 'bin', 'help'])
            steps.reset_mock()
            self.assertEqual(self.run_cli('--bin', self.bins), 0)
            self.assertEqual([c[0] for c in steps.mock_calls], ['bin'])

    def test_http_prior_state_is_restored_on_success_and_failure(self):
        (self.help_dir / 'test.txt').write_text('test')
        with self.target():
            self.assertEqual(self.run_cli('--help-dir', self.help_dir), 0, self.log.getvalue())
            self.assertFalse(self.board.http)
            self.assertIn('service httpd start', self.board.commands)
            self.assertIn('service httpd stop', self.board.commands)
            self.board.commands.clear()
            self.board.put_error = 507
            self.assertEqual(self.run_cli('--help-dir', self.help_dir), 1)
            self.assertFalse(self.board.http)
            self.assertIn('service httpd stop', self.board.commands)
            self.board.commands.clear()
            self.board.put_error = 0
            self.board.http = True
            self.assertEqual(self.run_cli('--help-dir', self.help_dir), 0)
            self.assertTrue(self.board.http)
            self.assertNotIn('service httpd stop', self.board.commands)

    def test_target_lock_blocks_overlapping_hosts_and_is_released_on_error(self):
        lock = self.board.path(nnupdate.UPDATE_LOCK)
        self.board.path('/home/test').write_bytes(b'untouched')
        lock.mkdir()
        with self.target():
            self.assertEqual(self.run_cli(self.image), 1)
            self.assertTrue(lock.is_dir())
            self.assertIn('confirm no updater is running', self.log.getvalue())
            self.assertFalse(self.board.http)
            self.assertFalse(self.board.puts)
            lock.rmdir()
            (self.help_dir / 'demo.txt').write_bytes(b'test')
            self.board.put_error = 507
            self.assertEqual(self.run_cli('--help-dir', self.help_dir), 1)
            self.assertFalse(lock.exists())

    def test_preflight_legacy_shell_only_and_concurrent_xip_fit(self):
        with self.target(), patch.object(nnupdate, 'update') as update:
            self.image.write_bytes(IMAGE + b'/bin/nsh\0')
            self.assertEqual(self.run_cli(self.image), 1)
            self.board.path('/bin/nsh').write_bytes(nxe())
            self.assertEqual(self.run_cli(self.image), 0, self.log.getvalue())
            self.board.path('/bin/telnetio').write_bytes(nxe(native='telnetio'))
            self.image.write_bytes((IMAGE + b'/bin/telnetio\0').ljust(128 * 1024 - 512, b'\0'))
            self.assertEqual(self.run_cli(self.image), 1)
            self.assertIn('need 1024 B of XIP', self.log.getvalue())
            update.assert_called_once()

    def test_service_stage_opens_control_before_put_and_undoes_uncertain_publish(self):
        service = '/bin/telnetio'
        old, new = nxe(native='telnetio'), nxe(b'abcd', native='telnetio')
        dest = self.board.path(service)
        dest.write_bytes(old)
        self.board.http = True
        with self.target(), patch.object(nnupdate, 'open_shell', side_effect=TimeoutError('no shell')):
            with self.assertRaisesRegex(TimeoutError, 'no shell'):
                nnupdate.install_native(nnupdate.Direct(), 'board.test', service, new)
            self.assertEqual(self.board.puts, [])
        orig = self.board.cmd
        def lost_reply(command, timeout=5):
            result = orig(command, timeout)
            if command.startswith('mv /.nnnew-') and command.endswith(service) and dest.read_bytes() == new:
                raise ConnectionError('rename reply lost')
            return result
        with self.target(), patch.object(self.board, 'cmd', side_effect=lost_reply):
            with self.assertRaisesRegex(ConnectionError, 'reply lost'):
                nnupdate.install_native(nnupdate.Direct(), 'board.test', service, new)
        self.assertEqual(dest.read_bytes(), old)
        self.assertFalse(list(self.board.path('/home').iterdir()))
        self.assertFalse(list(self.board.root.glob('.nn*')))

    def test_oversized_shell_stack_or_native_slot_is_rejected_before_publishing(self):
        with patch.dict(nnupdate.NATIVE_IMAGES, httpd2=0x3244484e), self.target(), patch.object(nnupdate, 'update') as update:
            self.image.write_bytes(IMAGE + b'/bin/telnetio\0/bin/httpd2\0')
            (self.bins / 'nsh.nxe').write_bytes(nxe(stack=2048))
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 1)
            self.assertFalse(self.board.commands)
            self.assertIn('1536 bytes of stack', self.log.getvalue())
            (self.bins / 'nsh.nxe').write_bytes(nxe(stack=1536))
            (self.bins / 'telnetio.nxe').write_bytes(nxe(native='telnetio'))
            (self.bins / 'httpd2.nxe').write_bytes(nxe(bytes(4096), native='httpd2'))
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 1)
            self.assertIn('exceeds its 4096-byte service slot', self.log.getvalue())
            self.assertFalse(self.board.puts)
            update.assert_not_called()
            (self.bins / 'httpd2.nxe').write_bytes(nxe(bytes(4096 - 32), native='httpd2'))
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 0, self.log.getvalue())
            update.assert_called_once()

    def test_failed_rollback_keeps_verified_backup_for_recovery(self):
        path, old, new = '/bin/httpd', nxe(native='httpd'), nxe(b'1234', native='httpd')
        self.board.path(path).write_bytes(old)
        self.board.http = True
        self.board.corrupt_at = 4
        orig = self.board.cmd
        def fail_rollback(command, timeout=5):
            if command.startswith('cp /.nnold-') and ' /.nnnew-' in command:
                raise ConnectionError('restore unavailable')
            return orig(command, timeout)
        with self.target(), patch.object(self.board, 'cmd', side_effect=fail_rollback):
            with self.assertRaisesRegex(RuntimeError, 'backup retained at /.nnold-'):
                nnupdate.install_native(nnupdate.Direct(), 'board.test', path, new)
        backups = list(self.board.root.glob('.nnold-*'))
        self.assertEqual([b.read_bytes() for b in backups], [old])
        self.assertFalse(list(self.board.path('/home').iterdir()))

    def test_failed_native_readback_rolls_back_replace_and_fresh_install(self):
        service = '/bin/telnetio'
        old, new = nxe(native='telnetio'), nxe(b'abcd', native='telnetio')
        dest = self.board.path(service)
        self.board.http = True
        for existing in (False, True):
            if existing:
                dest.write_bytes(old)
            self.board.gets.clear()
            self.board.corrupt_at = 4 if existing else 2
            with self.target(), self.assertRaisesRegex(RuntimeError, 'installed readback differs'):
                nnupdate.install_native(nnupdate.Direct(), 'board.test', service, new)
            self.assertEqual(dest.read_bytes() if dest.exists() else None, old if existing else None)
            self.assertFalse(list(self.board.root.glob('.nn*')))
            self.assertFalse(list(self.board.path('/home').iterdir()))

    def test_ready_probe_checks_worker_before_any_put_and_restores_state(self):
        (self.help_dir / 'test.txt').write_text('test')
        with self.target(), patch.object(nnupdate, 'wait_http', side_effect=RuntimeError('not ready')):
            self.assertEqual(self.run_cli('--help-dir', self.help_dir), 1)
        self.assertFalse(self.board.http)
        self.assertFalse(self.board.puts)
        self.assertFalse(self.board.path(nnupdate.UPDATE_LOCK).exists())
        c = Mock()
        with patch.object(nnupdate, 'connect_http', return_value=c):
            c.getresponse.return_value.status = 403
            nnupdate.wait_http('board.test')
            c.request.assert_called_once_with('GET', '/')
            c.getresponse.return_value.status = 503
            with self.assertRaisesRegex(RuntimeError, 'readiness probe'):
                nnupdate.wait_http('board.test')

    def test_connect_retries_refusal_before_sending_request(self):
        refused = Mock()
        refused.connect.side_effect = ConnectionRefusedError
        ready = Mock()
        ready.getresponse.return_value.status = 201
        with patch.object(nnupdate.http.client, 'HTTPConnection', side_effect=[refused, ready]), \
                patch.object(nnupdate.time, 'sleep'):
            self.assertEqual(nnupdate.put('board.test', '/home/sample', b'x'), 201)
        refused.close.assert_called_once()
        refused.request.assert_not_called()
        ready.request.assert_called_once()
        ready.close.assert_called_once()

    def test_update_requires_exact_padded_identity_and_closes_failed_session(self):
        size, crc = len(IMAGE) + 3, zlib.crc32(IMAGE + b'\xff' * 3)
        remote = '/home/.fw-123456789abc.bin'
        for correct in (True, False):
            with self.subTest(correct=correct):
                probe = Mock()
                probe.read_until_any.return_value = ('nnnix$ ', '')
                probe.cmd.return_value = 'telnetd on\r\nhttpd on\r\n'
                self.board.http = True
                stage = Mock()
                stage.read_until_any.return_value = ('nnnix$ ', '')
                stage.cmd.return_value = 'nnnix old'
                retry = Mock()
                retry.read_until_any.side_effect = TimeoutError
                after = Mock()
                after.read_until_any.return_value = ('nnnix$ ', '')
                after.cmd.side_effect = ['nnnix new',
                                         f'update area: installed, {size} bytes, crc {crc ^ (not correct):08x}\r\n',
                                         '', '0']
                with self.target(), patch.object(nnupdate, 'Telnet', side_effect=[self.board, probe, stage, retry, after, self.board]), \
                        patch.object(nnupdate.time, 'sleep'), patch.object(nnupdate.secrets, 'token_hex',
                                                                         return_value='123456789abc'):
                    self.assertEqual(self.run_cli(self.image), int(not correct), self.log.getvalue())
                probe.close.assert_called_once()
                stage.send.assert_called_once_with(f'fwupdate {remote}\r\n')
                stage.close.assert_called_once()
                retry.close.assert_called_once()
                after.close.assert_called_once()
                if correct:
                    self.assertIn(call(f'rm {remote}', timeout=25), after.cmd.call_args_list)
                else:
                    self.assertNotIn(call(f'rm {remote}', timeout=25), after.cmd.call_args_list)
                    self.assertIn('source left at', self.log.getvalue())


if __name__ == '__main__':
    unittest.main()
