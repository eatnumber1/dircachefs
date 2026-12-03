# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Checks the contents and modes of //test/qemu:sqlite_rootfs (F360 slice 2b-i).

Host-side: it reads the ext4 image file with Alpine's unprivileged `debugfs -R`
and needs neither root nor a kernel (docs/rules/style/tests-in-qemu.md).

See docs/plan/notes/sqlite-testfixture-design-2026-10-31.md, "The production
path, end to end" (the image).

Also unit-tests the staging functions of the `--image sqlite` mode of
scripts/mkxfstests_rootfs.py, which need no image.

usage: sqlite_rootfs_test.py ROOTFS_IMAGE DEBUGFS
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile
import unittest

from scripts import mkxfstests_rootfs

_STAT_RE = re.compile(
    r'Inode:\s+(\d+)\s+Type:\s+(\w+)\s+Mode:\s+(\d+).*?'
    r'User:\s+(\d+)\s+Group:\s+(\d+)(?:\s+Project:\s+\d+)?\s+Size:\s+(\d+)',
    re.DOTALL,
)


def debugfs_cmd(debugfs, image, request, binary=False):
    """Runs `debugfs -R <request> <image>` and returns stdout."""
    res = subprocess.run(
        [debugfs, '-R', request, image],
        capture_output=True,
        text=not binary,
        check=True,
    )
    return res.stdout


def stat_entry(debugfs, image, path):
    """Returns the parsed `debugfs -R 'stat <path>'` fields, or None."""
    out = debugfs_cmd(debugfs, image, f'stat "{path}"')
    match = _STAT_RE.search(out)
    if not match:
        return None
    return {
        'inode': int(match.group(1)),
        'type': match.group(2),
        'mode': int(match.group(3), 8) & 0o7777,
        'uid': int(match.group(4)),
        'gid': int(match.group(5)),
        'size': int(match.group(6)),
    }


def cat_entry(debugfs, image, path, binary=False):
    """Returns the file contents from `debugfs -R 'cat <path>'`."""
    return debugfs_cmd(debugfs, image, f'cat "{path}"', binary=binary)


def ls_names(debugfs, image, path):
    """Returns the entry names in `path` from `debugfs -R 'ls -p <path>'`."""
    out = debugfs_cmd(debugfs, image, f'ls -p "{path}"')
    names = []
    for line in out.splitlines():
        # One entry per line, `/INODE/MODE/UID/GID/NAME/SIZE/` (debugfs(8),
        # `ls -p`: "a format suitable for parsing"): split on '/', field 0 is
        # the empty text before the leading '/', so the name is field 5.
        parts = line.split('/')
        if len(parts) >= 6 and parts[5] not in ('', '.', '..'):
            names.append(parts[5])
    return names


