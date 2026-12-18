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


def nxe(payload=b'\0\0\0\0', *, native=None):
    head = struct.pack('<IHHIIIIHHII', nnupdate.NATIVE_IMAGES.get(native, 0x3145584e), 3, 2, len(payload), 0, 0, 1, 0, 0, 0,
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
                name in ('/bin/httpd', '/bin/httpio', '/bin/telnetio')):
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
                              put=self.board.put, get=self.board.get)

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
        self.assertEqual(self.board.closed, 3)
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
            self.assertEqual(self.board.puts, [(f'/bin/{name}', nxe()) for name in names])
            update.assert_called_once()
            update.reset_mock()
            self.board.gets.clear()
            self.board.corrupt_at = 1
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 1)
            update.assert_not_called()
            self.assertIn('/bin/nsh: readback differs', self.log.getvalue())

    def test_standard_update_checks_telnet_before_reboot(self):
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
            (self.bins / 'httpd.nxe').write_bytes(nxe(native='httpd'))
            self.assertEqual(self.run_cli(self.image, '--bin', self.bins), 0, self.log.getvalue())
            self.assertIn('/bin/httpd', self.board.gets)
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
                with self.target(), patch.object(nnupdate, 'Telnet', side_effect=[probe, stage, retry, after]), \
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
