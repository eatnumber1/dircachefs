# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Assembles the xfstests guest's root file system, an ext4 image (step 17.1).

The generic tests need bash, GNU coreutils, util-linux's mount and a dozen
other tools, and about 100 MB of helper programs; none of it fits the
busybox initramfs every other test boots (it would sit in the guest's
tmpfs). The image is the guest's root instead: guest/init mounts it, chroots
into it and runs guest/xfstests.sh there, the way the NFS test runs in its
Debian image (qemu_test's `rootfs`). Contents:

  /                  the Debian trixie packages of @trixie_xfstests (bash,
                     coreutils, mount, attr, acl, xfs_io, ...), their own
                     symlinks kept, at their Debian paths, with the merged-usr
                     links (/bin, /sbin, /lib, /lib64 into /usr) and awk
                     (an alternatives link that Debian's postinst makes)
  /bin/busybox       Debian's static busybox, with a link for every applet
                     that no Debian package supplies (/bin/sh among them)
  /xfstests/         check, common/, tests/generic/ (with the group.list that
                     the Makefile would generate from each test's
                     _begin_fstest line), the helper programs of src/ and
                     ltp/ (built by Bazel: //third_party/xfstests) and the
                     per-filesystem lists of tests (--list)
  /etc               passwd and group with root, nobody and the users the
                     tests expect (fsgqa, 123456-fsgqa, fsgqa2), mtab
  /usr/local/bin/mount, /usr/local/bin/umount
                     mount that gives every FUSE mount its dcfs options, and
                     umount that takes the source of a dcfs mount for the
                     mount (both then run umount.fuse.dcfs, step 15.6b)
  /mnt/test, /mnt/scratch, /cache, /tmp, /proc, /sys, /dev
                     the mount points the guest script uses

The image is made without privilege by `mke2fs -d` (trixie's, through the
wrapper that runs it on this host), so every file belongs to the user that
ran the build: root reads and writes all of it, and the modes are what the
tests need (everything readable and traversable by the test users).

The Debian packages arrive as one tree artifact (debian_tree), whose own
symlinks are relative and stay symlinks (stage_debian).

The image is as large as what it holds plus --margin, the room the guest
writes into it (guest/init copies dcfs and, under a sanitizer, its libraries
in); --size SIZE fixes the size instead (the SQLite image).

usage: mkxfstests_rootfs.py --out IMAGE --margin 128M --mke2fs PROG
           --mke2fs-conf FILE --busybox FILE --debian TREE
           --xfstests FILE... --helpers FILE... [--list FILE...]

A second mode, `--image sqlite`, assembles the SQLite guest's root file system
instead (see "The SQLite image" below); the default is `--image xfstests`:

usage: mkxfstests_rootfs.py --image sqlite --out IMAGE --size SIZE
           --mke2fs PROG --mke2fs-conf FILE --busybox FILE
           --testfixture FILE --tcl-library FILE... --tests FILE...
"""

import argparse
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile

XFSTESTS_MARK = '+http_archive+xfstests/'

# Users and groups the tests look up (xfstests' README, step 6).
PASSWD = [
    ('root', 0, 0, '/root'),
    ('nobody', 65534, 65534, '/'),
    ('daemon', 2, 2, '/'),
    ('fsgqa', 123456, 123456, '/home/fsgqa'),
    ('123456-fsgqa', 123457, 123457, '/home/123456-fsgqa'),
    ('fsgqa2', 123458, 123458, '/home/fsgqa2'),
]

MOUNT_POINTS = [
    'proc', 'sys', 'dev', 'tmp', 'mnt/test', 'mnt/scratch', 'cache', 'src',
    'root', 'home/fsgqa', 'home/123456-fsgqa', 'home/fsgqa2', 'run', 'var/tmp',
    'usr/local/bin', 'xfstests/results'
]

# A test file's group line: "<name> <group>..." from its _begin_fstest.
TEST_NAME = re.compile(r'^[0-9]{3}-?[A-Za-z0-9-]*$')
BEGIN = re.compile(r'^_begin_fstest(?:\s+(.*))?$')


class RootfsError(Exception):
    """The inputs cannot be turned into an image."""


def _after(path, mark):
    """The part of an input path after the first `mark`."""
    index = path.find(mark)
    if index < 0:
        raise RootfsError('%s: no %s in the path' % (path, mark))
    return path[index + len(mark):]


def _put(root, rel, source, mode=None):
    """Copies the file `source` to root/rel with readable, traversable modes."""
    dest = os.path.join(root, rel)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    if os.path.lexists(dest):
        os.unlink(dest)
    shutil.copyfile(source, dest)
    if mode is None:
        mode = stat.S_IMODE(os.stat(source).st_mode)
        mode = 0o755 if mode & 0o111 else 0o644
    os.chmod(dest, mode)


def _symlink(root, rel, target):
    dest = os.path.join(root, rel)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    if os.path.lexists(dest):
        os.unlink(dest)
    os.symlink(target, dest)


def _copy_file(source, dest):
    """Copies a file of the tree with the readable, traversable modes."""
    shutil.copyfile(source, dest)
    os.chmod(dest, 0o755 if os.stat(source).st_mode & 0o111 else 0o644)


def _copy_tree(source, dest, tree, rel=''):
    """Copies a debian_tree directory, keeping the tree's own symlinks.

    The tree has no absolute symlinks (tree_links makes them relative), so one
    that is absolute is the sandbox's: it links each file of a tree artifact
    into the action's inputs with an absolute path to the file in the output
    tree (measured under processwrapper-sandbox, 2026-12-21), and the tree's
    own symlinks with one to the symlink. Copying those links as they are made
    an image of dangling links (CI run 50779057879, F2002). Such a link is
    replaced by the file it names, or by the tree's own link. An absolute link
    that does not name the same path under a directory called like the tree is
    not the sandbox's: it is refused, not followed, so that no file of the
    host reaches the image.

    Args:
      source: the directory to copy (the tree, or a directory of it).
      dest: where it is copied to.
      tree: the debian_tree directory given to stage_debian.
      rel: `source`'s path relative to `tree`.

    Raises:
      RootfsError: an absolute link names a path outside the tree's output.
    """
    os.makedirs(dest, exist_ok=True)
    tree_name = os.path.basename(os.path.normpath(tree))
    for entry in os.scandir(source):
        target = os.path.join(dest, entry.name)
        entry_rel = os.path.join(rel, entry.name)
        if entry.is_symlink():
            link = os.readlink(entry.path)
            if os.path.isabs(link):
                expected = os.sep + os.path.join(tree_name, entry_rel)
                if not link.endswith(expected):
                    raise RootfsError(
                        '%s: absolute link to %s, which is not %s in the '
                        "tree's output; fix: make the link relative in the "
                        "tree (third_party/debian's tree_links) or drop the "
                        'package that makes it' % (entry.path, link, expected))
                if os.path.islink(link):
                    os.symlink(os.readlink(link), target)
                elif os.path.isdir(link):
                    _copy_tree(link, target, tree, entry_rel)
                else:
                    _copy_file(link, target)
            else:
                os.symlink(link, target)
        elif entry.is_dir():
            _copy_tree(entry.path, target, tree, entry_rel)
        else:
            _copy_file(entry.path, target)


def stage_debian(root, tree):
    """Copies the unpacked Debian packages and adds what dpkg would have made.

    The tree keeps its relative symlinks. It has no merged-usr links (the
    unpacking leaves them out, F1338 S0 M7), so they are made here, before
    anything else is staged, so that busybox's /bin/sh lands in usr/bin. awk is
    an alternatives link that gawk's postinst makes.

    Args:
      root: the directory the image is built from.
      tree: the debian_tree directory.
    """
    for link in ('bin', 'sbin', 'lib', 'lib64'):
        _symlink(root, link, 'usr/' + link)
    _copy_tree(tree, root, tree)
    os.chmod(root, 0o755)
    for directory, dirs, _ in os.walk(root):
        for d in dirs:
            full = os.path.join(directory, d)
            if not os.path.islink(full):
                os.chmod(full, 0o755)
    _symlink(root, 'usr/bin/awk', 'gawk')
    # util-linux's su asks PAM, which has no configuration here, and so
    # refuses every user (xfstests: "fsgqa cannot execute commands"); busybox's
    # su, which stage_busybox links in its place, reads /etc/passwd.
    os.unlink(os.path.join(root, 'usr/bin/su'))


def stage_busybox(root, busybox):
    _put(root, 'bin/busybox', busybox, 0o755)
    listing = subprocess.run([busybox, '--list-full'], check=True,
                             capture_output=True, text=True).stdout.split()
    taken = set()
    for directory in ('bin', 'sbin', 'usr/bin', 'usr/sbin'):
        full = os.path.join(root, directory)
        if os.path.isdir(full):
            taken.update(os.listdir(full))
    for applet in sorted(listing):
        name = os.path.basename(applet)
        if name in taken or name == 'busybox':
            continue
        depth = applet.count('/')
        _symlink(root, applet, '../' * depth + 'bin/busybox')
        taken.add(name)


def group_list(tests_dir):
    """tools/mkgroupfile's output for tests/generic: one line per test."""
    lines = []
    for name in sorted(os.listdir(tests_dir)):
        if not TEST_NAME.match(name):
            continue
        with open(os.path.join(tests_dir, name), encoding='utf-8',
                  errors='replace') as f:
            for line in f:
                match = BEGIN.match(line.rstrip('\n'))
                if match:
                    lines.append(('%s %s' % (name, match.group(1) or '')).rstrip())
                    break
    return ('# QA groups control file, generated by mkxfstests_rootfs.py from\n'
            "# each test's _begin_fstest line (tools/mkgroupfile).\n\n" +
            '\n'.join(lines) + '\n')


def stage_xfstests(root, files, helpers):
    for path in files:
        rel = _after(path, XFSTESTS_MARK)
        _put(root, 'xfstests/' + rel, path)
    for path in helpers:
        name = os.path.basename(path)
        if name.startswith('helper_vfs_'):
            dest = 'xfstests/src/vfs/' + name[len('helper_vfs_'):]
        elif name.startswith('helper_aio-dio-regress_'):
            dest = ('xfstests/src/aio-dio-regress/' +
                    name[len('helper_aio-dio-regress_'):])
        elif name.startswith('helper_'):
            dest = 'xfstests/src/' + name[len('helper_'):]
        elif name in ('fsstress', 'fsx', 'aio-stress'):
            dest = 'xfstests/ltp/' + name
        else:
            raise RootfsError('%s: not a helper program' % path)
        _put(root, dest, path, 0o755)
    generic = os.path.join(root, 'xfstests/tests/generic')
    with open(os.path.join(generic, 'group.list'), 'w', encoding='utf-8') as f:
        f.write(group_list(generic))
    os.chmod(os.path.join(root, 'xfstests/check'), 0o755)
    for directory, _, names in os.walk(os.path.join(root, 'xfstests/tests')):
        for name in names:
            # The test scripts are run as ./tests/generic/NNN by check.
            if TEST_NAME.match(name):
                os.chmod(os.path.join(directory, name), 0o755)


def stage_etc(root, hostname, users, shell='/bin/sh'):
    """Writes root/etc: passwd and group, hostname, hosts and mtab.

    Args:
      root: the directory the image is built from.
      hostname: the guest's host name.
      users: (name, uid, gid, home) of each user and group; root is first.
      shell: the users' login shell (the xfstests image uses bash: busybox's
        sh runs its own applets, not coreutils', for the tests' commands).
    """
    etc = os.path.join(root, 'etc')
    os.makedirs(etc, exist_ok=True)
    with open(os.path.join(etc, 'passwd'), 'w') as f:
        for name, uid, gid, home in users:
            f.write('%s:x:%d:%d::%s:%s\n' % (name, uid, gid, home, shell))
    with open(os.path.join(etc, 'group'), 'w') as f:
        for name, _, gid, _ in users:
            f.write('%s:x:%d:\n' % ('wheel' if name == 'root' else name, gid))
        f.write('root:x:0:\n')
    with open(os.path.join(etc, 'hostname'), 'w') as f:
        f.write(hostname + '\n')
    with open(os.path.join(etc, 'hosts'), 'w') as f:
        f.write('127.0.0.1 localhost\n::1 localhost\n')
    _symlink(root, 'etc/mtab', '/proc/self/mounts')


MOUNT_WRAPPER = """#!/bin/sh
# Installed by mkxfstests_rootfs.py (step 17.1), ahead of /bin/mount in PATH.
#
# xfstests mounts a FUSE file system with `mount -t fuse.dcfs OPTIONS DEV DIR`
# (FSTYP=fuse, FUSE_SUBTYP=.dcfs), and a few tests mount it with the plain type
# of FSTYP (`mount -t fuse DEV DIR`, which has no helper) or with options of
# their own. dcfs needs a cache database for every mount (dcfs.cache_db, until
# plan step 15.3's default) and the tests make device nodes and setuid
# files, which libfuse mounts refuse by default (README.md: nosuid,nodev
# unless dcfs.fuse_opt=suid and =dev), so this adds all of them (the last two
# unless the test asks for nosuid), the database named after the source
# directory (guest/xfstests.sh), and calls the helper that serves every FUSE
# mount of this guest.
# dcfs refuses the options of a native mount, since it makes none (step 15.11),
# and the guest's native mount is the script's (guest/xfstests.sh): nosuid is
# only the FUSE mount's (above) and goes no further, and the timestamp
# options (generic/003 and 120 mount with access time ones, generic/622 with
# lazytime) are the backing file system's, so this passes them, or relatime
# and diratime (what it was made with) when the test gives none, to the
# helper (guest/xfstests_mount_wrapper.cc), which
# mounts the backing file system again with them before dcfs starts. `ro` is
# dcfs.ro, dcfs's own way to mount read-only.
type=""
prev=""
fuse_opts=",dcfs.fuse_opt=suid,dcfs.fuse_opt=dev"
dev=""
dir=""
remount=0
atime=relatime
diratime=diratime
lazytime=""
# Options of a native mount, which dcfs refuses: kept out of its command line.
native_opts="nosuid|noatime|relatime|strictatime|nodiratime|lazytime"
for arg in "$@"; do
	case "$prev" in
	-t) type=$arg ;;
	-o)
		case ",$arg," in *,remount,*) remount=1 ;; esac
		case ",$arg," in *,nosuid,*) fuse_opts="" ;; esac
		for o in $(echo "$arg" | tr , ' '); do
			case "$o" in
			noatime | relatime | strictatime) atime=$o ;;
			nodiratime) diratime=nodiratime ;;
			lazytime) lazytime=,lazytime ;;
			esac
		done
		;;
	esac
	case "$arg" in
	-*) ;;
	*)
		if [ "$prev" != -t ] && [ "$prev" != -o ] && [ "$prev" != -O ]; then
			dev=$dir
			dir=$arg
		fi
		;;
	esac
	prev=$arg
done
case "$type" in
fuse | fuse.dcfs | dcfs)
	if [ "$remount" = 0 ] && [ -n "$dev" ]; then
		n=$#
		skip=0
		while [ "$n" -gt 0 ]; do
			a=$1
			shift
			n=$((n - 1))
			if [ "$skip" = 1 ]; then
				skip=0
			elif [ "$a" = -t ]; then
				skip=1
			elif [ "$a" = -o ]; then
				o=$(echo "$1" |
					tr , '\\n' |
					sed 's/^ro$/dcfs.ro/' |
					grep -v -x -E "$native_opts" |
					paste -s -d,)
				shift
				n=$((n - 1))
				[ -n "$o" ] && set -- "$@" -o "$o"
			else
				set -- "$@" "$a"
			fi
		done
		export DCFS_XFSTESTS_TIMES="$atime,$diratime$lazytime"
		# No retry and no wait for the previous daemon: umount(8) runs
		# umount.fuse.dcfs (step 15.6b), which returns when the daemon has exited.
		db=/cache/$(echo "${dev#/}" | tr / _).db
		opts="dcfs.cache_db=$db$fuse_opts"
		exec /bin/mount -t fuse.dcfs -o "$opts" "$@"
	fi
	;;
esac
exec /bin/mount "$@"
"""

UMOUNT_WRAPPER = """#!/bin/sh
# Installed by mkxfstests_rootfs.py (step 26.30), ahead of /bin/umount in PATH.
#
# xfstests unmounts a FUSE file system by what it mounted: `umount DEV`, where
# DEV is the source of the mount. dcfs's source is a directory (step 15.11),
# and umount(8) takes a path that is a directory for a mount point and
# answers "not mounted" when none is, so this puts the mount point of the
# dcfs mount whose source the argument is in its place. An argument that is a
# mount point, or is not the source of a dcfs mount, goes to umount(8) as it is.
# It runs `umount -c`, which finds the mount's type (fuse.dcfs) in mountinfo and
# so runs umount.fuse.dcfs, which returns when the daemon has exited: a plain
# `umount PATH` asks statfs(2), whose answer (fuse) has no helper here, and
# would return while the daemon still holds its cache database (generic/097
# mounted it again at once and was refused: "in use by another dcfs process").
n=$#
while [ "$n" -gt 0 ]; do
	a=$1
	shift
	n=$((n - 1))
	case "$a" in
	/*)
		mp=$(awk -v src="$a" '
			$5 == src { target = 1 }
			{
				for (i = 6; i <= NF; i++) {
					if ($i != "-") continue
					if ($(i + 1) != "fuse.dcfs") continue
					if ($(i + 2) == src) found = $5
				}
			}
			END { if (!target) print found }' /proc/self/mountinfo)
		[ -n "$mp" ] && a=$mp
		;;
	esac
	set -- "$@" "$a"
done
exec /bin/umount -c "$@"
"""


def stage_wrappers(root):
    for name, text in (('mount', MOUNT_WRAPPER), ('umount', UMOUNT_WRAPPER)):
        dest = os.path.join(root, 'usr/local/bin', name)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, 'w') as f:
            f.write(text)
        os.chmod(dest, 0o755)


def stage_lists(root, files):
    for path in files:
        _put(root, 'xfstests/dcfs/' + os.path.basename(path), path, 0o644)


def _write_image(work, root, args, mount_points, label, uuid, hash_seed):
    """Makes the mount points, fixes the modes and has mke2fs write the image.

    Args:
      work: a scratch directory that holds the image until it is copied.
      root: the staged directory the image is built from.
      args: the parsed command line (--size, --mke2fs, --mke2fs-conf, --out).
      mount_points: the directories to create under root.
      label: the ext4 label.
      uuid: the file system's UUID.
      hash_seed: the directory hash seed, a UUID.

    Raises:
      subprocess.CalledProcessError: mke2fs failed.
      OSError: a file cannot be read or written.
    """
    # The clock, UUID, hash seed and label are fixed so that the same inputs
    # give the same image bytes. SOURCE_DATE_EPOCH is the reproducible-builds
    # convention for a build's timestamp
    # (https://reproducible-builds.org/specs/source-date-epoch/);
    # E2FSPROGS_FAKE_TIME is e2fsprogs' own clock override, used the same way
    # in `build` of third_party/debian/scripts/mkrootfs.py (its behaviour is
    # from that use, not from a man page: mke2fs(8) documents neither variable).
    # MKE2FS_CONFIG names the config file (mke2fs(8), "ENVIRONMENT").
    env = dict(os.environ, MKE2FS_CONFIG=os.path.abspath(args.mke2fs_conf),
               SOURCE_DATE_EPOCH='1791275242',
               E2FSPROGS_FAKE_TIME='1791275242')
    for rel in mount_points:
        os.makedirs(os.path.join(root, rel), exist_ok=True)
    for directory, dirs, _ in os.walk(root):
        for d in dirs:
            full = os.path.join(directory, d)
            if not os.path.islink(full):
                os.chmod(full, 0o755)
    os.chmod(os.path.join(root, 'tmp'), 0o1777)
    image = os.path.join(work, 'rootfs.ext4')
    with open(image, 'wb') as f:
        if args.size is not None:
            f.truncate(_size(args.size))
        else:
            size = image_bytes(root, _size(args.margin))
            print('mkxfstests_rootfs.py: tree %d MiB, image %d MiB' %
                  (tree_bytes(root) // _MIB, size // _MIB), file=sys.stderr)
            f.truncate(size)
    subprocess.run([
        args.mke2fs, '-q', '-t', 'ext4', '-L', label, '-U', uuid, '-E',
        'hash_seed=%s,root_owner=0:0' % hash_seed, '-O', '^has_journal', '-d',
        root, '-F', image
    ], env=env, check=True)
    _sparse_copy(image, args.out)


def build(args):
    with tempfile.TemporaryDirectory() as work:
        root = os.path.join(work, 'root')
        os.mkdir(root)
        stage_debian(root, args.debian)
        stage_busybox(root, args.busybox)
        stage_xfstests(root, args.xfstests, args.helpers)
        stage_etc(root, 'dcfs-xfstests', PASSWD, '/bin/bash')
        stage_lists(root, args.list)
        stage_wrappers(root)
        _write_image(work, root, args, MOUNT_POINTS, 'dcfs-xfstests',
                     '6dcf5000-0000-4000-8000-000000000003',
                     '6dcf5000-0000-4000-8000-000000000004')


def _sparse_copy(source, dest):
    """Copies `source` to `dest`, leaving a hole for every all-zero block.

    The image is mostly free space; a plain copy would write all of it, and
    run-qemu.sh copies the image again for every test.
    """
    block = 1 << 16
    zero = bytes(block)
    with open(source, 'rb') as src, open(dest, 'wb') as dst:
        while True:
            chunk = src.read(block)
            if not chunk:
                break
            if chunk == zero[:len(chunk)]:
                dst.seek(len(chunk), os.SEEK_CUR)
            else:
                dst.write(chunk)
        dst.truncate(src.tell())


_BLOCK = 4096
_MIB = 1 << 20


def tree_bytes(root):
    """The bytes the staged tree takes in ext4: its blocks, whole.

    A regular file takes its size rounded up to whole 4096-byte blocks, a
    directory takes one block (more when its entries do not fit: counted by
    the entry names' bytes, 8 + the name per entry, rounded up), and a symlink
    longer than 59 bytes takes a block (shorter ones live in the inode).
    """
    total = 0
    for directory, dirs, files in os.walk(root):
        entries = dirs + files
        names = sum(8 + len(n.encode()) for n in entries) + 24
        total += -(-names // _BLOCK) * _BLOCK
        for name in files:
            path = os.path.join(directory, name)
            if os.path.islink(path):
                if len(os.readlink(path)) > 59:
                    total += _BLOCK
            else:
                total += -(-os.lstat(path).st_size // _BLOCK) * _BLOCK
    return total


def image_bytes(root, margin):
    """The size of the image for the staged tree: what it holds plus `margin`.

    The tree's blocks (tree_bytes), a sixteenth more for what mke2fs keeps
    besides (inode tables at the one inode per 16 KiB of mke2fs.conf's
    default, a 256-byte inode each, are a sixty-fourth; bitmaps, group
    descriptors and the reserved descriptor blocks are less than that) and
    `margin`, the room the guest needs to write into the image, rounded up to
    whole MiB. So the image follows its contents: a larger build of a helper
    program makes a larger image. mke2fs sees only the staged tree, so a
    margin too small for the guest's own files does not fail the build: it
    shows in the guest, as guest/init's install_dcfs_into failing on a cp
    ("rootfs margin too small").
    """
    base = tree_bytes(root)
    return -(-(base + base // 16 + margin) // _MIB) * _MIB


def _size(text):
    units = {'K': 1 << 10, 'M': 1 << 20, 'G': 1 << 30}
    if text[-1] in units:
        return int(text[:-1]) * units[text[-1]]
    return int(text)


# ---- The SQLite image ------------------------------------------------------
#
# See docs/plan/notes/sqlite-testfixture-design-2026-10-31.md, "The production
# path, end to end". The guest mounts the image as its root and runs SQLite's
# Tcl test scripts with `/sqlite/testfixture` natively and through dcfs while
# the working directory is the scratch directory under test. What is staged
# is in build_sqlite, the stage_* helpers it calls, and SQLITE_MOUNT_POINTS.
#
# No mount or umount wrapper: testfixture never mounts, and the guest test
# mounts and unmounts dcfs itself. The busybox umount of this image ignores -c
# and never runs umount.fuse.dcfs, so the xfstests wrapper would not wait for
# the daemon here.

# Every input path of an http_archive's file contains the repository's
# canonical name, here `+http_archive+NAME` for the MODULE.bazel
# `http_archive(name = "NAME")`; the text after the mark is the file's path
# inside the archive. Bazel's docs (https://bazel.build/external/module,
# "Repository names and strict deps") define canonical names but say their
# format is not an API; this one is what the paths show under the Bazel 9.2.0
# of this repository, so a Bazel upgrade that changes it makes _after() raise
# RootfsError here.
TCL_LIBRARY_MARK = '+http_archive+tcl/library/'
SQLITE_MARK = '+http_archive+sqlite_src/'
SQLITE_TEST_EXTS = ('.test', '.tcl', '.db', '.sql', '.in')

# Root only: the SQLite tests need no other user.
SQLITE_PASSWD = [('root', 0, 0, '/root')]

SQLITE_MOUNT_POINTS = [
    'proc', 'sys', 'dev', 'tmp', 'mnt/test', 'mnt/scratch', 'cache', 'root'
]


def stage_tcl_library(root, files):
    """Stages Tcl's script library at root/usr/lib/tcl8.6.

    That is the default library path compiled into @tcl//:tcl (-DTCL_LIBRARY
    and -DCFG_RUNTIME_SCRDIR in third_party/tcl/BUILD.tcl); the two must
    agree.

    Args:
      root: the directory the image is built from.
      files: the paths of @tcl//:library.

    Raises:
      RootfsError: a path has no TCL_LIBRARY_MARK.
    """
    for path in files:
        rel = _after(path, TCL_LIBRARY_MARK)
        _put(root, 'usr/lib/tcl8.6/' + rel, path, 0o644)


def stage_sqlite_tests(root, files):
    """Stages SQLite's test/*.{test,tcl,db,sql,in} at root/sqlite/test.

    Args:
      root: the directory the image is built from.
      files: the paths of @sqlite_src//:test_files.

    Raises:
      RootfsError: a path has no SQLITE_MARK, or no file was staged.
    """
    staged = 0
    for path in files:
        rel = _after(path, SQLITE_MARK)
        if (os.path.dirname(rel) == 'test'
                and os.path.splitext(rel)[1] in SQLITE_TEST_EXTS):
            _put(root, 'sqlite/' + rel, path, 0o644)
            staged += 1
    if staged == 0:
        raise RootfsError('no SQLite test files staged')


def build_sqlite(args):
    """Stages the SQLite image's contents and has mke2fs write the ext4 image.

    Args:
      args: the parsed command line (see the module docstring).

    Raises:
      RootfsError: an input path does not name its archive, or no test file
        was staged.
      subprocess.CalledProcessError: mke2fs failed.
      OSError: a file cannot be read or written.
    """
    with tempfile.TemporaryDirectory() as work:
        root = os.path.join(work, 'root')
        os.mkdir(root)
        stage_busybox(root, args.busybox)
        _put(root, 'sqlite/testfixture', args.testfixture, 0o755)
        stage_tcl_library(root, args.tcl_library)
        stage_sqlite_tests(root, args.tests)
        stage_etc(root, 'dcfs-sqlite', SQLITE_PASSWD)
        _write_image(work, root, args, SQLITE_MOUNT_POINTS, 'dcfs-sqlite',
                     '6dcf5000-0000-4000-8000-000000000005',
                     '6dcf5000-0000-4000-8000-000000000006')


def make_parser():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--image', choices=['xfstests', 'sqlite'],
                        default='xfstests')
    parser.add_argument('--out', required=True)
    sizes = parser.add_mutually_exclusive_group(required=True)
    sizes.add_argument('--size')
    sizes.add_argument('--margin')
    parser.add_argument('--mke2fs', required=True)
    parser.add_argument('--mke2fs-conf', required=True)
    parser.add_argument('--busybox', required=True)
    parser.add_argument('--debian')
    parser.add_argument('--xfstests', nargs='+')
    parser.add_argument('--helpers', nargs='+')
    parser.add_argument('--list', nargs='*', default=[])
    parser.add_argument('--testfixture')
    parser.add_argument('--tcl-library', nargs='+')
    parser.add_argument('--tests', nargs='+')
    return parser


def main(argv):
    parser = make_parser()
    args = parser.parse_args(argv)
    needed = {
        'xfstests': ['debian', 'xfstests', 'helpers'],
        'sqlite': ['testfixture', 'tcl_library', 'tests'],
    }[args.image]
    for name in needed:
        if getattr(args, name) is None:
            parser.error('--image %s requires --%s' %
                         (args.image, name.replace('_', '-')))
    try:
        (build_sqlite if args.image == 'sqlite' else build)(args)
    except (RootfsError, subprocess.CalledProcessError, OSError) as e:
        print('mkxfstests_rootfs.py: %s' % e, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
