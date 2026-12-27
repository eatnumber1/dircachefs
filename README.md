# dcfs: directory cache filesystem

[![CI](https://github.com/eatnumber1/dircachefs/actions/workflows/ci.yml/badge.svg?branch=main&event=push)](https://github.com/eatnumber1/dircachefs/actions/workflows/ci.yml?query=event%3Apush)
[![Nightly](https://img.shields.io/github/actions/workflow/status/eatnumber1/dircachefs/ci.yml?branch=main&event=schedule&label=nightly)](https://github.com/eatnumber1/dircachefs/actions/workflows/ci.yml?query=event%3Aschedule)
[![Mutation testing](https://github.com/eatnumber1/dircachefs/actions/workflows/mutation.yml/badge.svg)](https://github.com/eatnumber1/dircachefs/actions/workflows/mutation.yml)
![Kernel 6.12+](https://img.shields.io/badge/kernel-6.12%2B-informational)
![C++20](https://img.shields.io/badge/C%2B%2B-20-informational)
[![PolyForm Noncommercial](https://img.shields.io/badge/license-PolyForm%20Noncommercial%201.0.0-informational)](LICENSE)
[![Coverage](https://img.shields.io/endpoint?url=https://raw.githubusercontent.com/eatnumber1/dircachefs/badges/coverage.json)](docs/running-tests.md#coverage)
[![Reproducible](https://img.shields.io/endpoint?url=https://raw.githubusercontent.com/eatnumber1/dircachefs/badges/reproducible.json)](docs/running-tests.md#reproducible-build)
[![Mutation score](https://img.shields.io/endpoint?url=https://raw.githubusercontent.com/eatnumber1/dircachefs/badges/mutation.json)](https://github.com/eatnumber1/dircachefs/actions/workflows/mutation.yml)

dcfs is a FUSE filesystem that mirrors one backing directory tree and
answers every metadata operation from a persistent SQLite cache, so that
the disks holding the tree only have to spin up when someone reads or
writes file contents.

The intended setup is a large tree on spinning disks that are allowed to
spin down, with the cache database on an SSD. Once a directory has been
listed through dcfs, `lookup`, `getattr`, `readdir`, `readlink`,
`getxattr`, `listxattr`, `access` and so on are served from the database
without touching the backing disks. File contents are not cached: reads
and writes go from the kernel straight to the backing file through FUSE
passthrough, at native speed and without copying through the daemon.

dcfs is a write-through cache and nothing more. The backing filesystem is
the only authority: every change made through dcfs reaches the backing
filesystem before the cache records it, and deleting the cache database at
any time (even mid-operation or after a crash) never loses or corrupts
data. The cost of losing the database is a cold cache and stale NFS
handles.

dcfs is designed to be exported over NFS. Its file handles stay valid
across daemon restarts, and a handle that can no longer be honoured fails
with `ESTALE` rather than resolving to the wrong file.

## Status

dcfs 0.3.0 was released on 2026-12-25. It does what it was planned to do:
metadata from the cache, write-through for every change, recovery after a crash
or a power loss, each caller's own credentials, and NFS export. It serves one
request at a time.

ext4, xfs and btrfs are supported and tested. A source that is itself an NFS
mount, and ZFS, are not supported.

The repository carries forward the history of a 2023 experiment called
"dfs" (a ublk block device); "dcfs" is the current project.

## Limitations

These decide whether dcfs suits you.
[All limitations](docs/limitations.md) are on a page of their own.

- **Every change to the tree must go through dcfs.** It does not look for
  changes made behind it, and may go on serving what it cached
  ([exclusive access](docs/limitations.md#access-that-does-not-go-through-dcfs)).
- **Unmounting makes nothing durable.** Run `sync` to be sure
  ([making a mount durable](docs/manual.md#making-a-dcfs-mount-durable)).
- **One request at a time.** One that waits for a disk to spin up holds up the
  others.
- **On ext4, writes go past quota limits** and may use the blocks reserved for
  root
  ([permissions and quotas](docs/limitations.md#permissions-quotas-and-special-bits)).
- **NFS clients lose their handles when the cache is deleted**, and see writes
  through a shared `mmap` late ([NFS clients](docs/limitations.md#nfs-clients)).
- **An NFS mount as the source is not supported yet.** What it will require,
  and how it will differ, is in the manual
  ([running under systemd](docs/manual.md#running-under-systemd)).

## Requirements

- Linux 6.12 or later, with `CONFIG_FUSE_PASSTHROUGH` and
  `CONFIG_PERF_EVENTS`.
- glibc 2.38 or later on the host that runs dcfs.
- Root with every capability. There is no unprivileged mode.
- A source on ext4, xfs or btrfs.
- A cache database on a local xfs, btrfs or ext4 (with a journal, and not
  mounted `data=writeback`), best on an SSD.

The manual has [the details and the reasons](docs/manual.md#requirements).

## Building and installing

With [bazelisk](https://github.com/bazelbuild/bazelisk) installed:

```bash
bazel build //dcfs:main //man:dcfs.8
sudo install -m 0755 bazel-bin/dcfs/main /usr/local/bin/dcfs
sudo install -D -m 0644 bazel-bin/man/dcfs.8 /usr/local/share/man/man8/dcfs.8
for helper in mount.dcfs mount.fuse.dcfs umount.fuse.dcfs fsck.dcfs; do
  sudo ln -s /usr/local/bin/dcfs "/sbin/$helper"
done
```

Bazel fetches the compiler and every library. The few host packages it needs
are in [Host requirements](docs/contributing.md#host-requirements). The manual
says [what each link is for](docs/manual.md#installing), and when to add
`umount.fuse`.

## Usage

```bash
sudo mkdir -p /var/lib/dcfs /mnt/media
sudo mount -t dcfs -o cache_db=/var/lib/dcfs/media.db \
    /srv/media /mnt/media
```

The first listing of each directory reads the backing disk; later ones do not.
To fill the whole cache at once, run:

```bash
sudo find /mnt/media -xdev \
    -exec getfattr -h -d -m - --absolute-names {} + > /dev/null
```

It asks for the attributes and the extended attributes (ACLs among them) of
every file, and the listings that it makes bring in the names and the symlink
targets. It reads no file contents, but it keeps the backing disks busy until it
ends. `getfattr` is in the package `attr` of most distributions, and `-xdev`
leaves out what is mounted below the dcfs mount.

A `find` that only lists is not always enough. After an update from 0.3.0 dcfs
[reads the attributes and extended attributes again](docs/manual.md#upgrading-dcfs)
when they are next used, and a listing does not use the extended ones, so run
the command again then. The flags that `lsattr` shows are never cached.

[The manual](docs/manual.md) has the options, the `/etc/fstab` lines, the NFS
export, shutdown and recovery, upgrades and the log messages. `man 8 dcfs` is
the same text.

## How it works

One module makes every system call on the backing filesystem, and another keeps
the cache in SQLite. Each cached fact is present, absent or unknown. A change
marks what it touches as unknown and makes that durable, then does the work on
the backing filesystem, then records the result, so a crash leaves at worst
unknown entries that dcfs reads again. Objects are found by file handle and not
by path, so dcfs can be mounted over its own source.
[`docs/design.md`](docs/design.md) has the design in depth.

## Testing

Supported file systems: ext4, xfs, btrfs.

Every test of dcfs runs as root in a QEMU guest, through Bazel
(`bazel test //...`).
[`docs/running-tests.md`](docs/running-tests.md) says how to set up and run
them, [`docs/ci.md`](docs/ci.md) what CI runs, and
[`docs/testing.md`](docs/testing.md) what the tests establish.

## Further reading

- [`docs/manual.md`](docs/manual.md): running dcfs; with
  [`docs/limitations.md`](docs/limitations.md) the source of dcfs(8).
- [`docs/nfs-source.md`](docs/nfs-source.md): what NFS as a source, which is
  not supported yet, will need.
- [`docs/design.md`](docs/design.md): the detailed design.
- [`docs/runbook-file-server.md`](docs/runbook-file-server.md): installing
  and running dcfs on russ's btrfs file server, from install to recovery.
- [`docs/contributing.md`](docs/contributing.md): setting up to
  contribute (prerequisites, lanes, local files, Claude Code trust).
- [`docs/maintainability.md`](docs/maintainability.md): how style and code
  quality are enforced, and what is not yet.
- [`docs/conformance.md`](docs/conformance.md): pjdfstest results.
- [`docs/style.md`](docs/style.md): the code style, and
  [`docs/coverage.md`](docs/coverage.md): the gaps in coverage that cannot be
  covered, each with its reason.
- [`docs/testing.md`](docs/testing.md): how dcfs's correctness is
  established (every test and verification regime, and what is not covered).
- [`docs/explainers/keeping-the-disk-asleep.md`](docs/explainers/keeping-the-disk-asleep.md):
  a plain-language account of one design question (a file's access time
  waking a sleeping disk), worked through with formal models, measurements
  and explicit decisions, each design modelled before its code. It is an
  example of how dcfs is designed: carefully and deliberately, not by
  accepting quick AI output.
- [`test/qemu/README.md`](test/qemu/README.md): the QEMU test
  infrastructure.
- Background: https://russ.har.mn/blog/2026-04-09/fuse-loopback-is-incomplete

## License

dcfs's own code is under the PolyForm Noncommercial License 1.0.0
([`LICENSE`](LICENSE)): free for noncommercial use. Commercial use needs a
separate license; contact Russell Harmon <russ@har.mn>. Third-party code keeps
its own license (docs/licenses.md). dcfs links
third-party libraries (Abseil, SQLite, the C++ runtime; glibc is the host's,
linked dynamically), none of them LGPL but glibc; what
each one is, under which licence, and what shipping a binary would oblige is
in [`docs/licenses.md`](docs/licenses.md).
