# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Self-check of the xfstests guest's runtime (step 17.1).

The Debian packages of @trixie_xfstests are a closure resolved from the names
in third_party/debian/trixie_packages.bzl, so a new build of a package inside
the snapshot that needs one more library would only show up as a program that
does not start in the guest. This test reads the dynamic section of every ELF
file in the unpacked tree and fails if a needed library is not in it, and
checks that each program xfstests' common/config cannot do without (and the
ones the generic tests call most) is there.

usage: xfstests_runtime_test.py <dpkg_status.tar of @trixie_xfstests> <tree>
"""

import os
import shutil
import struct
import sys
import tarfile
import tempfile

# Programs common/config makes fatal when missing, and the tools the generic
# tests call (merged-usr paths, relative to the tree; the guest image adds
# /bin, /sbin, /lib and /lib64 as links into usr/).
REQUIRED = [
    'usr/bin/bash', 'usr/bin/mount', 'usr/bin/umount', 'usr/bin/perl',
    'usr/bin/gawk', 'usr/bin/sed', 'usr/bin/bc', 'usr/bin/df',
    'usr/sbin/xfs_io', 'usr/sbin/mkfs', 'usr/bin/getfattr',
    'usr/bin/setfattr', 'usr/bin/getfacl', 'usr/bin/setfacl',
    'usr/bin/chattr', 'usr/bin/lsattr', 'usr/bin/findmnt', 'usr/bin/find',
    'usr/bin/xargs', 'usr/bin/diff', 'usr/bin/grep', 'usr/bin/md5sum',
    'usr/bin/stat', 'usr/bin/timeout', 'usr/bin/fio', 'usr/sbin/mkfs.ext4',
    'usr/sbin/mkfs.xfs', 'usr/sbin/mkfs.btrfs', 'usr/sbin/dmsetup',
    'usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2',
]


def needed(path):
    """The DT_NEEDED names of the ELF64 file `path`, [] if it is not one."""
    with open(path, 'rb') as f:
        data = f.read()
    if data[:4] != b'\x7fELF' or data[4] != 2:
        return []
    shoff, = struct.unpack_from('<Q', data, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', data, 0x3a)
    sections = [struct.unpack_from('<IIQQQQIIQQ', data, shoff + i * shentsize)
                for i in range(shnum)]
    names = []
    for (_, kind, _, _, offset, size, link, _, _, entsize) in sections:
        if kind != 6:  # SHT_DYNAMIC
            continue
        strtab = sections[link]
        for i in range(size // entsize):
            tag, value = struct.unpack_from('<qQ', data, offset + i * entsize)
            if tag == 1:  # DT_NEEDED
                start = strtab[4] + value
                names.append(data[start:data.index(b'\0', start)].decode())
    return names


def packages_of(status_tar):
    """The package names in the dpkg status file of the tar."""
    with tarfile.open(status_tar) as tar:
        member = tar.extractfile('./var/lib/dpkg/status')
        text = member.read().decode()
    return [line[len('Package: '):] for line in text.splitlines()
            if line.startswith('Package: ')]


def problems_of(root, required=REQUIRED):
    """What is wrong with the tree at `root`: dangling links, libraries no file
    of the tree provides, required programs that are missing."""
    present = set()
    elves = []
    for directory, _, files in os.walk(root):
        for name in files:
            present.add(name)
            elves.append(os.path.join(directory, name))
    problems = []
    for path in sorted(elves):
        if os.path.islink(path) and not os.path.exists(path):
            problems.append('dangling link: ' + os.path.relpath(path, root))
            continue
        for lib in needed(path):
            if lib not in present:
                problems.append('%s needs %s, which is not in the tree' %
                                (os.path.relpath(path, root), lib))
    for rel in required:
        if not os.path.exists(os.path.join(root, rel)):
            problems.append('missing: ' + rel)
    return problems, len(elves)


def self_check(root):
    """The check must see what is wrong with trees made to be wrong: bash
    without its terminfo library, and a tree without the program it is asked
    for."""
    bad = []
    with tempfile.TemporaryDirectory() as work:
        tree = os.path.join(work, 'tree')
        for rel in ('usr/bin/bash',
                    'usr/lib/x86_64-linux-gnu/libc.so.6'):
            os.makedirs(os.path.dirname(os.path.join(tree, rel)), exist_ok=True)
            shutil.copy(os.path.realpath(os.path.join(root, rel)),
                        os.path.join(tree, rel))
        found, _ = problems_of(tree, required=['usr/bin/bash',
                                               'usr/sbin/nothere'])
        if not any('usr/bin/bash needs libtinfo' in p for p in found):
            bad.append('a bash without its terminfo library passed: %r' % found)
        if 'missing: usr/sbin/nothere' not in found:
            bad.append('a missing required program passed: %r' % found)
        # Putting the library back makes that complaint go away.
        lib = os.path.join(tree, 'usr/lib/x86_64-linux-gnu/libtinfo.so.6')
        shutil.copy(os.path.realpath(os.path.join(
            root, 'usr/lib/x86_64-linux-gnu/libtinfo.so.6')), lib)
        found, _ = problems_of(tree, required=['usr/bin/bash'])
        if any('usr/bin/bash needs libtinfo' in p for p in found):
            bad.append('the terminfo library is in the tree and still '
                       'missing: %r' % found)
    return bad


def main(argv):
    root = argv[2]
    problems, n = problems_of(root)
    print('%d packages, %d files' % (len(packages_of(argv[1])), n))
    for problem in problems:
        print('FAIL:', problem)
    for problem in self_check(root):
        print('FAIL (self-check):', problem)
        problems.append(problem)
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
