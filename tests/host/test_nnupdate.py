#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise nnupdate's CLI and network requests without contacting a board."""
from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, call, patch

ROOT = Path(__file__).resolve().parents[2]
SIM = ROOT / 'build/host/sim_nsh'
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / 'tools'))
import nnupdate  # noqa: E402


class InstallHelp(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.here = Path(tmp.name)
        self.help_dir = self.here / 'help'
        self.help_dir.mkdir()
        self.log = io.StringIO()

    def run_cli(self, *args):
        with patch.object(sys, 'argv', ['nnupdate.py', '--host', 'board.test', *map(str, args)]):
            with redirect_stdout(self.log), redirect_stderr(self.log):
                return nnupdate.main()

    def test_help_only_with_existing_directories(self):
        (self.help_dir / 'z.txt').write_bytes(b'z\n')
        (self.help_dir / 'a.txt').write_bytes(b'$(not-a-command)\n')
        (self.help_dir / 'ignored.md').write_text('not a topic')
        (self.help_dir / 'unread-directory.txt').mkdir()
        with patch.object(nnupdate, 'Telnet') as telnet, patch.object(nnupdate.http.client, 'HTTPConnection') as http:
            t = telnet.return_value
            t.cmd.return_value = 'mkdir: File exists'
            c = http.return_value
            c.getresponse.side_effect = [Mock(status=201), Mock(status=204)]
            self.assertEqual(self.run_cli('--help-dir', self.help_dir), 0)
            self.assertEqual(t.cmd.call_args_list, [
                call('mkdir /usr'), call('mkdir /usr/share'), call('mkdir /usr/share/help'),
            ])
            t.send.assert_called_once_with('exit\r\n')
            t.close.assert_called_once()
            self.assertEqual(http.call_args_list, [call('board.test', 8080, timeout=30)] * 2)
            self.assertEqual(c.request.call_args_list, [
                call('PUT', '/usr/share/help/a.txt', body=b'$(not-a-command)\n',
                     headers={'Content-Length': '17'}),
                call('PUT', '/usr/share/help/z.txt', body=b'z\n',
                     headers={'Content-Length': '2'}),
            ])
        self.assertIn('installed in /usr/share/help: a.txt z.txt', self.log.getvalue())

    @unittest.skipUnless(SIM.is_file(), 'build the nsh simulator for the help round trip')
    def test_repo_topics_install_and_run_in_simulated_shell(self):
        root = self.here / 'target'
        root.mkdir()

        def mkdir(command):
            name = command.removeprefix('mkdir ')
            (root / name.lstrip('/')).mkdir(exist_ok=True)

        def put(host, name, data):
            (root / name.lstrip('/')).write_bytes(data)
            return 201

        topics = ROOT / 'help'
        with patch.object(nnupdate, 'Telnet') as telnet, patch.object(nnupdate, 'put', side_effect=put):
            telnet.return_value.cmd.side_effect = mkdir
            self.assertEqual(self.run_cli('--help-dir', topics), 0)
        dest = root / 'cp-help'
        p = subprocess.run([SIM, '--fs-root', root],
                           input=f'help cp > {dest}\necho status=$?\nexit\n',
                           text=True, capture_output=True, timeout=5, check=True)
        self.assertIn('status=0', p.stdout)
        self.assertEqual(dest.read_bytes(), (topics / 'cp.txt').read_bytes())

    def test_empty_or_invalid_topics_fail_before_network(self):
        img = self.here / 'image.bin'
        img.write_bytes(b'firmware')
        with patch.object(nnupdate, 'update') as update, patch.object(nnupdate, 'Telnet') as telnet:
            self.assertEqual(self.run_cli(img, '--help-dir', self.help_dir), 1)
            self.assertIn('no help topics', self.log.getvalue())
            (self.help_dir / 'topic with spaces.txt').write_text('no')
            self.assertEqual(self.run_cli(img, '--help-dir', self.help_dir), 1)
            self.assertIn('invalid help topic filename', self.log.getvalue())
            update.assert_not_called()
            telnet.assert_not_called()

    def test_reports_upload_failure(self):
        (self.help_dir / 'test.txt').write_text('test')
        with patch.object(nnupdate, 'Telnet'), patch.object(nnupdate, 'put', return_value=500):
            self.assertEqual(self.run_cli('--help-dir', self.help_dir), 1)
        self.assertIn('/usr/share/help/test.txt: HTTP 500', self.log.getvalue())
        self.assertNotIn('installed in', self.log.getvalue())

    def test_program_uploads_use_the_command_name_without_nxe_suffix(self):
        bins = self.here / 'bin'
        bins.mkdir()
        names = ('date', 'mkfile', 'nc', 'netstat', 'ntpdate', 'sum', 'sysctl')
        for name in names:
            (bins / f'{name}.nxe').write_bytes(name.encode('ascii'))
        with patch.object(nnupdate, 'Telnet') as telnet, patch.object(nnupdate, 'put', return_value=201) as put:
            self.assertEqual(self.run_cli('--bin', bins), 0)
            self.assertIn(call('mkdir /bin'), telnet.return_value.cmd.call_args_list)
            self.assertEqual(put.call_args_list, [
                call('board.test', f'/bin/{name}', name.encode('ascii')) for name in names
            ])

    def test_preinstall_shell_before_update_and_abort_if_upload_fails(self):
        img = self.here / 'image.bin'
        img.write_bytes(b'firmware')
        bins = self.here / 'bin'
        bins.mkdir()
        (bins / 'nsh.nxe').write_bytes(b'shell')
        (bins / 'vox.nxe').write_bytes(b'app')
        steps = Mock()
        steps.put.side_effect = [201, 204, 201, 507, 201, 204]
        steps.get.side_effect = [b'shell', b'corrupt']
        with (patch.object(nnupdate, 'Telnet'), patch.object(nnupdate, 'put', new=steps.put),
              patch.object(nnupdate, 'get', new=steps.get), patch.object(nnupdate, 'update', new=steps.update)):
            self.assertEqual(self.run_cli(img, '--bin', bins), 0)
            self.assertEqual([c[0] for c in steps.mock_calls], ['put', 'put', 'get', 'update'])
            self.assertEqual(steps.put.call_args_list, [
                call('board.test', '/bin/vox', b'app'), call('board.test', '/bin/nsh', b'shell'),
            ])
            steps.reset_mock()
            self.assertEqual(self.run_cli(img, '--bin', bins), 1)
            steps.update.assert_not_called()
            self.assertEqual(self.run_cli(img, '--bin', bins), 1)
            steps.update.assert_not_called()
        self.assertIn('/bin/nsh: HTTP 507', self.log.getvalue())
        self.assertIn('/bin/nsh: readback differs', self.log.getvalue())

    def test_combined_order_and_no_implicit_help_install(self):
        img = self.here / 'image.bin'
        img.write_bytes(b'firmware')
        bins = self.here / 'bin'
        (self.help_dir / 'test.txt').write_bytes(b'test')
        steps = Mock()
        with patch.multiple(nnupdate, update=steps.update, install_programs=steps.bin, install_help=steps.help):
            self.assertEqual(self.run_cli(img, '--bin', bins, '--help-dir', self.help_dir), 0)
            self.assertEqual([c[0] for c in steps.mock_calls], ['update', 'bin', 'help'])
            steps.reset_mock()
            self.assertEqual(self.run_cli('--bin', bins), 0)
            self.assertEqual([c[0] for c in steps.mock_calls], ['bin'])


if __name__ == '__main__':
    unittest.main()
