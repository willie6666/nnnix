#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""bin/textutil.c (wc head tail grep hexdump) on host files, and its stack frames.

A program gets a 1 KiB stack, and the kernel's system calls run on it too: on
the board a grep that printed nothing already peaked at 744 bytes, and an error
message to a telnet terminal (vprintf, the tty, the W5500 driver) took
"grep -v telnetd /proc/klog" to 904, into the red zone: the board reset. grep's
frame was 336 bytes then (its 192-byte line and the reader inlined into
cmd_grep). The tools' own frames must stay small.
"""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SIM = ROOT / 'build/host/sim_textutil'

# Each tool's functions; one missing from the .su file was inlined into its
# caller and is counted there. The sum is a bound on any chain of them.
PATHS = {
    'wc': ['cmd_wc', 'get', 'error'],
    'head': ['cmd_head', 'ends', 'count_arg', 'head_fd', 'get', 'error'],
    'tail': ['cmd_head', 'ends', 'count_arg', 'tail_fd', 'tail_stream', 'error'],
    'grep': ['cmd_grep', 'grep_fd', 'grep_print', 'contains', 'get', 'error'],
    'hexdump': ['cmd_hexdump', 'get', 'error'],
}
FRAME_LIMIT = 160


class Grep(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='textutil-')
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def file(self, name, data):
        path = self.dir / name
        path.write_bytes(data.encode() if isinstance(data, str) else data)
        return str(path)

    def run_tool(self, *args, stdin='', stderr=None):
        p = subprocess.run([SIM, *args], input=stdin.encode(), capture_output=True, timeout=5)
        if stderr is None: self.assertFalse(p.stderr, p.stderr)
        else: self.assertIn(stderr, p.stderr.decode())
        self.assertNotIn(p.returncode, (124, 125), p.stdout)
        return p.returncode, p.stdout.decode()

    def test_plain_and_numbered(self):
        log = self.file('log', 'one\ntelnetd: up\nthree telnetd\nfour')
        self.assertEqual(self.run_tool('grep', 'telnetd', log), (0, 'telnetd: up\nthree telnetd\n'))
        self.assertEqual(self.run_tool('grep', '-n', 'our', log), (0, '4:four\n'))
        self.assertEqual(self.run_tool('grep', 'nothing', log), (1, ''))

    def test_invert(self):
        log = self.file('log', 'one\ntelnetd: up\nthree telnetd\nfour')
        self.assertEqual(self.run_tool('grep', '-v', 'telnetd', log), (0, 'one\nfour\n'))
        self.assertEqual(self.run_tool('grep', '-nv', 'telnetd', log), (0, '1:one\n4:four\n'))
        self.assertEqual(self.run_tool('grep', '-v', '-n', 'o', log), (0, '2:telnetd: up\n3:three telnetd\n'))
        self.assertEqual(self.run_tool('grep', '-v', '', log), (1, ''))
        self.assertEqual(self.run_tool('grep', '-v', 'x', stdin='a\n\nb'), (0, 'a\n\nb\n'))

    def test_the_command_that_reset_the_board(self):
        # "grep -v telnetd /proc/klog" from / : a missing file, then the log.
        log = self.file('klog', '[1] telnetd: session 1\n[2] dhcp: bound\n')
        diagnostic = 'grep: ' + str(self.dir / 'telnetd') + ': no such file or directory\n'
        rc, out = self.run_tool('grep', '-v', 'telnetd', str(self.dir / 'telnetd'), log, stderr=diagnostic)
        self.assertEqual(rc, 2)
        self.assertNotIn(diagnostic, out)
        self.assertIn(log + ':[2] dhcp: bound\n', out)
        self.assertNotIn('session', out)

    def test_options_end_and_unknown(self):
        log = self.file('log', '-v here\nplain\n')
        self.assertEqual(self.run_tool('grep', '--', '-v', log), (0, '-v here\n'))
        self.assertEqual(self.run_tool('grep', '-', log), (0, '-v here\n'))
        for args in (['-x', 'a', log], ['-nq', 'a', log], ['-v'], [], ['--']):
            with self.subTest(args=args):
                rc, out = self.run_tool('grep', *args)
                self.assertEqual(rc, 2)
                self.assertIn('usage: grep [-nv] [--] TEXT [FILE...]', out)

    def test_line_limit(self):
        fits = 'x' * 191 + '\n'
        log = self.file('log', fits + 'y' * 192 + '\nlast\n')
        rc, out = self.run_tool('grep', 'x', log, stderr=': too long')
        self.assertEqual(rc, 2)
        self.assertTrue(out.startswith(fits), out[:40])
        self.assertNotIn(': too long', out)


class OtherTools(unittest.TestCase):
    def test_still_work(self):
        with tempfile.TemporaryDirectory(prefix='textutil-') as d:
            text = ''.join(f'line {i}\n' for i in range(1, 31))
            path = Path(d) / 'f'
            path.write_text(text)
            run = lambda *a, stdin='': subprocess.run([SIM, *a], input=stdin.encode(), capture_output=True, timeout=5)
            self.assertEqual(run('wc', str(path)).stdout.decode(), f'30 60 {len(text)} {path}\n')
            self.assertEqual(run('head', '-n', '2', str(path)).stdout.decode(), 'line 1\nline 2\n')
            self.assertEqual(run('tail', '-n', '2', str(path)).stdout.decode(), 'line 29\nline 30\n')
            self.assertEqual(run('tail', '-n', '1', stdin=text).stdout.decode(), 'line 30\n')
            self.assertEqual(run('/bin/head', '-n', '1', stdin=text).stdout.decode(), 'line 1\n')
            self.assertEqual(run('/bin/tail', '-n', '1', stdin=text).stdout.decode(), 'line 30\n')
            self.assertEqual(run('/bin/tail', '-n', '0', str(path)).stdout, b'')
            dump = run('hexdump', str(path)).stdout.decode()
            self.assertTrue(dump.startswith('00000000  6c 69 6e 65 20 31 0a'), dump[:60])
            self.assertEqual(run('wc', str(Path(d) / 'missing')).returncode, 1)

    def test_tail_unseekable_input_with_small_or_no_heap(self):
        text = b'alpha\nbeta'
        for limit, capacity in [(2048, 2048), (512, 512), (0, 64)]:
            with self.subTest(limit=limit):
                env = dict(os.environ, NN_TEST_ALLOC_LIMIT=str(limit))
                def tail(data, lines):
                    p = subprocess.run([SIM, 'tail', '-n', str(lines)], input=data,
                                       capture_output=True, timeout=5, env=env)
                    self.assertEqual((p.returncode, p.stderr), (0, b''), p.stdout)
                    return p.stdout
                self.assertEqual(tail(text, 1), b'beta')
                self.assertEqual(tail(text, 0), b'')
                self.assertEqual(tail(b'', 10), b'')
                self.assertEqual(tail(b'x' * 2200 + b'\nshort\nlast\n', 2), b'short\nlast\n')
                p = subprocess.run([SIM, 'tail', '-n', '1'], input=b'y' * (capacity + 10) + b'\n',
                                   capture_output=True, timeout=5, env=env)
                self.assertEqual(p.returncode, 1)
                self.assertEqual(p.stdout, b'y' * (capacity - 1) + b'\n')
                self.assertIn(b'output incomplete', p.stderr)

    def test_tail_interrupt_propagates_for_pipes_and_files(self):
        with tempfile.TemporaryDirectory(prefix='tail-intr-') as d:
            path = Path(d) / 'input'
            path.write_text('alpha\nbeta\n')
            for args in ([], [str(path)]):
                p = subprocess.run([SIM, 'tail', *args], input=b'alpha\nbeta\n',
                                   capture_output=True, timeout=5, env=dict(os.environ, NN_TEST_INTERRUPT='1'))
                self.assertEqual((p.returncode, p.stdout, p.stderr), (130, b'', b''))


class Frames(unittest.TestCase):
    def test_small_frames(self):
        with tempfile.TemporaryDirectory() as d:
            r = subprocess.run(['clang', '--target=arm-none-eabi', '-mcpu=cortex-m0', '-mthumb', '-Os', '-ffreestanding',
                                '-fno-builtin', '-ffunction-sections', '-fdata-sections', '-fropi', '-frwpi', '-std=c11',
                                '-Isdk/include', '-Ilib', '-fstack-usage', '-c', 'bin/textutil.c', '-o', f'{d}/textutil.o'],
                               cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-300:])
            frames = {}
            for line in (Path(d) / 'textutil.su').read_text().splitlines():
                where, size, kind = line.split('\t')
                self.assertEqual(kind, 'static', line)
                frames[where.rsplit(':', 1)[-1]] = int(size)
        for tool, functions in PATHS.items():
            with self.subTest(tool=tool):
                self.assertIn(functions[0], frames)
                total = sum(frames.get(f, 0) for f in functions)
                self.assertLessEqual(total, FRAME_LIMIT, f'{tool}: {total} bytes of frames {frames}')
        self.assertFalse(set(frames) - {f for fs in PATHS.values() for f in fs},
                         f'a function not in PATHS: {frames}')


if __name__ == '__main__':
    unittest.main(verbosity=1)
