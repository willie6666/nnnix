#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Incremental Makefile tests in a fresh temporary tree, with stand-in tools."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
MAKE = shutil.which('gmake') or shutil.which('make')
TOOL = '''#!/usr/bin/env python3
import os, sys
from pathlib import Path
tool = Path(sys.argv[0])
args = sys.argv[1:]
if args == ["--version"]:
    print(tool.with_suffix(".version").read_text())
    raise SystemExit
out = args[args.index("-o") + 1] if "-o" in args else args[1] if args[0] == "rcs" else args[-1]
Path(out).write_text(str(tool) + ": " + " ".join(args))
with open(os.environ["BUILD_TEST_LOG"], "a") as log:
    print(out, file=log)
'''


class BuildConfig(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='nnnix-make-')
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name)
        self.log = self.path / 'build.log'
        for name in ('Makefile', 'sdk/Makefile', 'tools/toolchain.mk', 'sdk/nxe.ld', 'boot/link.ld',
                     'boot/boot.c', 'boot/update.c', 'boot/update.h', 'lib/fwupdate.h',
                     'bin/main.c', 'bin/textutil.c', 'sdk/crt0.c', 'sdk/include/nnnix.h',
                     'sdk/include/nnfont.h', 'sdk/lib/nnfont.c', 'sdk/examples/hello.c',
                     'lib/nnv.h', 'kernel/main.c', 'tests/host/test_lib.c', 'lib/fmt.c', 'lib/string.c'):
            dest = self.path / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, dest)
        for name in ('clang-a', 'clang-b', 'objcopy-a', 'objcopy-b', 'hostcc-a', 'hostcc-b', 'ar-a', 'ar-b'):
            exe = self.path / name
            exe.write_text(TOOL)
            exe.chmod(0o755)
            exe.with_suffix('.version').write_text('stand-in 1')
        self.env = dict(os.environ, BUILD_TEST_LOG=str(self.log))
        for key in ('MAKEFLAGS', 'MFLAGS', 'MAKEOVERRIDES'):
            self.env.pop(key, None)

    def run_make(self, targets, *, sdk=False, **settings):
        self.log.write_text('')
        overrides = dict(CLANG=self.path / 'clang-a', OBJCOPY=self.path / 'objcopy-a',
                         HOSTCC=self.path / 'hostcc-a', AR=self.path / 'ar-a', VERSION='test-v1')
        overrides.update(settings)
        args = [MAKE, '-j4', *targets, *(f'{k}={v}' for k, v in overrides.items())]
        p = subprocess.run(args, cwd=self.path / 'sdk' if sdk else self.path, env=self.env,
                           capture_output=True, text=True, timeout=12)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        return set(self.log.read_text().splitlines())

    def test_firmware_boot_and_app_rebuild_on_changed_inputs_not_noops(self):
        targets = ('build/boot.bin', 'build/kernel/main.o', 'build/bin/head.elf')
        initial = self.run_make(targets)
        self.assertIn('build/prog/textutil.o', initial)
        self.assertIn('build/boot.bin', initial)
        self.assertEqual(self.run_make(targets), set())

        changed = self.run_make(targets, CLANG=self.path / 'clang-b')
        self.assertEqual(changed, initial)
        self.assertEqual(self.run_make(targets, CLANG=self.path / 'clang-b'), set())
        (self.path / 'clang-b.version').write_text('stand-in 2')
        self.assertEqual(self.run_make(targets, CLANG=self.path / 'clang-b'), initial)

        config = dict(CLANG=self.path / 'clang-b', OPT='-Os', PROG_CFLAGS="-O1 -DQUOTE='b'",
                      PROG_LDFLAGS='-fuse-ld=lld')
        self.assertEqual(self.run_make(targets, **config), initial)
        self.assertEqual(self.run_make(targets, **config), set())
        changed = self.run_make(targets, VERSION='test-v2', **config)
        self.assertIn('build/kernel/main.o', changed)
        self.assertIn('build/boot.bin', changed)
        self.assertNotIn('build/bin/head.elf', changed)

        rules = self.path / 'tools/toolchain.mk'
        rules.write_text(rules.read_text() + '\n# Simulate a toolchain rule edit.\n')
        self.assertEqual(self.run_make(targets, VERSION='test-v2', **config), initial)

    def test_copy_and_host_compiler_overrides_rebuild(self):
        self.run_make(('build/boot.bin', 'build/host/test_lib'))
        self.assertEqual(self.run_make(('build/boot.bin', 'build/host/test_lib')), set())
        changed = self.run_make(('build/boot.bin', 'build/host/test_lib'),
                                OBJCOPY=self.path / 'objcopy-b', HOSTCC=self.path / 'hostcc-b')
        self.assertIn('build/boot.bin', changed)
        self.assertIn('build/host/test_lib', changed)

    def test_sdk_tracks_compiler_flags_and_archiver(self):
        targets = ('build/hello.elf',)
        initial = self.run_make(targets, sdk=True)
        self.assertIn('build/libnnfont.a', initial)
        self.assertEqual(self.run_make(targets, sdk=True), set())
        changed = dict(CFLAGS='-O1 -DTEST_FLAG=1', LDFLAGS='-fuse-ld=lld', AR=self.path / 'ar-b')
        self.assertEqual(self.run_make(targets, sdk=True, **changed), initial)
        self.assertEqual(self.run_make(targets, sdk=True, **changed), set())


if __name__ == '__main__':
    unittest.main()
