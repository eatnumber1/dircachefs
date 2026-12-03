# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Tests the bubblewrap that @alpine_bubblewrap exposes (F207, slice 1).

The launcher of F207 runs agents under Alpine's `bubblewrap-static`, so what
this checks is the packaging contract and nothing about namespaces (that
needs the kernel and is the launcher's own test): the repository holds exactly
that one package, taken from the index it was resolved against
(@alpine_bubblewrap//:index.json); the executable is byte for byte the file
in the signed apk, whose signature, index checksum and datahash are checked
again here against the checked-in keys (the same `apk.verify_apk` the
repository rule ran); and it is a static program that runs straight from
the Bazel tree, with an empty environment and without musl's loader or any
host library.

The pin is the branch (third_party/alpine/README.md), so the version is only
checked for its shape: Alpine's stable branch decides it.
"""

import hashlib
import io
import json
import os
import struct
import subprocess
import sys
import tarfile
import unittest

import apk

# The ELF constants are those of the Linux UAPI headers (Linux v6.8):
# `PT_INTERP` is 3 at include/uapi/linux/elf.h:29, `EI_CLASS` is 4 at
# include/uapi/linux/elf.h:338 (the index of the class byte in e_ident),
# `EI_DATA` is 5 at include/uapi/linux/elf.h:339, `ELFMAG` is "\177ELF" at
# include/uapi/linux/elf.h:348, `ELFCLASS64` is 2 at
# include/uapi/linux/elf.h:353, `ELFDATA2LSB` is 1 at
# include/uapi/linux/elf.h:357 and `EM_X86_64` is 62 at
# include/uapi/linux/elf-em.h:31.
PT_INTERP = 3
EM_X86_64 = 62
EI_CLASS = 4
ELFCLASS64 = 2
EI_DATA = 5
ELFDATA2LSB = 1
ELFMAG = b'\x7fELF'
BWRAP_IN_APK = 'usr/bin/bwrap.static'

# The offsets follow `struct elf64_hdr` (`Elf64_Ehdr`) at
# include/uapi/linux/elf.h:226-241 (Linux v6.8): the 16-byte e_ident
# (`EI_NIDENT`, line 207), then Elf64_Half e_type (offset 16) and e_machine
# (18), Elf64_Word e_version (20), Elf64_Addr e_entry (24), and Elf64_Off
# e_phoff (32), e_shoff (40), Elf64_Word e_flags (48), Elf64_Half e_ehsize
# (52), e_phentsize (54), e_phnum (56), with 2, 4, 8 and 8 bytes for Half,
# Word, Addr and Off (the typedefs at include/uapi/linux/elf.h:16-21); the
# header is 64 bytes long. Each program header starts with Elf64_Word p_type
# (`struct elf64_phdr`, include/uapi/linux/elf.h:260-269) and the table's
# stride is e_phentsize.
EHDR_SIZE = 64
E_MACHINE_OFFSET = 18
E_PHOFF_OFFSET = 32
E_PHENTSIZE_OFFSET = 54


def _program_header_types(path):
    """Returns (machine, [p_type of each program header]) of a 64-bit ELF."""
    with open(path, 'rb') as f:
        header = f.read(EHDR_SIZE)
        if (header[:len(ELFMAG)] != ELFMAG or header[EI_CLASS] != ELFCLASS64 or
                header[EI_DATA] != ELFDATA2LSB):
            raise AssertionError(f'{path} is not a little-endian ELF64 file')
        machine, = struct.unpack_from('<H', header, E_MACHINE_OFFSET)
        phoff, = struct.unpack_from('<Q', header, E_PHOFF_OFFSET)
        # e_phentsize is followed by e_phnum.
        phentsize, phnum = struct.unpack_from('<HH', header,
                                              E_PHENTSIZE_OFFSET)
        types = []
        for i in range(phnum):
            f.seek(phoff + i * phentsize)
            types.append(struct.unpack('<I', f.read(4))[0])
    return machine, types


class BubblewrapTest(unittest.TestCase):

    @classmethod
    def setUpClass(cls):
        with open(RESOLVED, encoding='utf-8') as f:
            cls.resolved = json.load(f)
        with open(INDEX, encoding='utf-8') as f:
            cls.index = json.load(f)

    def test_only_bubblewrap_static_is_taken(self):
        # A static program has no dependencies, so no `closure` is needed;
        # a second package here would mean a dependency crept in.
        self.assertEqual(
            [(p['name'], p['origin']) for p in self.resolved['packages']],
            [('bubblewrap-static', 'bubblewrap')])

    def test_taken_from_the_branch_the_index_pins(self):
        self.assertRegex(self.index['branch'], r'v[0-9]+\.[0-9]+')
        self.assertEqual(self.resolved['branch'], self.index['branch'])
        self.assertEqual(self.resolved['packages'][0]['branch'],
                         self.index['branch'])

    def test_executable_is_the_file_of_the_signed_apk(self):
        package = self.resolved['packages'][0]
        records = [
            r for r in self.index['packages']
            if r['P'] == package['name'] and r['V'] == package['version']
        ]
        self.assertEqual(len(records), 1, 'the signed index lists the build')
        with open(APK, 'rb') as f:
            data_tar = apk.verify_apk(f.read(), apk.load_keys(KEY_FILES),
                                      records[0]['C'])
        with tarfile.open(fileobj=io.BytesIO(data_tar)) as archive:
            member = archive.extractfile(BWRAP_IN_APK)
            self.assertIsNotNone(member, f'{BWRAP_IN_APK} is a file')
            in_apk = hashlib.sha256(member.read()).hexdigest()
        with open(BWRAP, 'rb') as f:
            on_disk = hashlib.sha256(f.read()).hexdigest()
        self.assertEqual(on_disk, in_apk)

    def test_is_a_static_x86_64_program(self):
        machine, types = _program_header_types(BWRAP)
        self.assertEqual(machine, EM_X86_64)
        self.assertNotIn(PT_INTERP, types, 'no ELF interpreter (musl loader)')
        self.assertTrue(os.access(BWRAP, os.X_OK))

    def test_runs_directly_with_an_empty_environment(self):
        # bubblewrap.c (v0.12.0) prints `printf ("%s\n", PACKAGE_STRING)` for
        # `--version` as the only argument, before it touches capabilities,
        # and meson.build defines PACKAGE_STRING as the project name, a
        # space and the version: "bubblewrap 0.12.0".
        result = subprocess.run([os.path.abspath(BWRAP), '--version'],
                                env={},
                                stdin=subprocess.DEVNULL,
                                capture_output=True,
                                text=True,
                                check=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertRegex(result.stdout,
                         r'^bubblewrap [0-9]+\.[0-9]+\.[0-9]+\n$')


if __name__ == '__main__':
    BWRAP, RESOLVED, INDEX, APK, *KEY_FILES = sys.argv[1:]
    unittest.main(argv=sys.argv[:1])
