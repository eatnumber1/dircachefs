# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Checks that the xfstests image's size follows what the image holds.

The image was a constant (640M) that the sanitizer builds' larger helper
programs overflowed ("Could not allocate block in ext2 filesystem"); the size
is now the staged tree plus a margin (scripts/mkxfstests_rootfs.py,
image_bytes). Host-side and needs no image. Also checks that guest/init's
install_dcfs_into fails the guest, naming the file, when a copy into the
image fails (a margin too small: mke2fs never sees what the guest writes).

usage: mkxfstests_rootfs_image_test.py GUEST_INIT
"""

import contextlib
import io
import os
import subprocess
import sys
import tempfile
import unittest

from scripts import mkxfstests_rootfs

_MIB = 1 << 20


def _file(root, rel, size):
    path = os.path.join(root, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.truncate(size)


class ImageBytesTest(unittest.TestCase):

    def test_tree_counts_whole_blocks(self):
        with tempfile.TemporaryDirectory() as root:
            _file(root, 'a', 1)
            _file(root, 'b', 4097)
            # Two files of one and two blocks and the root directory's block.
            self.assertEqual(mkxfstests_rootfs.tree_bytes(root), 4096 * 4)

    def test_image_grows_with_the_tree(self):
        with tempfile.TemporaryDirectory() as small, \
                tempfile.TemporaryDirectory() as large:
            _file(small, 'helper', 10 * _MIB)
            _file(large, 'helper', 300 * _MIB)
            margin = 64 * _MIB
            self.assertGreater(
                mkxfstests_rootfs.image_bytes(large, margin),
                mkxfstests_rootfs.image_bytes(small, margin) + 289 * _MIB)

    def test_image_holds_the_tree_and_the_margin(self):
        with tempfile.TemporaryDirectory() as root:
            _file(root, 'helper', 200 * _MIB)
            margin = 96 * _MIB
            image = mkxfstests_rootfs.image_bytes(root, margin)
            self.assertGreaterEqual(
                image, mkxfstests_rootfs.tree_bytes(root) + margin)
            self.assertEqual(image % _MIB, 0)


class MarginOptionTest(unittest.TestCase):

    def _args(self, *sizes):
        return mkxfstests_rootfs.make_parser().parse_args([
            '--out', 'o', '--mke2fs', '/bin/true', '--mke2fs-conf', 'c',
            '--busybox', 'b', *sizes])

    def test_size_and_margin_exclude_each_other(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                self._args('--size', '640M', '--margin', '256M')

    def test_one_of_size_and_margin_is_required(self):
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                self._args()

    def test_exact_size_of_a_known_tree(self):
        # 160 MiB file, the root's and tmp's directory blocks (8192 bytes):
        # the tree is 160 MiB + 8192; a sixteenth more is 10 MiB + 512; with
        # no margin that is 170 MiB + 8704, which rounds up to 171 MiB. The
        # sixteenth matters: without it the image is 161 MiB.
        with tempfile.TemporaryDirectory() as root:
            _file(root, 'helper', 160 * _MIB)
            os.mkdir(os.path.join(root, 'tmp'))
            self.assertEqual(mkxfstests_rootfs.tree_bytes(root),
                             160 * _MIB + 8192)
            self.assertEqual(mkxfstests_rootfs.image_bytes(root, 0),
                             171 * _MIB)
            self.assertEqual(
                mkxfstests_rootfs.image_bytes(root, 96 * _MIB), 267 * _MIB)

    def test_margin_makes_the_image_image_bytes_long(self):
        with tempfile.TemporaryDirectory() as work:
            root = os.path.join(work, 'root')
            os.mkdir(root)
            os.mkdir(os.path.join(root, 'tmp'))
            _file(root, 'helper', 160 * _MIB)
            args = self._args('--margin', '96M')
            args.out = os.path.join(work, 'out.ext4')
            with contextlib.redirect_stderr(io.StringIO()):
                mkxfstests_rootfs._write_image(
                    work, root, args, [], 'label', 'uuid', 'seed')
            self.assertEqual(os.stat(args.out).st_size, 267 * _MIB)

    def test_size_fixes_the_image_size(self):
        with tempfile.TemporaryDirectory() as work:
            root = os.path.join(work, 'root')
            os.mkdir(root)
            os.mkdir(os.path.join(root, 'tmp'))
            args = self._args('--size', '3M')
            args.out = os.path.join(work, 'out.ext4')
            mkxfstests_rootfs._write_image(
                work, root, args, [], 'label', 'uuid', 'seed')
            self.assertEqual(os.stat(args.out).st_size, 3 * _MIB)


class StageDebianTest(unittest.TestCase):
    """stage_debian under the sandbox: a tree artifact's files are links.

    A sandboxed action sees each file of a tree artifact as an absolute
    symlink to the file in the output tree (measured, 2026-12-21: 160-byte
    targets under bazel-out), and the tree's own relative symlinks as
    absolute symlinks to those symlinks. CI's processwrapper sandbox gave the
    xfstests guest an image of dangling links (no bash, perl or xfs_io).
    """

    def test_files_are_copied_and_the_trees_own_links_kept(self):
        with tempfile.TemporaryDirectory() as work:
            output = os.path.join(work, 'output', 'tree')
            _file(output, 'usr/bin/gawk', 5)
            _file(output, 'usr/bin/bash', 7)
            os.symlink('gawk', os.path.join(output, 'usr/bin/awk'))
            sandbox = os.path.join(work, 'sandbox', 'tree')
            os.makedirs(os.path.join(sandbox, 'usr/bin'))
            for name in ('gawk', 'bash', 'awk', 'su'):
                path = os.path.join(output, 'usr/bin', name)
                if name == 'su':
                    _file(output, 'usr/bin/su', 1)
                os.symlink(path, os.path.join(sandbox, 'usr/bin', name))
            root = os.path.join(work, 'root')
            os.mkdir(root)
            mkxfstests_rootfs.stage_debian(root, sandbox)
            bash = os.path.join(root, 'usr/bin/bash')
            self.assertFalse(os.path.islink(bash))
            self.assertEqual(os.stat(bash).st_size, 7)
            self.assertFalse(os.path.islink(os.path.join(root, 'usr/bin/gawk')))
            self.assertEqual(
                os.readlink(os.path.join(root, 'usr/bin/awk')), 'gawk')
            self.assertFalse(os.path.lexists(os.path.join(root, 'usr/bin/su')))

    def test_an_absolute_link_outside_the_output_is_refused(self):
        with tempfile.TemporaryDirectory() as work:
            _file(work, 'host/passwd', 3)
            sandbox = os.path.join(work, 'sandbox', 'tree')
            os.makedirs(os.path.join(sandbox, 'etc'))
            os.symlink(os.path.join(work, 'host/passwd'),
                       os.path.join(sandbox, 'etc/passwd'))
            root = os.path.join(work, 'root')
            os.mkdir(root)
            with self.assertRaisesRegex(
                    mkxfstests_rootfs.RootfsError,
                    'etc/passwd: absolute link to .*host/passwd.*fix:'):
                mkxfstests_rootfs.stage_debian(root, sandbox)
            self.assertFalse(
                os.path.lexists(os.path.join(root, 'etc/passwd')))

    def test_relative_links_stay_links(self):
        with tempfile.TemporaryDirectory() as work:
            tree = os.path.join(work, 'tree')
            _file(tree, 'usr/lib/libx.so.1', 3)
            os.symlink('libx.so.1', os.path.join(tree, 'usr/lib/libx.so'))
            _file(tree, 'usr/bin/su', 1)
            root = os.path.join(work, 'root')
            os.mkdir(root)
            mkxfstests_rootfs.stage_debian(root, tree)
            self.assertEqual(
                os.readlink(os.path.join(root, 'usr/lib/libx.so')),
                'libx.so.1')


# guest/init's install_dcfs_into, run by sh with its commands stubbed: a copy
# that fails (the image's margin is too small) must end the guest with a
# TEST-FAILED line that names the file, not leave a truncated dcfs behind.
_INIT = None


def _function(name):
    with open(_INIT) as f:
        text = f.read()
    start = text.index(name + '() {')
    return text[start:text.index('\n}\n', start) + 3]


def _run_install(failing_copy, sanitizer):
    stubs = (
        'finish() { echo FINISHED; exit 3; }\n'
        'cp() { case "$*" in *%s*) return 1;; esac; return 0; }\n'
        'find() { echo %s; }\n') % (
            failing_copy, '/usr/lib/ld-linux-x86-64.so.2' if sanitizer else '')
    script = stubs + _function('install_dcfs_into') + (
        'DCFS_SANITIZER=%s\ninstall_dcfs_into "$1"\n' %
        ('asan' if sanitizer else ''))
    with tempfile.TemporaryDirectory() as root:
        return subprocess.run(['sh', '-c', script, 'sh', root],
                              capture_output=True, text=True)


class InstallDcfsTest(unittest.TestCase):

    def test_good_copies_end_without_a_verdict(self):
        done = _run_install('nothing-fails', False)
        self.assertEqual(done.returncode, 0, done.stdout + done.stderr)
        self.assertNotIn('TEST-FAILED', done.stdout)

    def test_failed_copy_of_the_binaries_fails_the_guest(self):
        done = _run_install('/bin/dcfs', False)
        self.assertEqual(done.returncode, 3, done.stdout + done.stderr)
        self.assertIn('TEST-FAILED', done.stdout)
        self.assertIn('rootfs margin too small', done.stdout)

    def test_failed_copy_of_a_library_names_the_file(self):
        done = _run_install('ld-linux', True)
        self.assertEqual(done.returncode, 3, done.stdout + done.stderr)
        self.assertIn('TEST-FAILED', done.stdout)
        self.assertIn('/usr/lib/ld-linux-x86-64.so.2', done.stdout)
        self.assertIn('rootfs margin too small', done.stdout)


if __name__ == '__main__':
    _INIT = sys.argv.pop(1)
    unittest.main()
