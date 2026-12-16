# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests for mkfstools.py (step 26.17), on a synthetic Debian tree."""

import gzip
import os
import struct
import tempfile
import unittest

import mkfstools


def read_cpio(data):
    """Returns {path: (mode, bytes)} of a gzip'd newc archive."""
    data = gzip.decompress(data)
    files, pos = {}, 0
    while True:
        assert data[pos:pos + 6] == b'070701'
        fields = [int(data[pos + 6 + 8 * i:pos + 14 + 8 * i], 16)
                  for i in range(13)]
        mode, size, namesize = fields[1], fields[6], fields[11]
        pos += 110
        name = data[pos:pos + namesize - 1].decode()
        pos += namesize
        pos += -pos % 4
        content = data[pos:pos + size]
        pos += size
        pos += -pos % 4
        if name == 'TRAILER!!!':
            return files
        files[name] = (mode, content)


def elf(*libraries):
    """A minimal ELF64 file whose dynamic section needs `libraries`."""
    strtab = b'\0' + b''.join(name.encode() + b'\0' for name in libraries)
    offsets, at = [], 1
    for name in libraries:
        offsets.append(at)
        at += len(name) + 1
    dynamic = b''.join(struct.pack('<qQ', 1, o) for o in offsets)
    dynamic += struct.pack('<qQ', 0, 0)
    header_size = 64
    dynamic_at = header_size
    strtab_at = dynamic_at + len(dynamic)
    shoff = strtab_at + len(strtab)
    shoff += -shoff % 8
    header = bytearray(header_size)
    header[:5] = b'\x7fELF\x02'
    struct.pack_into('<Q', header, 0x28, shoff)
    struct.pack_into('<HH', header, 0x3a, 64, 3)
    null = struct.pack('<IIQQQQIIQQ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
    dyn = struct.pack('<IIQQQQIIQQ', 0, 6, 0, 0, dynamic_at, len(dynamic), 2,
                      0, 8, 16)
    strs = struct.pack('<IIQQQQIIQQ', 0, 3, 0, 0, strtab_at, len(strtab), 0, 0,
                       1, 0)
    body = bytes(header) + dynamic + strtab
    body += bytes(shoff - len(body))
    return body + null + dyn + strs


class MkFstoolsTest(unittest.TestCase):

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = os.path.join(self.tmp.name, 'root')
        for d in ('usr/sbin', 'usr/lib/x86_64-linux-gnu'):
            os.makedirs(os.path.join(self.root, d))
        lib = 'usr/lib/x86_64-linux-gnu/'
        for path, content in [
            ('usr/sbin/mke2fs', elf('libext2fs.so.2', 'libc.so.6')),
            ('usr/sbin/mkfs.xfs', elf('libc.so.6')),
            ('usr/sbin/mkfs.btrfs', elf('libz.so.1', 'libc.so.6')),
            ('usr/sbin/e2fsck', b'not wanted'),
            (lib + 'ld-linux-x86-64.so.2', b'loader'),
            (lib + 'libc.so.6', elf()),
            (lib + 'libz.so.1', elf('libc.so.6')),
            (lib + 'libext2fs.so.2', elf('libcom_err.so.2')),
            (lib + 'libcom_err.so.2', elf()),
            (lib + 'libunused.so.1', elf()),
        ]:
            with open(os.path.join(self.root, path), 'wb') as f:
                f.write(content)
        self.conf = os.path.join(self.tmp.name, 'mke2fs.conf')
        with open(self.conf, 'wb') as f:
            f.write(b'[defaults]\n')

    def files(self):
        return read_cpio(mkfstools.build(self.root, self.conf))

    def test_the_three_mkfs_tools_and_the_checked_in_profile(self):
        files = self.files()
        for tool in ('mke2fs', 'mkfs.xfs', 'mkfs.btrfs'):
            self.assertEqual(files['opt/fstools/usr/sbin/' + tool][0], 0o100755)
        self.assertEqual(files['opt/fstools/etc/mke2fs.conf'][1],
                         b'[defaults]\n')

    def test_nothing_else_of_sbin_comes(self):
        self.assertNotIn('opt/fstools/usr/sbin/e2fsck', self.files())

    def test_the_loader_and_the_libraries_the_tools_need_come_transitively(self):
        files = self.files()
        lib = 'opt/fstools/usr/lib/x86_64-linux-gnu/'
        self.assertEqual(files[lib + 'ld-linux-x86-64.so.2'][1], b'loader')
        for name in ('libc.so.6', 'libz.so.1', 'libext2fs.so.2',
                     'libcom_err.so.2'):
            self.assertIn(lib + name, files)

    def test_a_library_no_tool_needs_does_not_come(self):
        self.assertNotIn('opt/fstools/usr/lib/x86_64-linux-gnu/libunused.so.1',
                         self.files())

    def test_a_missing_tool_is_an_error(self):
        os.unlink(os.path.join(self.root, 'usr/sbin/mkfs.xfs'))
        with self.assertRaisesRegex(mkfstools.FstoolsError, 'mkfs.xfs'):
            mkfstools.build(self.root, self.conf)

    def test_a_missing_library_names_the_program_that_needs_it(self):
        os.unlink(os.path.join(self.root,
                               'usr/lib/x86_64-linux-gnu/libcom_err.so.2'))
        with self.assertRaisesRegex(
                mkfstools.FstoolsError,
                'libext2fs.so.2 needs libcom_err.so.2'):
            mkfstools.build(self.root, self.conf)

    def test_command_line_writes_the_archive(self):
        out = os.path.join(self.tmp.name, 'f.cpio.gz')
        self.assertEqual(
            mkfstools.main(['--root', self.root, '--mke2fs-conf', self.conf,
                            '--out', out]), 0)
        self.assertIn('opt/fstools/usr/sbin/mke2fs',
                      read_cpio(open(out, 'rb').read()))


if __name__ == '__main__':
    unittest.main()
