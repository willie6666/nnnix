#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check how flash.py selects privileges without touching USB or sockets."""
import os
from pathlib import Path
from subprocess import CompletedProcess
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
import flash


class OpenOCDTest(unittest.TestCase):
    def command(self, env):
        with patch('flash.sys.platform', 'linux'), patch('flash.os.geteuid', return_value=1000), \
             patch.dict(os.environ, env, clear=True), patch('flash.openocd_command', return_value=['openocd']), \
             patch('flash.socket.create_connection', side_effect=OSError), \
             patch('flash.subprocess.run', return_value=CompletedProcess([], 1, stdout='failed')) as run:
            flash.run_openocd([])
            run.assert_called_once()
            return run.call_args.args[0]

    def test_default_keeps_sudo(self):
        self.assertEqual(self.command({})[:3], ['sudo', '-n', 'openocd'])

    def test_usb_acl_mode_never_retries_as_root(self):
        self.assertEqual(self.command({'NNNIX_OPENOCD_NO_SUDO': '1'})[0], 'openocd')


if __name__ == '__main__':
    unittest.main()
