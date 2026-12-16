# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Builds the mkfs part of a RAM-disk guest's initramfs (step 26.17).

A test whose disks are in the guest's RAM (qemu_test's `ram_disks`) has them
formatted in the guest, by the same Debian tools run-qemu.sh formats a
virtio disk with: this script writes a gzip'd newc cpio archive holding mke2fs,
mkfs.xfs and mkfs.btrfs, the glibc loader and the shared libraries they need
(each stored once under its soname, found from the programs' DT_NEEDED entries
and theirs), and the checked-in mke2fs profile, all under /opt/fstools. The
tools are dynamic glibc programs, so guest/ramdisk_lib.sh runs them through
that loader with --library-path (the way debian_tool runs them on the host),
and /opt/fstools needs none of the guest's own libraries. The kernel unpacks
several concatenated archives into one initramfs, so run-qemu.sh appends this
one to the shared base archive.

usage: mkfstools.py --root DIR --mke2fs-conf FILE --out FILE.cpio.gz

DIR is the unpacked trixie_guest_tree (it holds usr/sbin/, usr/lib/).
"""

import argparse
import gzip
import os
import struct
import sys

PREFIX = 'opt/fstools'
TOOLS = ('mke2fs', 'mkfs.xfs', 'mkfs.btrfs')
TOOL_DIR = 'usr/sbin'
LIBRARY_DIRS = ('usr/lib/x86_64-linux-gnu', 'usr/lib')
LOADER = 'ld-linux-x86-64.so.2'


class FstoolsError(Exception):
    """A tool or library the guest formats with is missing from the tree."""


def newc(entries):
    """Returns a newc cpio archive of (path, mode, data) entries."""
    out = bytearray()

    def pad():
        while len(out) % 4:
            out.append(0)

    for inode, (path, mode, data) in enumerate(
            entries + [('TRAILER!!!', 0, b'')], start=1):
        name = path.encode() + b'\0'
        fields = [inode, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(name), 0]
        out += b'070701' + ''.join(f'{f:08X}' for f in fields).encode()
        out += name
        pad()
        out += data
        pad()
    return bytes(out)


def needed(data):
    """The DT_NEEDED names of the ELF64 file `data`, [] if it is not one."""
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


def build(root, mke2fs_conf):
    """Returns the gzip'd cpio archive of the tools, libraries and profile."""
    entries = []
    made = set()

    def mkdir(path):
        if path and path not in made:
            mkdir(os.path.dirname(path))
            made.add(path)
            entries.append((path, 0o040755, b''))

    def add(path, mode, data):
        mkdir(os.path.dirname(path))
        entries.append((path, mode, data))

    def read(path):
        with open(path, 'rb') as f:
            return f.read()

    pending = []
    for tool in TOOLS:
        path = os.path.join(root, TOOL_DIR, tool)
        if not os.path.isfile(path):
            raise FstoolsError(f'{path} is not in the tree')
        data = read(path)
        add(f'{PREFIX}/{TOOL_DIR}/{tool}', 0o100755, data)
        pending += [(tool, name) for name in needed(data)]
    pending.append(('the loader', LOADER))
    stored = set()
    while pending:
        wanter, name = pending.pop()
        if name in stored:
            continue
        stored.add(name)
        for directory in LIBRARY_DIRS:
            path = os.path.join(root, directory, name)
            if os.path.isfile(path):
                data = read(path)
                add(f'{PREFIX}/{directory}/{name}', 0o100755, data)
                pending += [(name, dep) for dep in needed(data)]
                break
        else:
            raise FstoolsError(f'{wanter} needs {name}, which is not in the tree')
    add(f'{PREFIX}/etc/mke2fs.conf', 0o100644, read(mke2fs_conf))
    return gzip.compress(newc(entries), compresslevel=1, mtime=0)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--root', required=True)
    parser.add_argument('--mke2fs-conf', required=True)
    parser.add_argument('--out', required=True)
    args = parser.parse_args(argv)
    try:
        archive = build(args.root, args.mke2fs_conf)
    except FstoolsError as e:
        print(f'mkfstools.py: {e}', file=sys.stderr)
        return 1
    with open(args.out, 'wb') as f:
        f.write(archive)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
