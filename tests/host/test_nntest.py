#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Test the board suite's prerequisites without serial, flash or sockets."""
from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import Mock, call, patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
import nntest  # noqa: E402


class TelnetPrompt(unittest.TestCase):
    def test_reads_first_prompt_across_recv_boundaries(self):
        t = object.__new__(nntest.Telnet)
        t.state, t.text = 0, ''
        t.sock = Mock()
        t.sock.recv.side_effect = [b'Recovery commands\r\nres', b'cue$ nnnix$ ']
        self.assertEqual(t.read_until_any((t.PROMPT, t.RESCUE)), (t.RESCUE, 'Recovery commands\r\n'))
        self.assertEqual(t.read_until(t.PROMPT), '')
        self.assertEqual(t.sock.recv.call_count, 2)


class SuiteSetup(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.repo = Path(tmp.name)
        for dirname, names in [('build/bin', nntest.TEST_PROGRAMS),
                               ('sdk/build', nntest.TEST_SDK_PROGRAMS)]:
            folder = self.repo / dirname
            folder.mkdir(parents=True)
            for name in names:
                (folder / f'{name}.nxe').write_bytes(b'nxe')
        self.addCleanup(patch.stopall)
        patch.object(nntest, 'REPO', self.repo).start()
        patch.object(nntest.os, 'geteuid', return_value=0).start()
        patch.object(Path, 'exists', return_value=False).start()  # no active nnshare
        patch.object(sys, 'argv', ['nntest.py', '--no-fault', '--usb-bytes', '0']).start()
        self.log = io.StringIO()
        for log in (redirect_stdout(self.log), redirect_stderr(self.log)):
            log.__enter__()
            self.addCleanup(log.__exit__, None, None, None)

    def test_missing_moved_program_stops_before_flash(self):
        (self.repo / 'build/bin/sysctl.nxe').unlink()
        sys.argv.extend(['--flash', 'would-flash.bin'])
        with patch.object(nntest, 'Serial') as serial, patch.object(nntest.flasher, 'flash') as flash:
            with self.assertRaises(SystemExit) as exc:
                nntest.main()
            self.assertEqual(exc.exception.code, 2)
            serial.assert_not_called()
            flash.assert_not_called()
        self.assertIn('build/bin/sysctl.nxe', self.log.getvalue())

    def test_install_accepts_created_and_replaced(self):
        files = nntest.program_files()
        (self.repo / 'build/bin/lcd.nxe').write_bytes(b'obsolete')
        self.assertEqual(nntest.program_files(), files)
        ns = Mock()
        ns.call.side_effect = [(201, b''), (204, b'')] * (len(files) // 2 + 1)
        report = nntest.Report()
        with patch.object(nntest, 'Telnet') as telnet:
            nntest.install_programs(ns, report, files)
            telnet.return_value.close.assert_called_once()
        self.assertTrue(report.ok)
        for name in ('date', 'mkfile', 'nc', 'netstat', 'ntpdate', 'sum', 'sysctl'):
            self.assertIn(call(nntest.http_request, 'PUT', f'/bin/{name}', b'nxe'), ns.call.call_args_list)

    def test_main_stops_on_failed_upload(self):
        def respond(fn, method, *args):
            if fn == nntest.http_request:
                if args[0] == '/bin/sysctl':
                    return 507, b''
                return 204, b''
            if method == b'R':
                return bytes(12), 1
            return b'nnnix uptime', 1

        with (patch.object(nntest, 'Serial') as serial, patch.object(nntest, 'Namespace') as namespace,
              patch.object(nntest, 'Telnet'), patch.object(nntest, 'run') as run,
              patch.object(nntest, 'console_tests') as console):
            namespace.return_value.__enter__.return_value.call.side_effect = respond
            run.return_value.returncode = 0
            run.return_value.stdout = 'ping'
            self.assertEqual(nntest.main(), 1)
            console.assert_not_called()
            serial.return_value.close.assert_called_once()
        self.assertIn('PUT /bin/sysctl: HTTP 507', self.log.getvalue())


if __name__ == '__main__':
    unittest.main()