class SqliteRootfsTest(unittest.TestCase):

    def __init__(self, method_name, image, debugfs):
        super().__init__(method_name)
        self.image = image
        self.debugfs = debugfs

    def assert_regular(self, path, mode):
        info = stat_entry(self.debugfs, self.image, path)
        self.assertIsNotNone(info, f'{path} missing from image')
        self.assertEqual(info['type'], 'regular', path)
        self.assertEqual(info['mode'], mode, path)
        self.assertGreater(info['size'], 0, path)

    def assert_directory(self, path, mode=0o755):
        info = stat_entry(self.debugfs, self.image, path)
        self.assertIsNotNone(info, f'{path} missing from image')
        self.assertEqual(info['type'], 'directory', path)
        self.assertEqual(info['mode'], mode, path)

    def test_testfixture_present_and_executable(self):
        self.assert_regular('/sqlite/testfixture', 0o755)
        head = cat_entry(
            self.debugfs, self.image, '/sqlite/testfixture', binary=True
        )[:4]
        self.assertEqual(head, b'\x7fELF')

    def test_tcl_library_present(self):
        for rel in (
            'init.tcl',
            'tclIndex',
            'package.tcl',
            'clock.tcl',
            'encoding/ascii.enc',
            'encoding/iso8859-1.enc',
        ):
            self.assert_regular(f'/usr/lib/tcl8.6/{rel}', 0o644)

    def test_select1_and_sqlite_test_files_present(self):
        for name in (
            'select1.test',
            'tester.tcl',
            'thread_common.tcl',
            'malloc_common.tcl',
            'dbfuzz2-seed1.db',
            'fuzzdata1.db',
            'sessionfuzz-data1.db',
            'imposter1.sql',
            'regexp1.sql',
        ):
            self.assert_regular(f'/sqlite/test/{name}', 0o644)
        names = ls_names(self.debugfs, self.image, '/sqlite/test')
        exts = {name.rsplit('.', 1)[-1] for name in names if '.' in name}
        self.assertTrue({'test', 'tcl', 'db', 'sql'}.issubset(exts), exts)
        self.assertFalse(any(name.endswith('.c') for name in names))
        # test/ of sqlite-src-3530400 (the pin of @sqlite_src, MODULE.bazel)
        # holds 1190 *.test files: Glob test/*.test over the extracted
        # archive, 2026-11-17. The bound has margin for a re-pin, and fails if
        # the filegroup stops staging most of them.
        self.assertGreater(
            sum(1 for name in names if name.endswith('.test')), 1100
        )

    def test_busybox_etc_and_mount_points_present(self):
        root_info = stat_entry(self.debugfs, self.image, '/')
        self.assertIsNotNone(root_info)
        self.assertEqual(root_info['uid'], 0)
        self.assertEqual(root_info['gid'], 0)
        self.assert_regular('/bin/busybox', 0o755)
        sh_info = stat_entry(self.debugfs, self.image, '/bin/sh')
        self.assertIsNotNone(sh_info)
        self.assertEqual(sh_info['type'], 'symlink')
        self.assert_regular('/etc/passwd', 0o644)
        self.assert_regular('/etc/group', 0o644)
        self.assertIn(
            'root:x:0:0::/root:/bin/sh\n',
            cat_entry(self.debugfs, self.image, '/etc/passwd'),
        )
        self.assertIn(
            'root:x:0:\n', cat_entry(self.debugfs, self.image, '/etc/group')
        )
        mtab_info = stat_entry(self.debugfs, self.image, '/etc/mtab')
        self.assertIsNotNone(mtab_info)
        self.assertEqual(mtab_info['type'], 'symlink')
        for mp in (
            '/mnt/test',
            '/mnt/scratch',
            '/cache',
            '/proc',
            '/sys',
            '/dev',
        ):
            self.assert_directory(mp, 0o755)
        self.assert_directory('/tmp', 0o1777)


class StageSqliteTests(unittest.TestCase):

    def scratch(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        return d.name

    def test_only_test_dir_files_with_test_extensions_are_staged(self):
        mark = mkxfstests_rootfs.SQLITE_MARK
        tmp = self.scratch()
        sources = []
        for rel in ('test/a.test', 'test/b.db', 'test/c.c',
                    'test/sub/d.test', 'src/e.test'):
            path = os.path.join(tmp, 'in', mark + rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, 'w', encoding='utf-8') as f:
                f.write(rel)
            sources.append(path)
        root = os.path.join(tmp, 'root')
        mkxfstests_rootfs.stage_sqlite_tests(root, sources)
        staged = sorted(
            os.path.relpath(os.path.join(d, n), root)
            for d, _, names in os.walk(root) for n in names
        )
        self.assertEqual(staged, ['sqlite/test/a.test', 'sqlite/test/b.db'])

    def test_no_test_file_is_an_error(self):
        mark = mkxfstests_rootfs.SQLITE_MARK
        tmp = self.scratch()
        path = os.path.join(tmp, mark + 'test/c.c')
        os.makedirs(os.path.dirname(path))
        with open(path, 'w', encoding='utf-8') as f:
            f.write('x')
        with self.assertRaisesRegex(
                mkxfstests_rootfs.RootfsError, 'no SQLite test files'):
            mkxfstests_rootfs.stage_sqlite_tests(tmp + '/root', [path])

    def test_path_without_archive_mark_is_an_error(self):
        with self.assertRaises(mkxfstests_rootfs.RootfsError):
            mkxfstests_rootfs.stage_tcl_library('/nonexistent', ['/x/init.tcl'])


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('image', help='the sqlite_rootfs ext4 image')
    parser.add_argument('debugfs', help="Alpine's debugfs")
    args = parser.parse_args(argv)
    image, debugfs = args.image, args.debugfs
    loader = unittest.TestLoader()
    suite = unittest.TestSuite(
        SqliteRootfsTest(name, image, debugfs)
        for name in loader.getTestCaseNames(SqliteRootfsTest)
    )
    suite.addTests(loader.loadTestsFromTestCase(StageSqliteTests))
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
