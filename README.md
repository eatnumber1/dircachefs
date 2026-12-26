# dcfs: directory cache filesystem

[![CI](https://github.com/eatnumber1/dircachefs/actions/workflows/ci.yml/badge.svg?branch=main&event=push)](https://github.com/eatnumber1/dircachefs/actions/workflows/ci.yml?query=event%3Apush)
[![Nightly](https://img.shields.io/github/actions/workflow/status/eatnumber1/dircachefs/ci.yml?branch=main&event=schedule&label=nightly)](https://github.com/eatnumber1/dircachefs/actions/workflows/ci.yml?query=event%3Aschedule)
[![Mutation testing](https://github.com/eatnumber1/dircachefs/actions/workflows/mutation.yml/badge.svg)](https://github.com/eatnumber1/dircachefs/actions/workflows/mutation.yml)
![Kernel 6.12+](https://img.shields.io/badge/kernel-6.12%2B-informational)
![C++20](https://img.shields.io/badge/C%2B%2B-20-informational)
[![PolyForm Noncommercial](https://img.shields.io/badge/license-PolyForm%20Noncommercial%201.0.0-informational)](LICENSE)
[![Coverage](https://img.shields.io/endpoint?url=https://raw.githubusercontent.com/eatnumber1/dircachefs/badges/coverage.json)](#coverage)
[![Reproducible](https://img.shields.io/endpoint?url=https://raw.githubusercontent.com/eatnumber1/dircachefs/badges/reproducible.json)](#reproducible-build)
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

Contents:

- [Status](#status)
- [Requirements](#requirements)
- [Building](#building)
- [Usage](#usage)
- [Operations](#operations)
- [Testing](#testing)
- [Design overview](#design-overview)
- [Limitations](#limitations)
- [Further reading](#further-reading)
- [License](#license)

## Status

Pre-release (October 2026). The single-threaded daemon is complete for its
planned scope: read-only operations from the cache, write-through for every
mutation, crash and power-loss recovery, caller credentials, and NFS
export. The full test suite passes against a stock kernel, including
pjdfstest with zero dcfs-specific failures against
ext4. It has not yet seen production use.

The repository carries forward the history of a 2023 experiment called
"dfs" (a ublk block device); "dcfs" is the current project.

## Requirements

- **Root.** dcfs reopens cached objects with `open_by_handle_at(2)`
  (`CAP_DAC_READ_SEARCH`), mounts FUSE and registers passthrough files
  (`CAP_SYS_ADMIN`), and switches to each caller's filesystem credentials.
  There is no unprivileged mode: `mount.dcfs` refuses to run as another user
  and says why (see [Responsibilities](#responsibilities-of-the-administrator)),
  and refuses to run as the root of a user namespace other than the
  host's, whose capabilities do not count where the kernel asks for them.
  It also refuses to run as a root without every capability in its
  effective and permitted sets (a container's default set, or a bounding
  set something dropped from), and names each one missing: dcfs uses
  `CAP_FSETID`, `CAP_SYS_PTRACE` and others itself, and a backing call it
  makes for a caller carries the caller's own capabilities, which only a
  daemon holding them can give it (`docs/design.md`, "Caller
  credentials").
- **Linux 6.12 or later** (russ, 2026-10-18: the minimum is 6.12 LTS). The
  kernel facts dcfs needs, `FS_IOC_GETFSUUID` (filesystem identity) and FUSE
  passthrough (`CONFIG_FUSE_PASSTHROUGH`), came in v6.9 and in no earlier
  release (`include/uapi/linux/fs.h` and `fs/fuse/passthrough.c` at the Linux
  v6.8 and v6.9 tags). The tests run on our own builds of kernel.org's 6.12
  and 6.18, and the newest stable release for the kernel facts
  (`KERNELS` in `test/env/kernel.bzl`; `third_party/linux/README.md`); every
  kernel between two tested ones is assumed to work (`docs/design.md`, "Test
  against the minimum supported kernel"). dcfs does not compare the release
  at start: a kernel without `FUSE_CAP_HANDLE_KILLPRIV_V2` is refused (see
  "Limitations"), and `dcfs/backing_filesystem.h` reads the release only to
  know whether a stopped ext4 or xfs fails a `syncfs`. dcfs
  declares its backing's own stack depth to the kernel, worked out at
  startup (no setting): over ext4, xfs or btrfs it is itself at depth 1,
  so overlayfs (Docker's overlay storage, for one) can use a directory of
  dcfs as a layer. The kernel refuses passthrough for a backing whose depth
  is too high (a backing on overlayfs on another overlayfs:
  `fs/fuse/backing.c`, `fs/fuse/inode.c`, Linux v7.3-rc7), and dcfs then
  serves that file's reads and writes itself, as it does on a kernel that
  never grants passthrough; then nothing can stack on dcfs either
  (`docs/design.md`, "The stack depth dcfs declares").
  Optional: `CONFIG_CROSS_MEMORY_ATTACH` (`process_vm_readv(2)`), needed
  only to forward `FS_IOC_SHUTDOWN` (dcfs reads the caller's flag with
  it). Without it a privileged caller's `FS_IOC_SHUTDOWN` is answered
  `ENOTTY` and nothing else changes (`docs/design.md`, "Stopping the
  backing filesystem"). Yama's `ptrace_scope` 3, or another security
  module, can refuse even root's `process_vm_readv`; a privileged caller
  then gets `EPERM`.
  In a container, the seccomp filter must allow `fchmodat2(2)` (Linux 6.6),
  as Docker's current default does: with one that does not know the call,
  every `chmod` through dcfs fails, with `ENOSYS` or `EPERM`.
- **fusectl, which dcfs mounts for itself.** At its start dcfs mounts the
  FUSE control filesystem detached (`fsopen`, `fsconfig`, `fsmount`: no
  mount point, in no mount table) and holds it for its whole run; through
  it the start tells whether the dead mount of an earlier run still has
  its FUSE connection (row F1630). Whether `/sys/fs/fuse/connections` is
  mounted does not matter. fusectl comes with `CONFIG_FUSE_FS` (the fuse
  module registers it) and needs `CAP_SYS_ADMIN`; if the mount fails, dcfs
  does not start, and says which call failed and why
  (`dcfs/fusectl.h`; `kernel_facts_fusectl_test`).
- **A backing filesystem that supports file handles
  (`name_to_handle_at`) and a stable filesystem identity.** ext4, xfs and
  btrfs are all tested (step 5.2: every e2e test runs on all three). ext4
  and xfs report that identity through `FS_IOC_GETFSUUID` directly; btrfs
  does not answer `FS_IOC_GETFSUUID` (it sets `sb->s_uuid`,
  `fs/btrfs/disk-io.c:3557`, but never `sb->s_uuid_len`, and the generic ioctl
  returns `ENOTTY` when that is 0, `fs/ioctl.c:460`; Linux v7.3-rc7), so dcfs
  falls back to
  `BTRFS_IOC_FS_INFO`'s `fsid` field there instead -- the same UUID
  `btrfs filesystem show`/`blkid` report, reached through a btrfs-specific
  ioctl rather than the generic one. ZFS is not supported until OpenZFS
  implements `FS_IOC_GETFSUUID`; dcfs refuses to start on it.
- **A cache filesystem that keeps the cache database's crash contract**
  (the filesystem that holds `dcfs.cache_db`, not the backing pool). The
  cache's recovery after a power loss rests on what its filesystem does
  with the WAL SQLite keeps (`formal/cachefs_wal.tla`, `CrashSound`; "The
  cache filesystem's WAL" in `formal/README.md`). The model holds on
  **xfs**, on **btrfs** (copy-on-write, and NOCOW or `nodatacow` too: such
  a file is written in place, as on xfs, and its size becomes durable only
  after its data, `btrfs_finish_one_ordered`) and on **ext4 with a journal
  that orders data before metadata** (`data=ordered`, the default, or
  `data=journal`). It does not hold on **ext4 mounted `data=writeback`** or
  **without a journal**: a size can become durable before its data, a block
  shows what it held before, and a commit a crash had lost can come back
  (`formal/limitations/cachefs_wal_ext4_writeback.cfg` and
  `cachefs_wal_ext4_nojournal.cfg`). Nothing else is modelled. A **tmpfs**
  cache cannot outlive a crash, so dcfs starts cold and says nothing. At
  every start dcfs reads the filesystem type of the cache database
  (`fstatfs`) and, on ext4, its data mode (the `options` file of its device
  under `/proc/fs/ext4`, which lists the defaults too; the device's name
  comes from `/sys/dev/block`), from the cache disk's metadata alone, never
  the backing pool. It does not refuse to start outside the contract: it
  logs one WARNING (see "What the log messages mean") and serves, and a
  power loss can then leave a torn or stale cache database that dcfs
  serves wrongly (`cache_fs_regime_test`; russ, 2026-12-16, row F1564: "Warn
  and start", and 2026-12-17: "Warn, except tmpfs"). A cache on another
  dcfs mount, which is FUSE, warns and runs (`ACacheOnAnotherDcfsWarnsAndRuns`).
- **To build:** Bazel through
  [bazelisk](https://github.com/bazelbuild/bazelisk) (the repository pins
  Bazel 9.2.0 in `.bazelversion`). Every library dependency (Abseil,
  SQLite) is fetched and built by Bazel; dcfs makes its own FUSE mount, so
  no libfuse is needed, at build or run time. Nor is a host compiler,
  linker, or C library header or static library: the compiler is LLVM's
  release and the glibc and kernel headers are a pinned Debian sysroot
  (`third_party/llvm/README.md`).
- **To test:** KVM (optional, but tests are 2-9x slower under TCG), network
  access once per pin, and the host tools below. QEMU, its qboot firmware,
  the guest's busybox and the mkfs tools (`mke2fs`, `mkfs.xfs`,
  `mkfs.btrfs`) are all pinned and built by Bazel, not installed on the
  host. See [Testing](#testing).

### Host requirements

Bazel builds everything else, but a few build and test steps still use the
host's tools. This is the complete list, kept honest by running the whole
suite in a fresh GitHub-runner-like container (`act`, see
[CI](#continuous-integration)); `.github/ci/prepare.sh` installs these
packages on a CI runner, and `cpio` besides, which nothing uses any more
(`test/qemu/scripts/mkinitramfs.sh` packs with busybox's own).

| Package (Debian/Ubuntu) | Used by | Why it is not hermetic yet |
|---|---|---|
| `libc6` 2.36 or newer, `bash`, `coreutils` (`mktemp`, `realpath`, `rm`) | running the pinned clang, lld and llvm-nm (their ELF interpreter is the host's), and the toolchain's `cc_wrapper.sh` | the release's binaries are glibc programs and Bazel's own actions run on the host's shell and libc; everything else they need (libstdc++, libgcc_s, zlib, libxml2, ICU, liblzma; the glibc headers and static libraries and the Linux UAPI headers the targets build against) is pinned and fetched by Bazel (`third_party/llvm/README.md`, step 7.1b) |
| `python3` | the `osv` CI job's SBOM generator (`.github/ci/osv.sh`); Bazel's own Python is hermetic | universal on build hosts |
| `coreutils` (`truncate`), `curl`, `xz-utils`, `git` | scratch-disk images, fetching, archives | universal on build hosts |

## Building

After a fresh clone, run `bazel run //tools:install_hooks` to enable the
commit-message checks in that checkout (`docs/contributing.md`, "Lanes").

```
bazel build //...                 # everything, including the test binaries
bazel build //dcfs:main           # the daemon
```

The daemon is `bazel-bin/dcfs/main`: glibc linked dynamically, everything
else (libc++, Abseil, SQLite) static. It runs on a host with
**Linux 6.12 or later** and **glibc 2.38 or later** (`kGlibcFloor` in
`tools/shipped_glibc_test.cc`, which measures the binary's highest required
`GLIBC_` symbol version and its dynamic dependencies: glibc's `libc.so.6`,
`libm.so.6` and the loader, nothing else). A host with an older glibc, or
without glibc (Alpine and other musl systems), cannot run it. The fully
static `//dcfs:main_static` is for the test initramfs only, not for
installing.

```
sudo install -m 0755 bazel-bin/dcfs/main /usr/local/bin/dcfs
sudo ln -s /usr/local/bin/dcfs /sbin/mount.dcfs    # mount -t dcfs runs this
sudo ln -s /usr/local/bin/dcfs /sbin/mount.fuse.dcfs    # and this, on a remount
sudo ln -s /usr/local/bin/dcfs /sbin/umount.fuse.dcfs   # systemd's unmounts run this: it waits for the daemon
sudo ln -s /usr/local/bin/dcfs /sbin/fsck.dcfs     # fsck on a dcfs line runs this
sudo ln -s /usr/local/bin/dcfs /sbin/umount.fuse    # optional: a plain `umount PATH` waits too (below)
```

The kernel does not wait for the daemon of a plain FUSE mount, so `umount`
would return while the daemon is still closing its cache database. The unmount
helper makes "unmounted" mean "stopped", which `systemctl restart`,
`umount X && mount X` and a reboot depend on: dcfs's binary installed under
the helper's name runs `umount -i` (same flags, same messages, same exit
status) and, for a
dcfs mount whose last mount that unmount removed, then waits, with no timeout,
until the daemon has exited: it waits for the lock the daemon holds on its lock
file in `/run/dcfs` until the kernel tears it down (russ, 2026-12-12: "Change
the main path to the simpler flock version"). A daemon that stops in order lets
go of its cache database before that, so the next start finds it free; for a
killed daemon the database may still be locked for an instant after (see
[Limitations](#limitations)). For a mount that is not dcfs's it does nothing
more. Like `umount(8)`, it writes nothing on success; `umount -v` makes it say,
with the prefix `umount.fuse.dcfs:`, which mount it unmounts and that it waits
for its daemon to exit.

`umount(8)` looks for `umount.<type>`, and which type it uses depends on how
it found the mount. When the mount is looked up in `/proc/self/mountinfo`
(`umount -c`, which systemd runs, or a path that is in `/etc/fstab`) the type is
`fuse.dcfs` and it runs `umount.fuse.dcfs`, which only dcfs's mounts use. A
plain `umount PATH` asks `statfs(2)`, which has no subtype, so it looks for
`umount.fuse`, which would run for every FUSE mount on the machine, dcfs's or
not (it behaves as `umount -i` for the others, and nothing more). That is why
`umount.fuse` is the administrator's choice: install it for plain `umount` to
wait; if the machine has a `umount.fuse` of its own, do not, and dcfs works
without it (systemd's stops wait; see [Limitations](#limitations) for what
does not).

`bazel build //...` works without the test kernel: until it is built, the
kernel is a placeholder that makes any test fail fast with a pointer to
the build script.

The `dcfs(8)` man page is generated from this README: `bazel build
//man:dcfs.8` produces `bazel-bin/man/dcfs.8`; copy it to
`/usr/local/share/man/man8/`.

Format changes with `bazel run //tools:format` (the pinned clang-format)
before sending them; `bazel test --config=fast //tools:format_test` fails on
an unformatted file. To make `git blame` skip the one-time reformat
(7.6a), run `git config blame.ignoreRevsFile .git-blame-ignore-revs`.

## Usage

```
mount.dcfs SOURCE MOUNTPOINT [-sfnv] [-N ns] -o OPTIONS
```

dcfs is the `mount.dcfs` mount helper (the dcfs binary installed under that
name: it dispatches on its own name, and run as `dcfs` it only has `--help`
and `--version`): `mount(8)` runs it for a mount of type `dcfs`, as in
`mount -t dcfs -o dcfs.cache_db=/var/lib/dcfs/media.db
/srv/media /mnt/media`. SOURCE is the directory to cache (a directory: a
file is refused), as `mount` would take it; MOUNTPOINT is where dcfs appears.
`mount.dcfs -V` prints the version. `-f` checks the
options and mounts nothing; `-s`, `-n` and `-v` are accepted and ignored; `-N` is
not supported.

`mount.dcfs` returns once dcfs answers the kernel's first request (it is
serving) or with the failure's message on its standard error and a non-zero
exit status, in `mount(8)`'s terms: 1 for a usage mistake or a refusal to run
(an unknown option, not root), and 32 for a start that failed. A daemon
that stops serving for a failure (a refused FUSE_INIT, a failed read of
`/dev/fuse`, a failed fsync of the cache's WAL, which discards the cache)
also exits with 32. Relative paths (SOURCE,
MOUNTPOINT, `dcfs.cache_db`) are resolved against the working directory at
that moment. It must run as root: FUSE passthrough needs `CAP_SYS_ADMIN`, `open_by_handle_at` needs
`CAP_DAC_READ_SEARCH`, and acting with each caller's credentials needs
`setfsuid`, `setfsgid` and `setgroups`; so fstab's `user` option cannot work.

A daemonized dcfs (the default) logs to syslog; see [Logging](#logging). With
`dcfs.foreground` dcfs stays in the foreground and logs to standard error
only. A comma ends an option, so the value of `dcfs.vmodule` cannot contain
one. `mount.dcfs` is also installed as `mount.fuse.dcfs`, the name
`mount(8)` looks for when it remounts a mount of type `fuse.dcfs`.

To fill the cache up front, for example after the first mount or before you
rely on the disks staying spun down, run `find /mnt/media -xdev > /dev/null`
(`-xdev` keeps it from descending into other filesystems mounted below). One
walk lists every directory to its end, so every listing becomes complete and
later lookups, including of missing names, are answered without the backing.
It spins the disks up once, and it also warms the kernel's caches.

### Options

Options prefixed `dcfs.` configure dcfs (`dcfs.ro` makes the dcfs mount
read-only). An unknown `dcfs.` option is an error. Native options are
refused: dcfs makes no underlying mount to give them to. The exceptions are
mount(8)'s generic flags, which make the dcfs mount stricter than the backing
mount (russ, 2026-12-21: "the mount helper may apply mount's generic flags to
make our mount stricter, yes."): `nosuid`, `nodev` and `noexec` are set on
the dcfs mount if the backing mount has them or the line asks for them, and
`ro` is `dcfs.ro`. A `suid`, `dev` or `exec` where the backing mount has the
opposite is refused by name: the dcfs mount is never looser than the backing.
A remount changes only the dcfs mount's read-only state and ignores them.

| Option | Default | Meaning |
|---|---|---|
| `dcfs.cache_db` | (required) | The SQLite cache database. Created if missing, mode 0600 (its `-wal`/`-shm` files inherit that mode too), since it holds metadata as sensitive as the source's: every cached name, attribute, xattr and symlink target, including those of directories a reader cannot list. Its directory is created mode 0700 if missing; an existing one that is group- or world-accessible logs a warning but does not stop dcfs from starting. dcfs refuses to start if the database is a symlink or not a regular file, or if it (or an existing `-wal`/`-shm`) grants more access than the source's root directory does (owner not root or that directory's owner; group or other read/write that directory does not grant); the error names both sets of permissions. A database that passes but is looser than 0600 is tightened to 0600 with a warning. Put it on an SSD, not on the backing disks, on a local filesystem: dcfs refuses to start if SQLite cannot use WAL mode there. |
| `dcfs.cache_dir` | (not yet) | Refused for now: a directory of cache databases named after the instance identity arrives with plan step 15.3; name the database with `dcfs.cache_db`. |
| `dcfs.ro` | off | Mount dcfs read-only. `mount -o remount,dcfs.ro` toggles it, and `-o remount` alone makes it read-write again, without touching the underlying mount. |
| `dcfs.foreground` | off | Stay in the foreground (debugging, tests). |
| `dcfs.mountpoints` | (none) | A name of SOURCE's root (no `/`) where a mount, such as a bind of the raw directory, is expected; give the option once per name. dcfs serves it as an empty directory of its own, refuses changes at or below it with `EROFS`, never caches what is below it, and forgets what it had cached there at each start. Each must be a directory on the backing at the start. See "Binding a raw directory over its name". |
| `dcfs.context` | (none) | The SELinux label of the dcfs mount, the kernel's `context=` (russ, 2026-12-21: "Ok to context= as the one approved setting, and refusing the other three."); dcfs quotes it for the kernel, so a label with the commas of an MLS range works if its value is in double quotes right after the `=` (`dcfs.context="system_u:object_r:t:s0:c1,c2"`; mount(8) hands such an option to the helper whole), and a quote that opens a value and is never closed is refused when the helper is run directly; mount(8) itself drops that option and the rest of the line before dcfs runs, without a word, and dcfs cannot see it. Accepted only where SELinux is an active security module: where `/sys/kernel/security/lsm` is readable and does not list it, the mount is refused with that reason; where it cannot be read, the mount is tried, and a failure says SELinux could not be confirmed. A label cannot be changed by a remount (the kernel refuses a different one), so a remount ignores `dcfs.context` with the warning below, and it takes effect only at a first mount. |

**`allow_other` is always on** (step 15.8). dcfs passes `allow_other` and
`default_permissions` to the kernel itself. FUSE's default, that only the
mounter reaches the mount, guards against an unprivileged daemon serving
fabricated data to other users; dcfs runs as root and the kernel enforces the
mode bits of every access (`default_permissions`), so the option only decides
whether users other than root, and nfsd, can reach the mount at all, and a
root-only mount is a root-only mode on the directory. `dcfs.allow_other`, and
a bare `allow_other` in a dcfs line, are refused with exit status 1 and a
message saying so: a line that still names it is out of date, and the error
makes you notice.

The FUSE mount's source, as `mount`, `df` and `findmnt` show it, is SOURCE as
`mount.dcfs` receives it, and its type is `fuse.dcfs`. That is SOURCE as
written (`/srv/media`, `/srv/raw/media`).

### Flags

dcfs has no flags of its own; `dcfs --version` prints the version. A
logging flag (below) is set as the option `dcfs.<flag>`, e.g.
`dcfs.stderrthreshold=0`.

How long the kernel may cache what dcfs tells it has no flag: names,
missing names and attributes never expire. Every change goes through dcfs
(exclusive access, see Limitations), and dcfs drops what a change makes
stale from the kernel's caches before it replies. While a file is open for
writing, and after that until the kernel forgets it (a shared mapping may
outlive the open), its attributes are returned with a timeout of 0, so
each stat asks dcfs.

When dcfs makes what it changed and cached durable has no flag: it follows
the kernel's own writeback (`/proc/sys/vm`), so that it spins a disk up no
sooner than the kernel would to write the same changes back by itself.

- **The periodic sync point.** 10 seconds after the kernel itself should have
  written a change back (`vm.dirty_expire_centisecs` and one
  `vm.dirty_writeback_centisecs` after it: 45 s after the change by default)
  a timer has dcfs make sure of it: the disk is awake then, for the kernel's
  own write. A request that comes in between, a
  `vm.dirty_writeback_centisecs` or more after the last sync point, does the
  same for what is old enough. With no change there is no timer. dcfs asks
  for each filesystem's cheapest proof that the changed files, names and
  attributes are on the disk: an `fsync` of each on xfs and on a type it does
  not know, one commit of the whole filesystem on ext4 and btrfs, with an
  `fsync` of each file that was written on btrfs; on ext4 that commit counts
  only once dcfs's next change has shown that the journal still works. What is
  proved leaves the dirty set. Then, if anything was cached since the cache
  was last made durable, comes an fsync of the cache database's WAL, which
  makes it durable (such an fsync that fails, an I/O error of the cache disk,
  ends dcfs with its cache discarded; see "What the log messages mean"). An
  entry whose only change is an access time waits for
  `vm.dirtytime_expire_seconds` (12 hours by default) instead if the backing
  is mounted `lazytime`, or its mount flags cannot be read. dcfs does this a
  file or directory at a time and serves requests in between.
- **`vm.dirty_writeback_centisecs = 0`** turns the kernel's periodic
  writeback off, and dcfs's periodic sync point with it: a sync point then
  runs only at a request that finds a dirty entry past its expiry (and at
  most once an expiry; after one that failed, not
  again until a new change), so what was only cached waits for the next
  `fsync`, change or clean shutdown to become durable in the cache
  database (a shutdown makes nothing durable on the backing filesystem).
- **A change of the three** (`sysctl -w`) takes effect at dcfs's next
  request: dcfs reads them at its start and watches each file for a write
  (inotify), which it reads before it serves the next request. A change
  made through another mount of proc is not seen (see Limitations).
- An `fsync` through dcfs is no sync point and does not move the next one.

dcfs uses Abseil logging, so Abseil's logging flags work too, as options with
Abseil's semantics:

- `dcfs.stderrthreshold` (default `WARNING`): Log lines at this level or above go to standard error (in a daemon: to syslog). `dcfs.stderrthreshold=0` (or `INFO`) adds the lifecycle lines: start with the source, cache and mount point, the recovery summary, each sync point with the rows it cleared and its duration, shutdown clean or unclean and why, and the first backing access after an idle period. `ERROR` hides warnings. (dcfs's default is `WARNING` where Abseil's is `ERROR`.)
- `dcfs.minloglevel` (default `0`): Lines below this level (0 INFO, 1 WARNING, 2 ERROR, 3 FATAL) are dropped everywhere, whatever the threshold.
- `dcfs.v` (default `0`): Enables verbose lines up to this level: `1` is one line per request that reached the backing filesystem, and why (and, on a cold listing, each subvolume below SOURCE that dcfs serves as an empty stub directory: see Limitations); `2` is every request with its reply; `3` adds the SQL statements. Verbose lines are INFO lines: also pass `dcfs.stderrthreshold=0`.
- `dcfs.vmodule` (default (empty)): Per source file verbosity, e.g. `dcfs.vmodule=backing=2`, overriding `dcfs.v` for those files.

At the default level the daemon only logs warnings and errors: errors are
what dcfs itself failed at (a request that failed inside dcfs, such as its
cache database or running out of descriptors, a backing change it could not
record, a refused start, a failed recovery probe; an errno answer such as
`ENOENT`, `ESTALE` or `EINTR` is not logged); warnings are what it noticed or survived (out-of-band changes,
recovery after an unclean shutdown, a loose cache mode).

The dcfs mount has the backing mount's `nosuid`, `nodev` and `noexec`, as
they are when dcfs starts: set when the backing mount has them, absent when it
has not (russ, 2026-12-21: "yes we should mirror the backing's no-suid
no-dev and no-exec"). A backing mounted without `nosuid` and `nodev` gives a
dcfs mount on which setuid binaries and device nodes work, as they do on the
backing; before, dcfs always mounted `nosuid,nodev`. `nosuid` also disables
file capabilities (the kernel does not honour a `security.capability` at
exec on a `nosuid` mount, security/commoncap.c), so over a backing mounted
without `nosuid` the dcfs mount honours set-id bits, device nodes and file
capabilities, as the backing does. To make them stricter, ask for them on the
dcfs line (`nosuid`, `nodev`, `noexec`, see Options) or mount the backing
stricter (a later bind remount of it is not seen: stop dcfs and start it
again).

### Example

```
sudo mkdir -p /var/lib/dcfs /mnt/media
sudo mount -t dcfs -o dcfs.cache_db=/var/lib/dcfs/media.db \
    /srv/media /mnt/media
```

(Where `mount` does not run mount helpers, run `mount.dcfs` itself with the
same arguments, e.g. `sudo mount.dcfs -o ... /srv/media /mnt/media`.)

The first lookup or listing in each directory reads the whole directory from
the backing disk and records everything about its entries (attributes, file handle, symlink
target, xattrs). After that, `find /mnt/media -ls` or `ls -lR` reads
nothing from the backing disk, also after dcfs is restarted. Opening a
file for reading or writing does spin the disk up.

### Remounting

`mount -o remount,ro /data` (or `remount,dcfs.ro`) makes the dcfs mount
read-only, and `remount,rw` or a remount with neither makes it read-write
again; of `ro`, `rw` and `dcfs.ro` the last one named wins. Through
mount(8), which merges the matching fstab line after the options you gave,
an fstab `dcfs.ro` therefore wins over `remount,rw` (it exits 0 and the mount
stays read-only): use `remount,dcfs.ro=false` to make it writable. A
remount never changes the underlying filesystem's options and does not
restart or reconfigure the daemon, so it keeps the mount's `nosuid`,
`nodev`, `noexec`, `noatime` and `nodiratime` as they are and ignores the
rest.

A remount that makes a read-write dcfs mount read-only also makes
everything written through it durable on the backing filesystems, as a
read-only remount of ext4, xfs or btrfs does for itself (row F1643): once the
kernel has made the mount read-only, so that no file of it can be opened
for writing, the helper asks the daemon for a sync point (`DCFS_IOC_SYNC`,
below), which runs `syncfs` on every backing filesystem
and makes the cache durable. What was written before the remount
returned is then durable; a writable shared mapping whose descriptor was
closed can still write afterwards, as it can after an unmount (see the
shared writable `mmap` limitation). It costs what a sync point costs: it
spins the backing disks up if anything is unwritten. If the sync point
fails, the remount fails, exits non-zero with the reason, and nothing is
known durable: over a read-only backing (`EROFS`: the administrator's
remount of it, or an error) the mount is left read-only, as nothing could
make it durable; on any other failure the helper puts the mount back as it
was (the superblock read-write, the mount read-only by itself if it was),
and if that fails too, it says which step failed and the mount stays
read-only. When the failure was the cache's own disk, which ends dcfs's
run, the helper says the daemon has ended: unmount the mount.
Unlike a native btrfs, whose remount ignores a sync that fails
(`btrfs_reconfigure`), dcfs fails the remount over btrfs too: the caller
learns that what it relies on did not happen. A file open for writing makes
the remount fail with `EBUSY` before anything is synced, as natively. A
remount back to read-write, or one of a mount already read-only, syncs
nothing. A dead mount (its daemon gone) cannot be made
durable, so its read-only remount fails at once and changes nothing
(`Transport endpoint is not connected`): unmount it instead. The sync needs
the helper: a remount made by `mount(2)` itself (a program's own call, or
`mount -i`) reaches no helper and syncs nothing below dcfs (see
"Limitations").

- Native options in a remount (`noatime`, `vers=4.2`, ...) are
  ignored with a WARNING that names them (`a remount of dcfs changes only the
  dcfs mount (dcfs.ro); ignoring the underlying mount's options noatime,
  vers=4.2`), because mount(8) may merge the options of the matching fstab
  line into the ones you gave. What mount(8) itself consumes (`rw`,
  `defaults`, `nofail`, `_netdev`, `noauto`, `auto`, the `user` family and
  `x-*` options) is not reported, and neither is `ro`, the VFS read-only
  flag that dcfs applies. The other VFS flags (`sync`, `dirsync`, `lazytime`,
  `mand` and their negations) are reported, as dcfs does not apply them.
- The other `dcfs.` options (`dcfs.cache_db`, the logging flags) are
  checked and ignored without a message: to change them, unmount and mount
  again.
- A mount point that is not a dcfs mount is refused with an error and left
  alone.

To change the underlying filesystem's options, unmount and mount again with
the new options. The underlying mount is the
administrator's own and can be remounted directly (`mount -o remount,ro
/srv/media`): dcfs then sees the filesystem go read-only and its writes fail
with `EROFS`. That needs a mount that is not over-mounted by dcfs itself, so
that it stays reachable.

### Making a dcfs mount durable

`fsync` and `fdatasync` of a file or directory through dcfs are the backing
filesystem's own, and `sync(2)` syncs the backing filesystems as it syncs
every filesystem, and so does a read-only remount (above). One exception:
changes made through a shared writable `mmap` of a file the kernel serves
without passthrough, which `sync(2)` and `DCFS_IOC_SYNC` (below) may miss;
`fsync` or `msync(MS_SYNC)` of the file makes them durable (see
"Limitations", which says when that is).

**Unmounting or stopping dcfs makes nothing durable.** An unmount of dcfs says
nothing about whether data is on the backing's disk. Its shutdown makes no
request to the backing disk (see "Shutdown, crashes and restarts"), unlike
the unmount of a local filesystem, which writes everything back first. What
was written through dcfs is then in the backing filesystem, which stays
mounted. It becomes durable as anything written to that filesystem directly
does: when the kernel writes it back, or when the filesystem is unmounted,
as at an orderly system shutdown. If the power fails before that, it is
lost.

- With the kernel's defaults the kernel usually writes it back within a
  minute or two. On a backing filesystem mounted `lazytime`, a file's times
  (its last access, and its last modification when it is overwritten in
  place) can take up to a day.
- If the kernel's periodic writeback is turned off
  (`vm.dirty_writeback_centisecs=0`), there is no limit. The kernel then
  still starts writing when enough unwritten data has built up
  (`vm.dirty_background_ratio`, 10% of the available memory by default, or
  `vm.dirty_background_bytes`), but that says nothing about any particular
  file.
- To be sure, run `sync`, before or after the unmount. While the mount is
  still there, `fsync` of the files or `DCFS_IOC_SYNC` (below) does it too.

`syncfs(2)` of a dcfs mount makes nothing durable either:
the kernel does not pass it to dcfs (see "Limitations"). Until it does, a
program that wants what `syncfs` of the backing would give makes the
`DCFS_IOC_SYNC` ioctl on any file of the mount it can open, with no
argument: `ioctl(fd, _IO(0xDC, 1))` in C (`<sys/ioctl.h>`), or
`dcfs::kDcfsIocSync` from `dcfs/dcfs_ioctl.h` in C++:

- dcfs runs `syncfs` of every backing filesystem it serves and makes its
  cache durable. The ioctl returns 0 only after all of that succeeded:
  everything written through the mount before the call is then durable on the
  backing filesystems, as far as their own `syncfs` says so (see
  "Limitations", "A failed ext4 journal commit"). Its record of what changed
  since the last sync point dcfs clears only on btrfs and xfs, and there not
  of files that were written; elsewhere one `syncfs` proves too little, and
  the record waits for the next periodic sync point.
- Any caller may make it: it only makes durable what is already written,
  which `sync(2)` already lets any user do, so dcfs asks for no privilege.
- On failure it returns the first error: the backing's own (`EIO` from a
  disk error), `EROFS` when a backing filesystem went read-only during the
  run (its `syncfs` would make nothing durable), or `EIO` when the cache's
  own disk failed (dcfs then discards its cache and stops, as after any such
  failure). `ENOTTY` from a filesystem that is not dcfs, or from an older
  dcfs.
- The number is `_IO(0xDC, 1)`: the type byte 0xDC is registered by no
  driver or filesystem of Linux, so it is none of the backing filesystem's
  ioctls dcfs forwards.
- dcfs serves one request at a time, so while it runs the sync point every
  other request through the mount waits for it: a program that makes the
  ioctl again and again stalls the mount for everyone (row F1643). A failed
  sync point is logged as a periodic one is, at most once a minute while it
  fails the same way.

### Logging

A daemonized dcfs has no standard input, output or error (all `/dev/null`)
and logs to syslog under the identity `dcfs`, facility `daemon`, with its
pid. Abseil's severities map to syslog's `info`, `warning`, `err` and
`crit`. Under systemd the journal collects them: `journalctl -t dcfs` shows
them.

The daemon connects to `/dev/log` as it starts, and again when the syslog
daemon there restarts or first starts after dcfs. Lines logged while no
syslog daemon is there are lost, and the next line that gets through is
preceded by a warning that says how many. When there is none as dcfs starts,
`mount.dcfs` also says so with a warning on its standard error; the mount
still succeeds. A message is never waited for: when the syslog daemon's queue
is full, the line is lost rather than holding up the requests dcfs serves.

In four cases a syslog daemon that starts or restarts while dcfs runs is not
reached, and only a remount reconnects:

- its socket is not on tmpfs (`/dev` and `/run` are, unless a container or
  chroot has them elsewhere);
- the directory of its socket was replaced;
- `/dev/log` was a symbolic link that led nowhere when dcfs started;
- the socket is itself a bind mount, such as a `/dev/log` given to a
  container.

`dcfs.stderrthreshold` is the one knob for both destinations: in a daemon it
is the level at or above which a message goes to syslog (default `WARNING`,
so only warnings and errors), and `dcfs.stderrthreshold=0` adds the INFO
lifecycle lines. `dcfs.minloglevel` still drops everything below its level.
`dcfs.v` and `dcfs.vmodule` only enable verbose lines, which are INFO lines,
so they need `dcfs.stderrthreshold=0` too to be seen; at `dcfs.v=2` or more
the volume is that of every request, which is a lot for syslog.

Mistakes found before the daemon forks (a bad option, not root) and a
failure to start after it are printed by `mount.dcfs` itself on its standard
error, in the terminal or in the journal of whatever ran `mount`, and
reported in its exit status; they are not repeated in syslog. With
`dcfs.foreground` there is no syslog at all: the messages go to standard
error.

### The bind form and the native bind recipe

SOURCE is a directory: dcfs **opens it in place**, in the caller's mount
namespace, and holds that descriptor while it runs. It then reads and writes
the backing tree through a **private, non-recursive clone** of the mount that
holds SOURCE, rooted at SOURCE (`open_tree` with `OPEN_TREE_CLONE`, made in a
mount namespace of its own whose mounts are private, which dcfs leaves again
before it serves: `dcfs/clone_source.h`). The clone is in no namespace you can
see, so it is not in `/proc/self/mountinfo`. What that means:

- The mount that holds SOURCE belongs to the administrator and stays where it
  is: reachable at its path, and **busy** while dcfs runs (`umount` of it fails
  with `EBUSY`, because dcfs holds the descriptor it opened; the clone alone
  would not keep it busy), which also guards the disk from being unmounted
  under the daemon. A remount of the filesystem itself, as
  `mount -o remount,ro /srv/media` does, reaches the clone: dcfs's writes then
  fail with `EROFS`. A bind remount of that one mount does not: see "Mount
  flags" below.
- A mount below SOURCE, made before dcfs started or after, is **not in the
  clone**: dcfs serves the directory it covers, as its own directory of the
  filesystem. See "What a mount below SOURCE does" in
  [Instances, trees and boundaries](#instances-trees-and-boundaries).
- **Mount flags** are SOURCE's mount's, as they are when dcfs starts: `ro`,
  `nosuid`, `nodev`, `noexec`, `noatime` or `relatime`, `nosymfollow`, and the
  rest of the per-mount ones. dcfs reads its access-time policy from the clone
  once, at the start. A later bind remount of SOURCE's mount (to read-only,
  or to `noatime`) changes that mount alone and dcfs does not see it; stop
  dcfs and start it again. A remount of the filesystem itself, which changes
  its superblock (`mount -o remount,ro` without `bind`), applies to the clone
  at once
  (`test/qemu/guest/kernel_facts_clone_test.cc`:
  `TheCloneHasTheSourcesMountFlagsAtCloneTime`,
  `ABindRemountOfTheSourceDoesNotReachTheClone`,
  `ASuperblockRemountReadOnlyReachesTheClone`).
- `dcfs.ro` makes the dcfs mount read-only at the FUSE layer only. The backing
  directory is not made read-only: remount its mount for that.
- Native mount options (`noatime`, `vers=4.2`, ...) are refused: dcfs makes no
  mount to give them to. `ro` is `dcfs.ro`, and `nosuid`, `nodev` and `noexec`
  are asked of the dcfs mount, which is never looser than the backing (see
  Options).

**Mounting over the source directory.** dcfs opens SOURCE before it mounts and
never uses a path again: every later access goes through that descriptor or
through file handles stored in the cache. So it can be mounted on SOURCE
itself:

```
sudo mount -t dcfs -o dcfs.cache_db=/var/lib/dcfs/media.db \
    /srv/media /srv/media
```

Everything that used `/srv/media` before now goes through dcfs and cannot
bypass it by accident, which makes this the easiest way to honour the
exclusive-access requirement (see [Limitations](#limitations)). Unmounting dcfs
brings the original directory back, and from then on it is reachable without
dcfs.

**The native bind recipe: consumers' paths unchanged, a raw path for the tools
that need the real filesystem.** Snapshot and parity tools (snapper, snapraid)
want the real path of the filesystem, not a FUSE mount. A native bind mount of
the disk's mount to a raw path first, then dcfs over the original path, gives
both: the consumers keep `/srv/media`, which is dcfs, and the tools use
`/srv/raw/media`, which is the same filesystem and not through dcfs:

```
mkdir -p /srv/raw/media
sudo mount --bind /srv/media /srv/raw/media          # the kernel's bind
sudo mount --make-private /srv/raw/media             # see below
sudo mount -t dcfs -o dcfs.cache_db=/var/lib/dcfs/media.db \
    /srv/media /srv/media                            # dcfs over the original
```

dcfs mounts over the original because it opens SOURCE before the mount and
never uses a path again; the raw path is another mount of the same
filesystem, below nothing dcfs serves. `--make-private` is not optional on a
system whose mounts are shared (systemd's default): a bind of a shared mount
is its peer, and a mount made over the original would propagate to the raw
path too, which would then show dcfs (measured in the systemd guest). What the tools write into the tree
itself is an out-of-band change (see
[After an out-of-band change](#after-an-out-of-band-change)); dcfs keeps the
original mount busy, and the raw one is not touched.

Under systemd, two units cannot share a path, and the raw bind's SOURCE would
be under the dcfs unit that requires it (`Transaction order is cyclic`,
measured in the systemd guest), so the same effect is made in fstab the other
way round: the disk is mounted at the raw path, and dcfs serves it on the
consumers' path, with the raw mount first:

```text
UUID=aaaa-aaaa   /srv/raw/media  ext4  defaults                                                       0 2
/srv/raw/media   /srv/media      dcfs  nofail,x-systemd.requires-mounts-for=/srv/raw/media,dcfs.cache_db=/var/lib/dcfs/media.db  0 0
```

(Mount the disk once, at the raw path; the consumers' path is dcfs's.)

### Instances, trees and boundaries

Run one dcfs per backing filesystem: each ext4 or xfs filesystem, each
btrfs subvolume (an NFS export is not supported yet, see the network
example below). One filesystem's cache can then be wiped,
or its daemon restarted, without touching the others. There is no recursive
bind and no instance that serves a second filesystem under its source.

A tree is a set of instances mounted over each other's directories: mount
the parent, then mount the child on an (empty) directory inside the
parent's mount, naming the child's own device or export, not a path inside
the parent:

```text
/srv/raw/data  /data      dcfs  nofail,x-systemd.requires-mounts-for=/srv/raw/data,dcfs.cache_db=/var/lib/dcfs/data.db      0 0
/srv/raw/sub   /data/sub  dcfs  nofail,x-systemd.requires-mounts-for=/srv/raw/sub,dcfs.cache_db=/var/lib/dcfs/data-sub.db  0 0
```

The parent never sees the child, because each serves its own directory. The
parent must be mounted before the child (an earlier fstab line does that for
`mount -a`; systemd orders mount units by path) and `umount -R /data` unmounts
the child first.

**What a mount below SOURCE does.** dcfs serves a non-recursive clone of
SOURCE's mount (see [The bind form](#the-bind-form-and-the-native-bind-recipe)),
so a mount below SOURCE is not in what it serves, whether it was made before
dcfs started or after, and whether it is on a directory or on a file: dcfs
shows the directory or file the mount **covers**, as a name of SOURCE's own
filesystem, and starts without complaint. Three consequences:

- Two filesystems never share one `st_dev` in a dcfs mount, so the
  `(st_dev, st_ino)` pairs `tar`, `rsync` and `cp -a` rely on stay unique.
- A file made through dcfs at such a name goes into the covered directory. The
  host does not see it at the mount point's path while its mount is there,
  and sees it once the mount is gone (`kernel_facts_clone_test`:
  `AFileMadeThroughTheCloneLandsInTheCoveredDirectory`).
- `rmdir`, `rename` and `unlink` of a name the host has a mount on fail with
  `EBUSY`, as they do on the native filesystem (`kernel_facts_clone_test`:
  `AHostMountBlocksRmdirRenameAndUnlinkThroughTheClone`).

The administrator builds the hierarchy over dcfs, not inside it: mount
(or bind-mount) what should appear at a name on that name of the dcfs mount,
in an fstab line after dcfs's, as the tree above does. Requests below that
mount never reach dcfs, `umount` of dcfs while the bind is over it fails
with `EBUSY`, and unmounting the bind first, then dcfs, ends with status 0
and a clean shutdown record (`test/qemu/guest/deployment_test.cc`, on ext4,
xfs and btrfs).

**Binding a raw directory over its name.** This is the way to let a tool
change part of the backing filesystem natively: bind the raw path of a
directory of SOURCE's root over the same name in the dcfs mount, and name it
in `dcfs.mountpoints`. Everything below that name is then outside dcfs's
cache and outside the exclusive-access requirement (see
[Responsibilities](#responsibilities-of-the-administrator)): requests below
the bind go to the raw directory and never reach dcfs. SnapRAID's native
snapshots are the case it was made for. On btrfs at `/srv/raw/disk1` served
by dcfs at `/srv/disk1` (either path may carry the disk's old name),
SnapRAID keeps its snapshots of the subvolume in `.snapraid`, an ordinary
directory, and `snapraid-ignore` is a subvolume it leaves out:

```text
/srv/raw/disk1                  /srv/disk1                  dcfs  nofail,x-systemd.requires-mounts-for=/srv/raw/disk1,dcfs.cache_db=/var/lib/dcfs/disk1.db,dcfs.mountpoints=.snapraid,dcfs.mountpoints=snapraid-ignore  0 0
/srv/raw/disk1/.snapraid        /srv/disk1/.snapraid        none  bind,x-systemd.requires-mounts-for=/srv/raw/disk1,nofail  0 0
/srv/raw/disk1/snapraid-ignore  /srv/disk1/snapraid-ignore  none  bind,x-systemd.requires-mounts-for=/srv/raw/disk1,nofail  0 0
```

`dcfs.mountpoints` takes one name of SOURCE's root (no `/`), once per name:
mount options are split at commas, so `dcfs.mountpoints=a,b` would make `b`
a native option, which is refused. Each name must be a directory on the
backing when dcfs starts, or dcfs refuses to start. systemd orders each
bind after the dcfs mount, its parent path's mount, by itself. What holds,
all shown by `test/qemu/guest/deployment_test.cc` (`DeploymentDirectoryTest`
on ext4, xfs and btrfs; `DeploymentSnapshotTest` on btrfs, with read-only
snapshots made, renamed to `.retiring` names, deleted and read under the
bind) and, booted under systemd from fstab lines like those above,
`test/qemu/guest/deployment_systemd.cc`:

- **While the bind is there, native changes below it are within the
  contract**: creates, renames and deletes, subvolumes included, cost no
  request, and the dcfs path shows the raw directory itself. Nothing else
  dcfs serves changes, the rest stays cached, and nothing is logged. dcfs
  does nothing on its own below the name: a sync point syncs what a request
  changed, or the whole filesystem, recovery and reopening by handle touch only
  rows a request made, and no request is made below a bind. The directory's own
  times and size change, and dcfs's row for it goes stale; nothing serves that
  row.
- **A name in `dcfs.mountpoints` is an empty directory of dcfs's own** when
  something reaches it through dcfs: before its bind is mounted (systemd
  lists it, to check it is empty, before mounting over it at every boot),
  while the bind is missing, or through a descriptor opened on the name
  before the bind was made. A `stat` shows a directory of root's, mode
  0755, two links, its times the epoch; a listing shows only `.` and `..`.
  **That emptiness is not the backing's truth**: it is what an unmounted
  mount point looks like, and it does not change while the tool fills the
  raw directory. Every change at or below the name is refused with
  `EROFS`: a create (so the tool's save of a file there fails instead of
  landing in dcfs's view), `mkdir`, `mknod`, `symlink`, `link` into it,
  `rename` into, out of, of or exchanging it, `rmdir`, `O_TMPFILE`, a
  change of its attributes or extended attributes. dcfs never lists (but
  for the first start with the name, if it recovers from a crash),
  relists or pins anything below it, so a snapshot deleted there is freed
  at once (`formal/subvol_pins.tla`: `MountpointsNeverPinned` for a
  subvolume at the name, `NothingBelowPinned` for those below it). The
  first request on each name in a run is logged once at INFO, saying it
  `reached mountpoint .snapraid before anything was mounted over it`;
  that line comes at every boot, from systemd's check, so it is not a
  sign that a bind is missing.
- **A missing bind is not detected by dcfs**: watch for it with the bind's
  own mount unit, which fails: `systemctl --failed`, the unit's status, an
  `OnFailure=` drop-in, or `findmnt` of the mount point.
- **At each start dcfs forgets what it cached below each name**: the rows
  of a cache built before the option, or while a bind was missing,
  whether a name still leads to them or not (it finds the directory's own
  row by its backing inode too). Logged at INFO,
  `dcfs.mountpoints: forgot N cached rows below .snapraid`. NFS handles of
  those objects then get `ESTALE`. The dirty rows of forgotten objects
  stay until a sync point has made them durable, as after any forgetting, so
  nothing a crash could lose is dropped. A writer that a dead dcfs mount
  still holds open below the name (see "Shutdown, crashes and restarts")
  writes to the raw directory, outside dcfs's view.
- **The first start with a new name** also reads every entry of the cache
  (3 to 4 s for two million files), and `syncfs`es the backing once. (If that
  fails, or a directory could not be written before, on a filesystem other than
  xfs, btrfs and an ext4 with a journal, the next start does all this again.)
  And it gives up on the entries of removed files that no start could tell from
  ones still there (the log's `recovery: kept N rows ...`): they stay in the
  cache for good, each costing its space there, unless their inode number comes
  back with another file.
- **Make the directory before the first mount with the option**: through
  dcfs (`mkdir /srv/disk1/.snapraid`), or natively. Made natively while
  dcfs serves the root from its cache without it, which is what the tool's
  first run does if no bind is there, it is an out-of-band change: without
  the option dcfs does not show the name, the bind fails with `ENOENT`,
  and a restart does not help (`MadeNativelyWhileServedIsNotSeen`). A
  start with the option finds it again, since it has just found the
  directory on the backing: it forgets the cache's "absent", says so at
  INFO, and the bind can be made (`MountpointsMustExistAndAreFoundAgain`).

**Without `dcfs.mountpoints`** a bound directory is served as any directory
of SOURCE, and what reaches it is served from the cache. While the bind is
there that is nothing, as above. If the bind is ever missing (a `nofail`
bind line that failed, a stopped unit, an unmount) or a descriptor was
opened before the bind, dcfs serves what it cached, silently: in the tests,
the empty directory it made, with the tool's snapshots absent and their
names `ENOENT` (`MadeThroughDcfsThenMissing`). One dcfs never listed is
listed from the disk, logging an `out-of-band change` WARNING; a listing
that shows btrfs snapshots pins each one's root until dcfs stops, so a
snapshot the tool deletes after the bind is back stays allocated until then
(`MadeBeforeTheFirstStartThenMissing`, `HeldDescriptorMadeBeforeTheFirstStart`).
systemd's emptiness check before each bind is such a listing, at every
boot. So name every bound directory in `dcfs.mountpoints`.

**What a btrfs subvolume below SOURCE does.** A subvolume is not a mount, so
it is in the clone, and dcfs treats it as a **boundary** (a stub): it is
listed, can be looked up and `stat`ed, and is a mount point for what the
administrator binds over it, but nothing inside it is served. dcfs logs a
line at `dcfs.v=1` (not an error, and not shown at the default level), when
it first lists the directory that holds it (not when a warm cache already has
the listing; `subvolume_test`: `RefusedInside`).
Everything about a subvolume's identity is derived from it, never stored (so
the identity is the same across restarts and after the cache is wiped): the
inode number is 2^63 plus its tree id, and the NFS generation 32 bits of a
hash of its uuid. The native filesystem differs on both numbers: its `getdents`
reports the tree id as `d_ino` and its root's `st_ino` is 256
(`kernel_facts_btrfs_subvol_test`:
`TheParentListsASubvolumeWithItsTreeIdAsDIno`,
`ASubvolumeRootIsInode256OnADeviceOfItsOwn`), and dcfs shows 2^63 plus the
tree id for both. The details, and what it costs, are in
[Limitations](#limitations).

### Running under systemd

dcfs mounts from `/etc/fstab` like any other filesystem, with or without
systemd: the filesystem type is `dcfs`, SOURCE is the first field, and the
options are mount options. There is no unit file to install and no service
that runs dcfs in the foreground; the daemon forks away from `mount.dcfs`
and `umount` ends it.

```text
# (The two `nas` lines are not supported yet: see "Network backings" below.)
# SOURCE          MOUNTPOINT     TYPE  OPTIONS                                                                                             DUMP PASS
UUID=aaaa-aaaa    /srv/raw/data  ext4  defaults                                                                                            0 2
/srv/raw/data     /data          dcfs  nofail,x-systemd.requires-mounts-for=/srv/raw/data,dcfs.cache_db=/var/lib/dcfs/data.db             0 0
/srv/raw/sub      /data/sub      dcfs  nofail,dcfs.ro,dcfs.cache_db=/var/lib/dcfs/sub.db                                                          0 0
nas:/export       /srv/raw/nas   nfs   vers=4.2,_netdev,nofail                                                                             0 0
/srv/raw/nas      /srv/nas       dcfs  nofail,_netdev,x-systemd.requires-mounts-for=/srv/raw/nas,dcfs.cache_db=/var/lib/dcfs/nas.db             0 0
/mnt/disk         /mnt/fast      dcfs  nofail,dcfs.cache_db=/var/lib/dcfs/fast.db                                                                 0 0
```

- **`dcfs.cache_db` is required** on every line, one database per mount
  (never shared: dcfs refuses a second instance on a database that is in
  use). The database's directory is created mode 0700 if it does not exist,
  but only that one level, and on whatever filesystem holds it at that
  moment: if the cache lives on a filesystem of its own, mount that first.
- **Options**: `defaults`, `rw`, `noauto`, `nofail`, `_netdev` and `x-*`
  options are accepted, since mount(8) adds or reads them itself; any other
  native option is an error, because dcfs makes no underlying mount to give it
  to. `dcfs.ro` makes the dcfs mount read-only.
- **The sixth field** (the fsck pass): dcfs only checks its cache database; it
  runs no checker on the backing filesystem (there is no device: dcfs serves a
  directory). **Use `0` on the dcfs line under systemd**: its generator makes
  `systemd-fsck@` units for device paths only, and a dcfs SOURCE is a directory,
  so systemd runs no fsck for a dcfs line whatever the field says (checked at
  boot in the systemd guest, `mount_dcfs_systemd_test`); run `fsck.dcfs` by hand
  when you want the cache database checked. util-linux `fsck -A` does run
  `fsck.dcfs` for a dcfs line with a non-zero field, on the directory (it
  reports that there is no device to check and checks the cache database);
  `fsck -A -N` lists it (same test). Only systemd and util-linux `fsck -A` are
  tested. See [Checking a dcfs filesystem](#checking-a-dcfs-filesystem).
- **Put `nofail` on every dcfs line.** A dcfs start refuses for many reasons
  (a missing cache directory, a cache database in use, a backing that is
  not there), and a mount that `local-fs.target` requires and that fails
  sends the machine to emergency mode at boot. With `nofail` the machine
  boots without that mount, so alert on the failure instead: an
  `OnFailure=` drop-in on the mount unit
  (`systemctl edit data.mount`: `[Unit]` and `OnFailure=notify-me.service`,
  a unit of yours that mails or pages) fires when the start fails.
  Whatever depends on the mount (a service with `RequiresMountsFor=`) is
  then not started either, which is what you want.
- **A line is a mount**: `mount /data`, `umount /data`, `mount -a` and
  `umount -R /data` work as for any fstab entry, and `mount /data` takes
  the line's options. Write absolute paths in the line.

**Network backings are not supported yet.** dcfs refuses to start on an NFS (or
other network) backing; support for NFS is planned (row F1628). The example and
this paragraph are kept for that. Network backings need `_netdev`: systemd does
not know that a `dcfs` mount of an NFS export is a network mount: `_netdev`
makes it wait for the network and keeps it out of local-fs.target. Add `nofail`
to a mount the machine can boot without, and `noauto` to one that should not
mount at boot.

What NFS will require of the server: **each export has an fsid of its own**, one
that no other export has on any server this cache database is ever used with,
and that stays the same (`fsid=` in the export's options, or a filesystem with
a UUID; exports(5)). An NFS client is told nothing else that names a filesystem:
two exports with the same `fsid=` number look the same at their root, whatever
is on their disks. dcfs then compares change times before it uses a cache: a
start whose cache has no object with the change time SOURCE has for it is
refused, so a database pointed at the wrong server is found out. That is a
guard, not a replacement for the rule. It cannot tell an export from a
block-level copy of it, nor two exports of squashfs or erofs images that were
made alike (their change times are the images'), and on a server that keeps
change times coarsely (to the second, say) two different files can have the same
one by chance. None of these makes dcfs refuse a cache that is SOURCE's own.

Of this machine's NFS client it will require that it takes **no delegations of
directories** (Linux 7.3's does): with one the client can go on showing a
directory's old names after it has changed on the server, and dcfs would record
them. dcfs refuses to start unless
`/sys/module/nfsv4/parameters/directory_delegations` is `N` or does not exist.
Put `options nfsv4 directory_delegations=N` into a file in `/etc/modprobe.d` (or
`nfsv4.directory_delegations=N` on the kernel's command line) and leave it so
for as long as dcfs runs: turned on again meanwhile, dcfs may record old names.
On a running system write `N` to the parameter's file, then unmount every mount
of that export or of a directory in it, those in containers too, and mount
SOURCE again: such mounts share what the client knows, and it may be old
already. Where `/sys` is not mounted dcfs cannot ask, and refuses.

And it will require **mount options that make NFS most like a local
filesystem**. dcfs refuses to start on a mount with others, and says which one
to change:

- `vers=4.2` or `vers=4.1`: no NFSv3, no NFSv4.0.
- `hard` (the default), not `soft` or `softerr`: with these a request fails when
  the server does not answer in time, and the server may still carry it out
  later.
- no `softreval`: with it the client shows what it knew before while the server
  does not answer, and dcfs would record that.
- `fatal_neterrors=none` (Linux 6.15 and later have the option, and it is the
  default but in a container): requests wait while the network is away. The
  first mount of a server in a network namespace sets this for all its mounts
  there, so each of them needs it.
- `sec=sys`: no Kerberos.

The other options that matter are yours to choose. `noac` and `sync` are not
needed, and cost a request for every look or write. A `remount` changes none of
the options above; unmount SOURCE and mount it anew.

The server must also take this machine's users for its own, by their numbers:
dcfs decides from its cache who may read, by the user's number. So the export
needs `no_root_squash` and no `all_squash` (dcfs refuses to start if it finds
root squashed), and
`/sys/module/nfs/parameters/nfs4_disable_idmapping` must be `Y`, which is the
default. A mount keeps what that file said when it was made: after a change,
unmount every mount of that export, those in containers too, and mount SOURCE
again.

**Who gets in.** An NFSv4 server decides by the mode and its ACLs, which the
client shows as `system.nfs4_acl` without checking them. Through dcfs both the
kernel, by the mode and the ACL, and the server, asked as the user, have to say
yes to the file or directory itself before anybody reads, lists or changes it.
The server is asked at each open of a file; the NFS client remembers its answer
for each user, so it is one request for the first. A listing and the `user.*`
xattrs come from dcfs's cache with no question where the server's yes is sure:
for root, for the owner, and where the mode lets the group and everybody else
read alike (0755, 0644) and the ACL says no more. Elsewhere, for a user of a
directory of mode 0750 say, the server is asked, which may wake its disk and
waits while it is away, on a `hard` mount. The ACL is read with the names, and
with a file's `user.*` xattrs. Some differences are left:

- What the kernel answers without asking dcfs is this machine's answer: the
  walk along a path, `stat`, `access(2)`, `chdir(2)`, and the open of a device
  or a FIFO. **So a directory that the server closes to somebody does not close
  to them what is below it**, if they have the right here alone: by a
  capability such as `CAP_DAC_READ_SEARCH`, as the root of a container into
  which the owner's ids are mapped, or by a 17th group (NFS tells the server
  sixteen). They see the names and attributes in it, and can do there with each
  file and directory what its own mode and ACL give them on the server: read a
  file of mode 0644, write one of 0666, create files in a directory of 0777. A
  mode of 0600 or 0700 on the object itself closes it.
- `getfacl` shows the ACL on dcfs, where the NFS mount says "not supported",
  and `cp -a` and `rsync -A` from dcfs carry it along. Setting a POSIX ACL
  fails with `EOPNOTSUPP`, as on the NFS mount; `system.nfs4_acl` can be set.
- `listxattr` of a file that one may not read fails with `EACCES` if it has
  `user.*` xattrs, and lists the others if it has none. The NFS mount does the
  first or the second by what it remembers of that user.
- A server may look up a user's groups itself (`mountd(8)`, `--manage-gids`).
  Through dcfs a group then counts only if this machine knows it too, as the
  kernel here checks by its own groups first. One who is in a group on the
  server alone is refused what the group may do, though the NFS mount lets
  them; and one who is in a group on this machine alone gets nothing by it, and
  is refused where the group may do less than everybody else (0604).
- After a set of `system.nfs4_acl`, `stat` may go on showing the mode from
  before it if the file had been open for writing: the NFS client does not ask
  for it, and dcfs keeps what it was told until the file changes again. If that
  mode gives the group nothing (0600), somebody whom the new ACL lets in is
  refused until then. A `chmod` by the owner to a mode that gives the group
  what the ACL gives (0640) ends it; a `chmod` to the mode that `stat` shows
  takes the new right away on the server. Nobody gets in whom the ACL refuses.
- A write to a setuid or setgid file whose owner shows as `nobody` and whose
  group as `nogroup` fails with `EPERM`: dcfs cannot take the bits from it
  without naming one of them to the server.
- A server other than Linux may have ACLs that a POSIX one cannot express:
  names that are no numbers, entries that deny one group what another gives,
  rights finer than read, write and execute. What is not certain is refused. A
  file with an ACL of more than 511 entries cannot be opened, except by its
  owner.
- With dcfs chrooted in a directory closed to others, a `truncate(2)` by a user
  who may not search it, and that user's question for `system.nfs4_acl`, fail
  with `EACCES` (see [Limitations](#limitations), on the ACL of a FIFO).

**The export needs `no_root_squash`.** dcfs reads and records as root. The
default of exports(5), `root_squash`, refuses it the files and directories that
not everybody may read; then dcfs's log says so.

**The access time of a file read through a mapping after its last close** is
not seen until the file is opened again: the server moves it when it sends the
pages, and no request tells dcfs. (A local filesystem moves it at the `mmap`.)

**A removed file that a program has open** stays readable and writable until its
last close, as on the NFS mount: the client renames it to a `.nfs` name on the
server, which counts as a link, and removes that at the close. dcfs opens files
by name for that; the first open after a restart, or of a file that the client
has forgotten, is one more request to the server. Of a file with several names
dcfs holds one, not always the one that the program opened: if the program's
goes and the other stays, there is no `.nfs` name, and the link count is one
lower than on the NFS mount. If the name that dcfs holds goes, in another
directory perhaps, the `.nfs` name is there, and an `rmdir` of that directory
fails with `ENOTEMPTY` until the program closes the file; on the NFS mount it
succeeds. If the cache has no name for the file, as for one that an NFS client
of dcfs opens by its handle after its directory was forgotten, dcfs opens it by
handle too: then its removal ends it, and the program's next read may fail with
`ESTALE`, as on the NFS mount after an open by handle.

**A removed file that a program has by `O_PATH` alone** answers `ESTALE`
through dcfs. The NFS client by itself keeps such a file, under a `.nfs` name,
until the last descriptor closes. FUSE tells dcfs of no `O_PATH` descriptor,
only that the kernel knows the file, which it does of every file whose name it
has looked up; if dcfs kept all of those, each ordinary `rm` would leave a
`.nfs` name for a while. (A removed working directory is `ESTALE` there too.) A
`linkat(2)` of such a descriptor back to a name, which the NFS mount allows,
fails with `ENOENT`: the kernel refuses it before dcfs hears of it, as the file
has no link left. Of a removed directory it is `EPERM`, where the NFS mount
says `ESTALE`.

**Another export below SOURCE.** Where the server has a filesystem of its own
below the export (`crossmnt`, `nohide`), an NFS client mounts it by itself when
somebody walks into its directory. Through dcfs that directory is a stub, as a
btrfs subvolume is: it is listed and can be `stat`ed (with the attributes the
listing read), and everything inside it fails with `ENOTSUP`. Mount the other
export over it, directly or as the SOURCE of a dcfs of its own, and name it in
`dcfs.mountpoints` if it is in SOURCE's root.

What is exported below SOURCE must not change behind dcfs, as nothing else may:
**mount and export every filesystem below SOURCE on the server before it serves
SOURCE, and delete the cache database after a change of what is exported
there.** dcfs keeps what it found when it listed the directory above. An export
that comes later is not seen: the directory it covers was listed as an ordinary
one, and files made in it through dcfs land on the disk above, under the mount.
One that goes leaves its stub, which hides the directory that is there now. A
restart changes neither.

**Without systemd**, `mount -a` (from the init scripts, or by hand) mounts
the lines in file order, so put parents before the children mounted inside
them. Restart one instance with `umount /data/sub && mount /data/sub`
(`umount` returns when the daemon has let go of its cache database, if
`umount.fuse` is installed; `umount -c /data/sub` always does, see
[Building](#building)); unmount a tree with `umount -R /data`.

**With systemd**, `systemd-fstab-generator` turns each line into a mount
unit at boot and at `systemctl daemon-reload`; `systemd-escape -p
--suffix=mount /data/sub` prints a unit's name (`data-sub.mount`). The unit
is finished when `mount.dcfs` exits, which it does once dcfs answers the
kernel's first request, so units that depend on the mount start when dcfs is
serving. A mount unit requires and orders after the mount units of the
directories above its mount point, so parents mount first and stopping a
parent stops its children. systemd does not see what a line needs besides its
mount point: a SOURCE that is itself a mount, and a cache
database on another filesystem, need `x-systemd.requires-mounts-for=` on the
line (for example `x-systemd.requires-mounts-for=/var/lib/dcfs`).
Restart one instance with `systemctl restart data-sub.mount`: systemd calls
a mount unit stopped when `umount` returns, and `umount.fuse.dcfs` returns when
the daemon has exited, having let go of its cache database first, so the start
finds the cache database free. A daemon killed by systemd's stop timeout may
leave it locked for an instant longer (see [Limitations](#limitations)).

A mount that fails prints its message on the standard error of whatever ran
`mount` (the journal, under systemd) and exits with a status from the list
under [Usage](#usage); the mount unit then fails with it, and nothing is left
mounted.

### Responsibilities of the administrator

dcfs trusts what it has cached, so the setup has to keep it true.

- **Each instance has exclusive access to what it serves.** Nothing else
  writes to the backing tree: no other writer on the machine, nothing writing
  to a network export from elsewhere, and no second dcfs over the same
  objects (instances on different filesystems are fine; two on one
  directory, or on overlapping directories of one filesystem, are not).
  dcfs does not try to detect overlapping instances, except that it will
  not open a cache database that another dcfs holds. Mounting dcfs over its
  source (see above) keeps local writers honest. A directory of SOURCE's
  root whose raw path is bound over its name in the dcfs mount, and named
  in `dcfs.mountpoints`, is outside dcfs's cache, and a tool may change it
  natively: see "Binding a raw directory over its name" in [Instances,
  trees and boundaries](#instances-trees-and-boundaries).
- **Out-of-band changes are unsupported.** If one happens anyway, see
  [Operations](#operations).
- **The cache database is yours to place and protect**: on a local SSD
  filesystem that supports SQLite's WAL mode, not on the backing disks, with
  a directory only root can read (dcfs checks the permissions and warns).
  A database belongs to one instance: dcfs refuses one built for a different
  filesystem or source directory.
- **Mount order and dependencies**: parents before children, the cache's
  filesystem before the instance (above).
- **Why dcfs runs as root and refuses otherwise**: FUSE passthrough and the
  filesystem-identity ioctls need `CAP_SYS_ADMIN`, `open_by_handle_at` needs
  `CAP_DAC_READ_SEARCH`, and serving each caller with that caller's credentials
  needs `setfsuid`, `setfsgid` and `setgroups`. `mount.dcfs` as a normal user
  exits with status 1 and says so; fstab's `user` option cannot work.
- **NFS**: see [Exporting over NFS](#exporting-over-nfs).

### Exporting over NFS

nfsd can reach the mount (dcfs always mounts with `allow_other`), and a FUSE
filesystem is not stored on a device, so its export names an explicit `fsid=`
(`exports(5)`, option `fsid=`; every export in `test/qemu/guest/nfs.sh` does);
each exported dcfs mount needs its own. An `/etc/exports` line:

```
/mnt/media  192.168.1.0/24(rw,fsid=1,no_subtree_check)
```

Exporting the dcfs mountpoint directly is recommended.

**Binds over dcfs need `crossmnt`.** When the administrator has bound a
btrfs subvolume or another filesystem over a name of the dcfs mount (see
[Instances, trees and boundaries](#instances-trees-and-boundaries)), knfsd
shows a client what dcfs itself serves there unless the export has
`crossmnt`: the stub of the subvolume (reads of it fail with an error the
client prints as `Unknown error 524`) or the directory the other filesystem
covers, not what is bound. With it the client sees the bound filesystems:

```text
/mnt/btrfs.cached  192.168.1.0/24(rw,fsid=1,no_subtree_check,crossmnt)
```

(`crossmnt` shows a bound filesystem to every client the export names;
the alternative is one export of each bound path with an `fsid=` of its own,
and NFSv3 clients also need `nohide` on each such child export.)
`test/qemu/guest/deployment_systemd.cc` runs this layout from `/etc/fstab`
under systemd, through a clean reboot and a power cut.

NFS clients keep their handles across dcfs restarts. When the export path
is the dcfs mountpoint itself, restarting an instance (unmounting and mounting
it again) only requires flushing the export cache afterwards:

```
sudo exportfs -f
```

nfsd's export cache holds a reference to the old mount and answers `EIO`
until it is flushed. This is ordinary NFS administration for any
filesystem that is unmounted and remounted under an export.

If you instead export a bind mount of the dcfs mountpoint, `exportfs -f`
alone is not enough: the bind mount keeps the dead FUSE superblock alive,
and knfsd serves `EIO` until the bind mount is remade on the new superblock.
The restart order for a bind-mounted export must be:

1. Unexport the bind directory (`sudo exportfs -u <client>:<bind-path>`).
2. Unmount the bind mount (`sudo umount <bind-path>`).
3. Stop dcfs (`sudo umount <dcfs-mount>`).
4. Start dcfs (`sudo mount <dcfs-mount>`).
5. Remount the bind mount (`sudo mount --bind <dcfs-mount> <bind-path>`).
6. Re-export the directory (`sudo exportfs -r` or `sudo exportfs -a`).
7. Flush the export cache (`sudo exportfs -f`).

If the cache database is deleted, handles held by NFS clients become stale
(`ESTALE`); they never resolve to a different file. A client that holds the
file open and has run its state recovery logs
`state recovery failed for open file ..., error = -116` (the `ESTALE`);
its next read then fails `ESTALE` if it revalidates the file first and
`EBADF` if not (the Linux NFS client's answer to an open whose reclaim
failed). A read that comes before the recovery gets `ESTALE`.

### Shutdown, crashes and restarts

An unmount of its mount point (`umount`, or `systemctl stop` of its mount
unit) shuts dcfs down cleanly: it finishes writing its cache database,
records there that it was stopped cleanly, and exits 0. It makes no request to
the backing filesystem's disk: no sync, no read (a shutdown may be an
emergency one, on battery, and a disk spin-up is a large power draw), so it
does not make what was written through the mount durable (see "Making a dcfs
mount durable").

dcfs remembers which entries may not yet be on the backing disk. The next
start on the same boot, over the same mount of the backing filesystem, keeps
that list, as if dcfs had never stopped, and again makes no request to the
disk. dcfs empties the list at the first request 30 seconds or more after
the start (`vm.dirty_expire_centisecs`; 12 hours for an entry of which only
the access time changed). An entry of a file a program changed through a
shared `mmap` with no request to dcfs waits for the next time dcfs syncs for
another reason, and one of a file still open on a dead mount until that has
gone: for neither alone does dcfs wake the disk. If dcfs is restarted more
often than that, the list keeps growing. A start after a reboot, or after
the backing filesystem was unmounted and mounted again, reads the entries of
the list again instead, as after a crash (below): their changes may never
have reached the backing disk.

`SIGTERM`, `SIGINT` or `SIGHUP` do the same (a second one while dcfs
finishes is held until dcfs exits: `SIGKILL` ends it),
but dcfs never unmounts itself: the mount stays, dead
(`Transport endpoint is not connected`), until you unmount it
(`umount -l MOUNTPOINT` if it is busy), and dcfs logs that it left it.
Unmount it before you start dcfs again: while the dead mount is there, files
changed shortly before the stop are not served from the cache, so each
`stat` of one may wake the disk.
dcfs ends its FUSE connection before its last work, so requests to the
dead mount fail at once instead of waiting. A program can go on reading
and writing a file it still has open through the dead mount (that needs
no daemon). A file still open only for reading does not keep the shutdown
from being clean: dcfs leaves its attributes unknown, and the next start
reads them afresh. A file still open for writing does: the shutdown is
recorded as not clean, and the next start treats that file as one open at
a crash (below), forgetting what it cached of it. A shutdown that is not
clean costs the next start what a crash does (below). After one, on every
filesystem, the files written before it stay in the list until the machine
starts again, whatever is synced: dcfs may have been told that their data was
not written, and the kernel tells of that once. Until then each start of dcfs
that follows a crash looks at those files again.

Until every program that had a file open through an old mount has closed
it, the files that were open when that mount's run ended are not cached:
each `stat` of one reads the backing filesystem, so what dcfs serves is
what the backing holds, even while a program writes it through the dead
mount. dcfs tells that such a program is left by looking up the old
mount's FUSE connection in fusectl, which it mounts for itself (see
"Requirements"): one lookup per old connection twice a request, and no
other cost, until the last one is gone, which the next request after it
notices; then those files are cached again. After a reboot no old
connection is left, and nothing is looked up. A program whose only hold
is a writable shared mapping whose descriptor it closed is seen the same
way ([Limitations](#limitations)). dcfs writes no line to `/etc/mtab`:
the kernel's mount table (`/proc/self/mounts`, which `/etc/mtab` links to
on current systems) is the record of the mount.

If dcfs stops without a clean shutdown (a crash, `SIGKILL`, a kernel crash
or a power loss), the next start notices, logs a warning with the number
of affected entries, and forgets everything cached about the entries
changed since dcfs last synced the backing filesystem (about the last half
minute of use). It reads them from the backing filesystem again at once,
before it serves the mount, so that no later request has to wake the disk
for them. With many such entries, or large directories among them, that
start takes longer, and `mount` waits for it: a systemd mount unit may need
a longer timeout (`x-systemd.mount-timeout=` in fstab). If only dcfs died
(the same boot, over the same mount of the backing filesystem, and the dead
mount has been unmounted, with no program still holding a file open in it),
it forgets only what the run that died changed or had itself just
recovered. Inode rows are kept, so
NFS handles keep working, except after a power loss or kernel crash: the cache
database makes a durable commit at the first change through dcfs since the last
sync point, at every sync point and every `fsync` (an fsync of its WAL) and at
a start, and rows recorded after it (by lookups, listings, and the objects a
change creates) are lost, with their NFS handles. Since a sync point runs at
the first request a `vm.dirty_writeback_centisecs` after the last ("Flags"),
and the timer's comes after the last change,
that is about one period's rows before the last request's start, and with the
kernel's periodic writeback off no bound holds. (If such an fsync fails, the
cache disk's I/O error, dcfs discards the cache and stops: see "What the log
messages mean".) Those fail with `ESTALE`; a nodeid handed out again gets a
fresh random generation, so an old handle resolves to a different file only
with probability 2^-32 (docs/design.md, "Generations").

After a crash the dead FUSE mount stays in place. Because dcfs's timeouts
never end, the kernel keeps answering what it had cached: a name it knew,
its attributes, a name it knew was missing, and reads through a file opened
before the crash. Everything that needs the daemon (a name it never saw, an
open, a directory listing, `statfs`) fails with `ENOTCONN`
(`DeadMountFactsTest` in `kernel_facts_dead_mount_test`). Unmount the dead
mount (`umount -l <mountpoint>`) and mount dcfs again; the next start
keeps the files the dead mount still holds open uncached until those
programs close them (above). `mount.dcfs` does not unmount
it for you. When dcfs is mounted over its own source this is mandatory, since
dcfs would otherwise try to open the dead mount as its source.

Only one dcfs may use a cache database at a time: dcfs takes an exclusive
lock on it at startup and refuses to start if another process holds it.
dcfs also refuses a database that was built for a different filesystem or
a different source directory; to start with a cold cache, delete it as
[Wiping the cache of one instance](#wiping-the-cache-of-one-instance)
says.

## Operations

### Checking a dcfs filesystem

`fsck.dcfs` is what `fsck(8)` runs for a `dcfs` fstab line (install it like
the other helpers, [Building](#building)); `fsck -A` runs it for a non-zero
sixth field, systemd does not (see [Running under systemd](#running-under-systemd): use
`0` there and run it by hand). It checks the cache database:

1. **The backing filesystem**: dcfs serves a directory, so there is no device
   to check; it notes that and goes on.
2. **The cache database**: that no daemon holds it (reported, never waited
   for), SQLite's `integrity_check`, the schema version, that every stored
   flag is 0 or 1, and the dirty set
   (every dirty row names an inode that exists, and a clean-shutdown flag
   goes with no file held open for writing). A dirty set left by a crash or
   by a clean shutdown is not an error: the next mount recovers or keeps
   it. A cache that is corrupt is **rebuilt, not repaired**: with `-a`, `-p` or
   `-y` the file (with its `-wal` and `-shm`) is deleted and one line on the
   standard error says that the next mount starts cold; with `-n`, or with no
   mode flag, it is only
   reported. Before a repair, unmount every dcfs mount of the source, or
   reboot, as before any deletion of the database
   ([Wiping the cache of one instance](#wiping-the-cache-of-one-instance)).
   A cache that could not be checked for another reason (its disk did not
   read, too little memory, somebody else has it locked) is never deleted:
   the line says what it was (status 8). Mend that and check it again. If the
   disk has a bad sector there, so that dcfs does not start and each check
   says the same, delete the cache by hand
   ([Wiping the cache of one instance](#wiping-the-cache-of-one-instance)):
   that loses no file of the source.
   While an earlier dcfs mount of the source still lives, which a program's
   open file keeps, a repair deletes nothing and says so (status 4).
   A cache of an older schema gets one line, that the next mount brings it up
   to this version's, or, one from before 0.3.0, that it starts it cold.
   A cache a newer dcfs wrote is not corrupt and never deleted. No
   cache file is nothing to check.

The exit status is `fsck(8)`'s: 0 no errors, 1 errors corrected (the cache was
rebuilt), 4 errors left uncorrected, 8 operational error (a database a daemon
holds or that could not be checked, no fstab line, no `dcfs.cache_db`), 16
usage, 32 cancelled; several are added together.

By hand, with the filesystem unmounted:

```bash
sudo fsck /data                  # the line in /etc/fstab, interactively where the type asks
sudo fsck /data -- -n            # report only: nothing is changed
sudo fsck /data -- -y            # repair; a corrupt cache is deleted
sudo fsck.dcfs -n -o dcfs.cache_db=/var/lib/dcfs/data.db /srv/raw/data
```

`fsck.dcfs` finds the line's `dcfs.` options through `findmnt --fstab` (from
util-linux), looking for the device `fsck` gives it; `-o OPTIONS` gives them
instead, for a device with no fstab line. A running instance holds its
database: unmount it first (`-n` still only reports that, status 8).

### Wiping the cache of one instance

Each instance has its own database, so wiping one touches nothing else.
Unmount the instance (and anything mounted inside it: `umount -R /data/sub`),
delete the database with its `-wal` and `-shm` files, and mount it again:

```bash
sudo umount -R /data/sub
sudo rm -f /var/lib/dcfs/sub.db{,-wal,-shm}
sudo mount /data/sub
```

Unmount every dcfs mount of the source first, without `-l`, or reboot. The
database also records the FUSE connections of its earlier mounts: after
`umount -l`, or once a daemon has died, a program that held a file open can
go on writing it through the old mount. A new cache does not know of that
mount, and can go on serving the size and times from before such a write.

For that reason dcfs refuses to start a cold cache in place of one from before
0.3.0 (the first start after that upgrade) while such a mount lives. A
mount detached with `umount -l` is in no mount table, and `stat` of a file
on it fails with `ENOTCONN`, so `lsof` and `fuser` may name nobody; the
refusal names the programs itself. It gives the connection's number in
`/sys/fs/fuse/connections` and then one line for each program found, with
all it holds, as in:

```text
PID 123 (name): an open file, its working directory
```

A program may hold an open file, a mapping, its working directory, its root
directory or a mount namespace that still has the mount. The refusal lists
ten programs and says how many more there are. It looks in `/proc`, asking
the kernel about each program's descriptors, mappings, working and root
directories and mount table, which sends no request to the dead mount's
daemon. It says so when it finds no program. Stop the programs it names,
or end their mount namespace, and start again. It cannot see a program in
another PID namespace, a mount namespace kept alive only by a bind mount or
an open namespace file, a file descriptor in flight on a socket, or a
working directory that only one thread of a program has. `fsck.dcfs`
refuses a repair while the mount lives, as above, and names the
connection but no programs.

The access times that dcfs stamped for directories and symlinks go with the
cache: `stat` then shows the backing filesystem's own, which may be older.
dcfs keeps them only in its cache because writing them to the backing
filesystem would spin its disk up in daily use.

The next start has a cold cache: the first listing of each directory reads
the backing disk again. Nothing is lost on the backing filesystem. NFS
clients holding handles from before the wipe get `ESTALE` (`EBADF`
from a held-open file once their state recovery has run), never a
different file; after the mount run `sudo exportfs -f` if the instance is
exported. A running instance holds its database open and locked, so wipe it
only while it is unmounted.

### After an out-of-band change

dcfs assumes nothing else changes the backing tree. If something did (a
restore, an administrator working on the raw filesystem, another machine
writing to an NFS export), dcfs notices only what a request it makes anyway
reveals, logs a WARNING saying `out-of-band change on the backing filesystem
(unsupported)` and adopts what it sees. Anything it answers from the cache
alone stays stale, and the kernel keeps serving the attributes and names it
already holds until it evicts them, which may be never: they do not expire.
A restart does not make dcfs re-read: a cleanly stopped instance trusts its
database.

To be sure, stop the change from recurring, then wipe that instance's cache
as above. Unmounting also drops the kernel's caches for it. If the change
was one you can name (a few files), the warnings in the log list the inodes
dcfs adopted; wiping is still the only way to know that it saw everything.

### Upgrading dcfs

A running dcfs keeps running the binary it started from, so installing a
new one changes nothing for the mounts that exist: the upgrade takes effect
for an instance when that instance is unmounted and mounted again.
`mount -o remount` is not that: it only toggles the dcfs mount's read-only
state (see [Remounting](#remounting)) and leaves the daemon in place.

```bash
sudo install -m 0755 bazel-bin/dcfs/main /usr/local/bin/dcfs.new
sudo mv /usr/local/bin/dcfs.new /usr/local/bin/dcfs
sudo umount -R /data
sudo mount -a      # or per instance, parents first
```

`/sbin/mount.dcfs`, `/sbin/mount.fuse.dcfs`, `/sbin/umount.fuse.dcfs`,
`/sbin/fsck.dcfs` (and `/sbin/umount.fuse`, if you chose it) are symbolic links to the
binary (see [Building](#building)) and need no change. Unmounting shuts the
daemon down cleanly (see "Shutdown, crashes and restarts"), so the cache is
kept, by a version with a newer schema than the database's too, which brings
the database up to its own at the first start, in one transaction. That is so
from 0.3.0 on: over a cache of 0.2 a newer version starts a cold cache
in its place (a WARNING says so),
but refuses to start while an earlier dcfs mount of the source still lives,
which a program's open file keeps after a dead daemon or `umount -l`.
A version refuses a database whose schema is newer than it knows (after a
downgrade, delete the database as
[Wiping the cache of one instance](#wiping-the-cache-of-one-instance)
says). Exported instances need `sudo exportfs
-f` afterwards (see "Exporting over NFS"). Programs using the mount have to
be stopped, or the unmount fails with `EBUSY`.

### What the log messages mean

The messages an administrator can see at the default level
(`dcfs.stderrthreshold=WARNING`), by their opening words. Errors are what
dcfs itself failed at; warnings are what it noticed or survived.

| Message | What it means and what to do |
|---|---|
| WARNING `inode N: out-of-band change on the backing filesystem (unsupported): ...; adopting the new attributes` | Something changed the backing tree behind dcfs and dcfs read the new state. Find the writer and stop it; to resynchronise everything, see "After an out-of-band change". |
| WARNING `... its handle now reaches a different object ...; forgetting it (ESTALE)` | The object a cached row names was replaced behind dcfs (an inode number reused). Clients holding it get `ESTALE`. Same cause and remedy as above. |
| ERROR `refusing OP on or inside the boundary stub ...` | A process used a stub (listing or creating inside it). Same remedy. |
| WARNING `FS_IOC_SHUTDOWN answered ENOTTY: this kernel has no process_vm_readv(2) (CONFIG_CROSS_MEMORY_ATTACH) ...` | The kernel lacks the option dcfs reads a shutdown's flag with; the ioctl is not forwarded. Build the kernel with it to forward `FS_IOC_SHUTDOWN`; nothing else needs it. |
| WARNING `the cache database X is on an ext4 mounted data=writeback, outside the cache's crash contract ...` | ext4 may show stale blocks of a file after a crash, and recovery can keep a commit the crash had lost. Mount it `data=ordered`, or move `dcfs.cache_db`. |
| WARNING `the cache database X is on an ext4 with no journal, outside the cache's crash contract ...` | Same risk. `tune2fs -O has_journal` on the unmounted filesystem, or move `dcfs.cache_db`. |
| WARNING `the cache database X is on a filesystem of type T, which the cache's crash contract does not cover ...` | T is the filesystem's name where dcfs knows it (`fuse`, `nfs`, `overlayfs`, `f2fs`, `ecryptfs`), else its `f_type` in hex. Only ext4 with a journal that orders data, xfs and btrfs are modelled (tmpfs warns not at all). Move `dcfs.cache_db` to one of them. |
| WARNING `the source is on a filesystem of type T, which dcfs has no choices of its own for and no tests on: it is served the generic way, ...` | At start: SOURCE is on a type other than ext4, xfs, btrfs and tmpfs (T is its name where dcfs knows it, else its `f_type` in hex). dcfs serves it with what any filesystem with a UUID and file handles must give, but has run no test on it, and a failure to write that the filesystem does not report to `fsync` cannot be seen: after a power loss the cache may name what the disk lost. Test the filesystem yourself before relying on it. |
| WARNING `no periodic sync point, and no access time of a listing, while the time cannot be read: ...` | The kernel, or a program that supervises dcfs (seccomp, a tracer), refused it `clock_gettime(2)`. Requests are served, but listings record no access time meanwhile, and the next periodic sync point comes with the first request after the call works again. Remove what refuses the call. |
| WARNING `could not tell whether the filesystem of the cache database X keeps the cache's crash contract: ...` | The check could not read the filesystem's facts (a call failed, or procfs or sysfs is missing); dcfs started unchecked. Check the requirement in "Requirements" by hand. |
| WARNING `the stop will not tell whether this mount is gone, ...` | At start: dcfs could not set up its question to the kernel (a call failed, or a security policy refuses `quotactl(2)`; the message ends with why). It serves as ever; a file closed right before an unmount may make the next start recover, and so read the disk. |
| WARNING `the last run did not shut down cleanly (... a crash or power loss / the daemon died; same boot); recovered N dirty cache entries` | At start: the previous run ended without its clean-shutdown record. "Dirty cache entries" are entries that may not yet be on the backing disk. dcfs forgot what it had cached about them (if only the daemon died: about those the run that died had changed or had itself just recovered) and re-read them from the backing filesystem. Nothing to do unless it recurs; then find out why the daemon dies (the kernel log, the syslog before the line). |
| ERROR `could not probe recovered inode N ...` | During that recovery the backing filesystem could not be read for an entry (printed for the first ten). The entry stays dirty and is re-checked on access. Check the backing filesystem's health. |
| WARNING `forgot N rows of objects removed by mutations the last run's end cut short`, or `forgot N rows of objects that are gone` | Recovery housekeeping after a crash; informational. The second comes after a scan of the whole cache, which the INFO line `there are some; reading every row of the cache for them` announces: a few seconds for millions of files. |
| WARNING `periodic sync of the backing filesystems failed, keeping N dirty rows; the last sync point that succeeded was D ago (while it fails the same way, at most one such line a minute): ...` (or `no sync point has succeeded since the start D ago`) | A sync of the backing filesystem, or of one file or directory, failed: the filesystem has errors, went read-only or is gone. Nothing is lost in dcfs (the entries stay dirty and cost a larger re-read after a crash), but nothing written through dcfs since D ago is known durable on the backing filesystem, and the dirty rows grow by one per file changed or first opened, deleted ones included (about 9 to 15 bytes each in the cache database, derived from SQLite's file format for ids below 2^28 and the row's `seq` below 2^31, not measured). Look at the kernel log. dcfs tries again after the next change; the first failure after a success, and one with another error than the last line's, is always logged; the same failure again at most once a minute. |
| WARNING `sync point: passed over N changed objects whose handles answer ESTALE, not known to be gone (...); their rows stay (said once of each)` | A sync point met entries a start had kept (the line above at that start), or others like them: dcfs cannot tell whether these files are gone, so it neither syncs nor forgets them. It costs their space in the cache; everything else was synced. If the files are there, check the backing filesystem's health. |
| WARNING `sync point: the data of inode N could not be written; its row stays dirty until the machine starts again: ...`, or `data of inode N was not written: ...; its row: ...` | A file's data (or, on a filesystem dcfs has no choices for, a directory's) did not reach the disk. In the first case dcfs's own sync was told, and tells the next `fsync` of each program that has or opens the file; in the second a program was told by its own write or `msync`, and dcfs heard of it when the file was closed. The file's size on the disk may be the old one. Look at the kernel log. |
| WARNING `the source's mount has lazytime, or its flags cannot be read: each file that changes gets an fsync of its own at a sync point` | At start, on ext4: a commit of the journal does not write the times that `lazytime` holds back, so each changed file is synced by itself, which sends the disk more flushes. |
| WARNING `no sync timer: ...` | The kernel gave dcfs no timer. Sync points then come only with requests, and one may wake a sleeping disk. |
| WARNING `recovery: kept N rows whose handles answer ESTALE, not known to be gone (...)` | At a start after a crash: dcfs could not tell whether these entries' files are gone, and keeps them, which costs their space in the cache and nothing else. The message ends with why; if a directory could not be read, check the backing filesystem's health. If directories `are left to list`, the start had listed 10,000 names (a directory counts as ten) and mounted instead of listing more: the next start after a crash goes on from there. A directory with more than 9,990 names never fits: the entries stay until a client has listed it, and until then each start after a crash may spend the same reads again (some 1,000 of a cold disk at most). Listing it once through dcfs (`ls`) ends that. |
| ERROR `... recording the rows of removed objects ...`, and the mount fails | At a start after a crash: the cache database refused to record what the line above keeps, as when its disk is full or fails (a full disk mostly fails the start sooner, at an earlier write of it). Nothing is lost, and the next mount recovers the same entries again; it fails the same way until the cause is gone. Free space on the cache's disk, or check it. |
| ERROR `the cache database's storage failed (...) ... dcfs discarded the cache, renaming it to X.poisoned (and its -wal.poisoned and -shm.poisoned), and stops ...` (with `sync point: fsync of the cache's WAL failed; dcfs discards the cache and stops: ...` before it when a sync point's fsync failed) | The cache database's disk failed an fsync of its WAL (an I/O error), or a write of a commit. Linux reports a failed writeback to one fsync only; later fsyncs return 0 (`Documentation/filesystems/vfs.rst:718`, Linux v7.3-rc7), while the pages it could not write may never reach the disk (`fs/ext4/page-io.c:114` and `:137`, Linux v7.3-rc7), and SQLite's recovery stops at the first WAL frame that is missing, so no later commit could be trusted to survive a power loss. The request that hit it got `EIO` (an `fsync` through dcfs, or a change whose first step failed); dcfs serves nothing more, renames the cache database, its `-wal` and its `-shm` to `*.poisoned` (replacing an older set) for a later look, and exits with status 32, leaving its mount dead (`Transport endpoint is not connected`). Check the cache's disk, unmount the dead mount (`umount -l MOUNTPOINT` if it is busy) and mount again: the next start makes a fresh cache. Delete the `*.poisoned` files when you no longer want them. If the line says the rename failed, unmount every dcfs mount of the source without `-l`, or reboot, and then delete the cache database and its `-wal` and `-shm` before mounting again. |
| ERROR `...: database disk image is malformed [...] [rus.har.mn/dcfs/status/errno='EIO'] ...` | SQLite could not read the cache database: its disk or filesystem refused a read (SQLite reports a read's I/O error as a malformed database; on Linux 6.6 to 6.14 an ext4 that hits an error under `errors=remount-ro` refuses every read after it), or the file is damaged. The request got `EIO`, as every request that needs the cache will. Fix the cache's disk and restart dcfs; if the database itself is damaged, unmount every dcfs mount of the source without `-l`, or reboot, and then delete it (the next start begins with an empty cache). |
| INFO `The daemon of an earlier mount (device M:N) is still shutting down (/run/dcfs/M_N.lock is locked); waiting for it to exit` | A mount got the device number an earlier mount had, and that mount's daemon is still finishing (closing its database). The new daemon waits for it, with no timeout, and goes on; the mount point is not served until then. Ctrl-C ends `mount`, not the daemon: `kill` it to cancel. See [Limitations](#limitations). |
| WARNING `clean shutdown incomplete, the next start will recover the dirty set: ...` | The shutdown could not record a clean stop: a file was still open for writing through the mount (a program may go on writing it through the dead mount), or the cache database's checkpoint or commit failed. The next start recovers by itself. |
| WARNING `the last run stopped cleanly, but (the machine rebooted meanwhile / the backing filesystem was mounted again meanwhile / a FUSE connection of an earlier run lives); recovered N dirty cache entries` | At start: the clean shutdown syncs nothing, so some changes may never have reached the backing disk: those entries are the N. dcfs forgot what it had cached about them and reads them again before it serves the mount. Nothing to do. |
| ERROR `inode N: answered with the ... the backing gave, but recording it in the cache failed; leaving it unknown: ...` | A read was answered from the backing filesystem, but the cache database could not record it (disk full or I/O error on the cache's disk). The answer is right; the next request reads the backing filesystem again. At most once a minute. Free space or fix the cache's disk. |
| WARNING `inode N: its attributes could not be read again; answered with what dcfs had: ...` | The backing filesystem failed a read (the message says how) that a lookup or a listing needed, and dcfs answered with what it knows: a name in a listing, or a directory on the way to a mount. A program that uses the object itself gets the error. At most once a minute. Check the backing filesystem's health. |
| ERROR `OP: the backing change happened, but recording it in the cache failed; leaving it unknown: ...` | The change is on the backing filesystem but the cache database could not record it (disk full or I/O error on the cache's disk). The entry is re-read later. Free space or fix the cache's disk. |
| ERROR lines that are a bare status (`INTERNAL: ...`, `RESOURCE_EXHAUSTED: ...`), logged once by the request that failed | A request failed inside dcfs, such as the cache database or running out of descriptors; the caller got an error. Errno answers like `ENOENT`, `ESTALE` and `EINTR` are not logged. The message carries the cause. |
| WARNING `could not raise RLIMIT_NOFILE ...` or `holding no descriptors on written files ...` | dcfs could not raise its open-file limit, or the limit is 16,384 or less, so it holds no descriptors on written files. It works, but the re-read of a written file's attributes waits for the next access and reads the disk (see the shared writable `mmap` limitation). Raise the hard open-file limit of the environment that runs `mount`. |
| WARNING `cache database directory ... is group- or world-accessible` / `... was mode 0644; tightened to 0600` | The cache holds metadata as sensitive as the source. `chmod 700` the directory; the file is fixed by dcfs. |
| WARNING `a remount of dcfs changes only the dcfs mount (dcfs.ro); ignoring the underlying mount's options ...` | A remount named native options; they were ignored. See [Remounting](#remounting). |
| WARNING `pid N: supplementary groups unreadable ...; using none` | A request came from a process whose groups dcfs could not read; it was checked without them and may have got `EACCES`. At most once a minute. |
| WARNING `pid N: capabilities unverifiable ...; using none` | A request came from a process other than root whose filesystem capabilities (such as `CAP_CHOWN` or `CAP_DAC_OVERRIDE`) dcfs could not vouch for, because the process exited first or a security module refused dcfs the look-up of its user namespace; the backing filesystem saw none of them, so the request may have got `EPERM` or `EACCES` where a native one would succeed. At most once a minute. |
| ERROR `cannot restore root's filesystem credentials after a request, poisoning the backing filesystem: ...`, then `The backing filesystem is poisoned: ...` | After acting as a caller, dcfs could not switch back to root (the kernel could not allocate the group list: memory is short). It touches the backing filesystem no more, fails the request in progress with `EIO`, serves nothing else and exits with a non-zero status, leaving its mount dead (`Transport endpoint is not connected`) for you to unmount, with a warning that says so; the next start recovers the entries that request left dirty. Look at the kernel log for memory pressure, then unmount the dead mount (`umount -l MOUNTPOINT` if it is busy) and mount again. |

A start that fails prints its reason on the standard error of `mount`, with
exit status 32 (or 1 for a usage mistake). The
common reasons:

- `Cache database X is in use by another dcfs process`: another instance has
  that database; two daemons cannot share one. After an unmount that did not
  wait for its daemon (see [Limitations](#limitations)) it is the old daemon,
  still finishing.
- `Cache database X was created for filesystem A, but SOURCE is on B; ...`,
  and `... for a different source directory ...`: the database belongs to
  another filesystem or directory
  (wrong `dcfs.cache_db`, or the source was replaced); delete it only if the
  new source is the intended one.
- `Cache database X was created for another NFS server or export ...`:
  SOURCE's root looks like the one the database is of, but nothing the cache
  holds has the change time it has on SOURCE. Two exports share an fsid;
  give each its own. Nothing in the database was changed.
- `SOURCE is on NFS, and ... directory_delegations says "Y", not N ...`: see
  "Network backings are not supported yet" above.
- `SOURCE's NFS server says nothing of the N objects ...`: the server may not be
  able to answer yet, as while it starts or before the exported filesystem is
  mounted on it. Look at the server and start again; do not delete the database
  for this. Only if SOURCE is another export than the one the cache is of is it
  the wrong database.
- `Cache database X is damaged, or not dcfs's: ...`: it holds a value dcfs
  never writes. Do as the message says
  ([Wiping the cache of one instance](#wiping-the-cache-of-one-instance)
  has the commands and the reason). Nothing in the database was changed.
- `... is not the directory dcfs opened as SOURCE`, and
  `... is another mount of SOURCE ...` (naming the flags): SOURCE's path was
  replaced, or a bind of it with other mount flags was made over it, between
  dcfs opening it and making its clone. Start dcfs again once SOURCE is as
  you want it. (A mount below SOURCE is no longer a reason to refuse: see
  [Instances, trees and boundaries](#instances-trees-and-boundaries).)
- `... is on a filesystem whose superblock is read-only under a read-write
  mount`: the filesystem went read-only after an error; unmount, check and
  mount it again.
- `dcfs.cache_db is required`.

## Testing

Supported file systems: ext4, xfs, btrfs.

Every test, unit tests included, runs as root inside a QEMU guest booted
from the project's own minimal kernel. There is no host-side test
execution: dcfs needs root, `open_by_handle_at`, `FS_IOC_GETFSUUID` and
FUSE passthrough, none of which a development host can be assumed to have.
Guests boot in about a second with KVM (QEMU `microvm`, direct kernel
boot), so `bazel test //...` is dominated by compilation, not booting.
`test/qemu/README.md` has the full details.

### One-time setup

1. Install `truncate` (coreutils; creates the scratch-disk images). QEMU,
   the mkfs tools, its qboot firmware and busybox are Debian trixie
   packages pinned to a snapshot and fetched by Bazel
   (`//third_party/debian`), and the test kernels are built by Bazel from
   kernel.org's releases (`//third_party/linux`); there is no host QEMU,
   qboot, busybox or manual kernel build step any more -- see
   `test/qemu/README.md`.
2. Get write access to `/dev/kvm`: `sudo usermod -aG kvm "$USER"`, then log
   in again. KVM is optional: without it QEMU falls back to software
   emulation (TCG), 2-9x slower (`DCFS_FORCE_TCG=1` forces this).
3. For `nfs_test` only, the small Debian root image it chroots into is
   built by Bazel from a pinned package set (`third_party/debian/scripts/
   mkrootfs.py`, with Debian's `mke2fs` and `debugfs`; no host tool, no
   root):

   ```
   bazel build //third_party/debian:rootfs
   ```

   See `third_party/debian/README.md` for the pin and package list.

### The `kvm` group and the Bazel server

The tests' QEMU processes benefit from `/dev/kvm` (without it they fall
back to TCG), and they inherit the groups of
Bazel's long-lived server, not of your shell. Join the `kvm` group and log
in again before the first `bazel test`; if a server was started without the
group, run `bazel shutdown` so that the next invocation starts one that has
it.

### Running tests

```
bazel test //...                                     # everything
bazel test //dcfs:metadata_cache_test                # one unit test
bazel test //test/qemu:write_test --test_output=streamed
bazel test --config=asan //dcfs:all                  # under ASan
bazel test --config=ubsan //dcfs:all                 # under UBSan
```

`--test_output=streamed` shows a guest's console as it runs. Afterwards,
each test's output is in `bazel-testlogs/<package>/<target>/test.log`, and
the guest's serial console (including dcfs's own log, for the end-to-end
tests) in `bazel-testlogs/<package>/<target>/test.outputs/serial.log`.

### What is tested

- **Unit tests** (`dcfs/*_test.cc`, Bazel macro `qemu_cc_test`): the
  SQLite wrapper, schema migration, the metadata cache, the backing layer,
  file handles, filesystem identity, the clone of SOURCE, the syscall
  wrappers (including fault injection through link-time wrappers), and
  status and errno handling. Tests that need real filesystem semantics get
  a scratch ext4 disk.
- **End-to-end tests** (`test/qemu/guest/*.sh`, macro `qemu_test`) run the
  real daemon against a scratch ext4 disk and check every result both
  through the mount and directly on the backing filesystem. Many of them
  also read `/sys/block/<dev>/stat` to prove that a warm metadata pass
  reads zero sectors from the backing disk, including after a restart:
  `readonly_test`, `passthrough_test`, `lifecycle_test`, `handles_test`,
  `setattr_test`, `create_test`, `rename_test`, `write_test`,
  `credentials_test`, `crash_test`, `power_test`, `release_leak_test`,
  `readdir_boundary_test`, `removed_test`, `boundary_test`, `names_test`,
  `nfs_test` and `boot_test`.
  [`docs/design.md`](docs/design.md#test-strategy) says what each one
  proves.
- **POSIX conformance**: `pjdfstest_test_<fstype>` runs all of pjdfstest
  (about 8800 checks, as root and as unprivileged users) through dcfs, in four
  shards of one guest each, and fails on any failure the backing filesystem
  does not have too (`pjdfstest_<shard>_native_test_<fstype>` runs the suite
  on the backing with no dcfs and checks its failures against a checked-in
  list). Today the runs with and without dcfs fail the same 28 checks on ext4,
  30 on xfs and 32 on btrfs, none of them dcfs-specific. See
  `docs/conformance.md`. Each shard is a few minutes.

Bugs get a regression test first: the test is shown to fail on the
unfixed code, then the fix makes it pass.

### Reproducible build

`bazel run //tools:reproducible_build` builds the shipped `//dcfs:main` and
`//man:dcfs.8` from two copies of the repository at different paths, in two
Bazel output bases (one with its own repository contents cache) and without a
disk cache, and fails unless the outputs are byte-identical (it prints the
strings that differ). CI runs it as the `reproducible` job. The binary builds
against a pinned glibc and Linux headers (the Debian sysroot of `@dcfs_llvm`,
step 7.1b) and the compiler runs on pinned libraries; the host's glibc, which
runs clang and lld, is what is left of the host, so the comparison should hold
across hosts as well (only one host has been measured).
They are identical with nothing special: the
toolchain redacts `__DATE__`/`__TIME__`, compiles with paths relative to the
execroot, and the man page carries no date.

### Coverage

```sh
bazel coverage --config=presubmit //...      # or a single test: bazel coverage //dcfs:status_test
```

Clang's source-based coverage (the pinned toolchain's `coverage` feature) of
our code (`dcfs/`, `bench/`, `tools/`; not the tests and not external
repositories), unit and end-to-end tests alike. The combined lcov report is
`bazel-out/_coverage/_coverage_report.dat` (`$(bazel info output_path)/_coverage/`);
a test's own is `bazel-testlogs/<package>/<test>/coverage.dat`. Render one
with `genhtml` if you want a browsable view. How it works: the guest runs the
instrumented binaries, which write `.profraw` files to `/cov`; `guest/init`
tars them onto an extra virtio disk, `run-qemu.sh` merges them
(`llvm-profdata`) and exports lcov (`llvm-cov`) into Bazel's `COVERAGE_DIR`
(`test/qemu/README.md`, "Coverage"). The profiles are written in LLVM's
continuous mode (`%c`, counters mapped into the profile file), so a daemon
that a test SIGTERMs or SIGKILLs still leaves a complete profile; only a guest
that is itself cut off (a power-cut test ending the VM) loses its processes'.
The report covers the small and medium tiers only (`--config=presubmit`):
the large and enormous tests, and the trace-validation tests, are not in it.
CI publishes it as the `coverage-lcov` artifact (dcfs, bench and tools only);
the gate below runs only there. The baseline (small and medium tiers) is
`dcfs/coverage_baseline.txt`: today 97.69% of the lines and 85.16% of the
branches of `dcfs/*.cc`.

The gate (step 8.1, `tools/coverage_gate.sh`, run by `.github/ci/coverage.sh`
in the CI coverage job only, not in the local tiers): `dcfs/*.cc` line and
branch coverage of the published report must not fall below the committed
baseline `dcfs/coverage_baseline.txt` (`lines 97.69` and `branches 85.16` today,
two decimals). Below it on either, the job fails with the numbers. Above it by 0.1
or more on either, the job passes and prints (and adds to the job summary) a
note, `raise dcfs/coverage_baseline.txt to X / Y`: the baseline only moves up,
in a later commit, and a rise never turns a push red (0.1 is the tolerance for
noise). That commit cites the run in its message, as `Coverage-run:` with the
two values and where the run is, and `gated_files_tool` (the
coverage-baseline check) refuses a change of the baseline at merge that
lowers a value or raises one to anything but a cited run.
`bench/` and `tools/` (`fhtest.c` and `testutil.c` are test helpers) are
printed, not gated. Self-check:
`//tools:coverage_gate_self_check_test` runs the gate over canned lcovs below,
equal to, within tolerance of and above a canned baseline (above passes with
the note).

## Continuous integration

`.github/workflows/ci.yml` runs the whole suite on GitHub Actions
(`ubuntu-24.04` runners) in the jobs below, the tiers of `test/qemu/README.md` and
the two sanitizer suites:

| Job | Runs | Needs |
|---|---|---|
| `presubmit` | `bazel test --config=presubmit //...` (small and medium), in 3 shards | `kernels` |
| `coverage` | `bazel coverage` of the small and medium tests, the lcov artifact and the coverage gate | `kernels` |
| `reproducible` | two builds of the shipped outputs in two output bases are byte-identical | `kernels` |
| `history` | the history gate (`//tools:history_gate`) over the pushed range, built at the range's start: commit messages, the coverage baseline, weakened tests, untagged dependents of the static analyzer and diff coverage; not the tests or the tree checks, which `fast` and the jobs above run | `fast` |
| `full` | the large and enormous tests (pjdfstest on all three filesystems), in 3 shards | `kernels` |
| `xfstests` | xfstests' generic tests against dcfs (`bazel run //tools:ci_test_driver -- --tag=xfstests-<fstype>`), one runner per backing file system (3 runners); not in `full`, `asan` or `ubsan` | `fast` |
| `asan` | `bazel test --config=asan` over every tier, in 3 shards | `kernels` |
| `ubsan` | `bazel test --config=ubsan` over every tier, in 3 shards | `kernels` |
| `noisy` | weekly (and `workflow_dispatch` with `noisy`): the suite with the quiet kernel's sysctls at the kernel's defaults and two vCPUs per guest, small and medium tests three times each, plus the mixed-fault sequences' long tail; failures are findings in the job summary, not a red run, but a test whose runs print different verdicts fails the job (`test/qemu/README.md`, "A noisy run") | |
| `osv` | the dependency scan ([OSV-Scanner](#dependency-vulnerability-scanning-osv-scanner)); also weekly | |
| `lock-drift` | weekly and on demand: re-resolves `tools/embeddings/requirements.in` and fails if the committed lock file changes | |
| `sanitizers-weekly` | weekly (and `workflow_dispatch` with `weekly`): `idle_long_test`, pjdfstest and `bench_full_test` under ASan and UBSan, left out of the per-push sanitizer jobs | |
| `xfstests-sanitizers-weekly` | weekly (and `workflow_dispatch` with `weekly`): the xfstests shards under ASan and UBSan on each backing file system | |
| `badges` | main only: commits the README's badge JSON to the `badges` branch (`.github/ci/badges.sh`) | `coverage`, `reproducible`, `full`, `osv` |

`full`, `asan` and `ubsan` run in parallel, nine runners in all (and the three
of `xfstests`, whose 23 shards per file system (`XFSTESTS_SHARDS`,
`test/qemu/BUILD.bazel`) would roughly double them: `ci_test_driver` leaves
the tag
`xfstests` out of their partitions, and the shards are incompatible with the
sanitizers; test/qemu/README.md, "xfstests (Phase 17)"), each with its
own cache key and a time limit (180 minutes; `asan` 240), so no suite's length bounds the others.
A shard is a deterministic partition of the suite's test targets
(`bazel run //tools:ci_test_driver -- --shard=I/N`: the tests of
`tools/ci_test_weights.h` by their seconds, the others by a hash of their
label, so an added test moves few others to a shard whose cache lacks them;
`//tools:ci_test_driver_test`), passed to Bazel
as explicit targets, so the
test-result cache applies per shard. The sanitizer shards skip the host-only
tests (`HOST_ONLY_COMPATIBLE`, `test/qemu/README.md`), which leaves 215 test
targets (2026-10-17:
`bazel run //tools:ci_test_driver -- --config=asan --shard=I/3 --list`), 72,
72 and 71 per shard. `full`'s 56 large and enormous targets are 19, 19 and 18
per shard (small and medium are `presubmit`'s). The same command without
`--config=asan` prints which targets a shard holds.

`presubmit` is three shards because one job did not fit its limit: run
49463938087 (2026-12-15) had 1458 of its 1487 tests done when the 150 minute
limit cancelled it (and a cancelled job saves no cache, so the next push
starts as cold). It spent 3 minutes setting up and about 46 building before
the tests flowed, then ran 13.2 tests a minute at two test jobs: 105 minutes
for the last 1383, so a single job needs about 160. A shard has a third of
the tests (about 496 targets each, within 6% of each other in measured
time): about 86 minutes, 91 with the cache saves, for 3 runners, 258 runner
minutes against the 160 of one job.

Expected wall time per shard (2026-10-08, for the shards as dealt then: the serial sum of the targets'
measured times on a shared 4-core machine at two test jobs, divided by 1.5 for
the runner running two guests at a time; the sanitizer builds are cold in every
run: fetch 24 min and build 20 min, measured on GitHub): `full` 46, 52 and
55 min of tests serial, so 31, 35 and 37 min, 80 min with the cold part;
`asan` 61, 62 and 46 min serial, 2.5 to 3 times under ASan except the ACE and kill tests of step 11.2, which take the same under ASan as plain (`fault_ace_fs_test_xfs`: 227 s under ASan, 199-247 s plain), so 89-105, 96-114 and 71-84 min, and 116-159 min with the cold part, against a limit of 240 min; `ubsan` about 1.5 times plain, 60 min and 105 with
the cold part, limit 180. ACE target a (568 s plain, 182 sequences) is the
longest single test of its shard after `bench_full` (761 s) and `idle_long`
(691 s). Each shard uploads `test-logs-<job>-<shard>` on failure. Dealing by
index modulo 3 balances the counts, not the time: a fourth `asan` shard would
cut its wall to about 120 min at the price of another cold 45 min of runner
time, but a cost-weighted deal (a file of measured times) would balance better
than another shard; neither is done until a `cold` run measures the shards.

- **Caches.** Bazel's disk cache, repository cache and Bazelisk's download
  are restored and saved with `actions/cache`, even when tests fail (the
  kernel build takes half an hour). The disk cache is content addressed, so
  a pin change invalidates only the actions whose inputs changed; the keys
  end in the commit and fall back to the newest entry of the same job. The
  repository cache (the downloaded archives) has its own key, the hash of
  `MODULE.bazel.lock`; the extracted repositories (13 GB) are never saved,
  except the extracted LLVM toolchain (`@dcfs_llvm`, 0.58 GB compressed),
  whose unpacking took 3 to 8 minutes per job: it has its own key (the hash
  of `MODULE.bazel`, the lock file, `.bazelversion` and `third_party/llvm/*`),
  is saved on a miss only, and a stale entry is refetched, never trusted
  (Bazel checks the repository's marker).
  The coverage, reproducible and mutation jobs save no disk cache.
  Pilot: the nightly `manual-nightly (plain)` job also keeps its disk cache
  (compiled files and test results) in a workflow artifact, which does not
  count towards those 10 GB: after its tests it uploads what was new or used
  (3 days, never from a pull request or a cancelled job), and the next run
  unpacks the newest artifact of a run of this repository on `main`
  (push, schedule or dispatch) and no other, on top of the actions/cache
  restore. The `cold` input skips both. See `tools/disk_cache_artifact.h`.
- **Cold runs.** Caches are evicted (10 GB per repository, seven days idle)
  and a lock-file change starts from nothing, so every job's limit covers
  the cold path. Measured on this 4-core machine at load 18 (2026-10-07):
  fetching every repository with empty caches took 24 minutes (2.4 GB
  downloaded, 13 GB extracted, the LLVM tarball being 1.9 GB of it), our C++
  build about 20 minutes, a `//dcfs:main` build alone 6 to 10; the
  limits in `ci.yml` are twice those estimates, with the estimate and its
  date beside each. `workflow_dispatch` has a `cold` input: with it every
  job restores and saves no cache, to run the cold path on purpose.
- **Where the time goes.** Every job that runs Bazel at length writes its JSON
  trace profile (`--profile`) and uploads it, success or failure, as the
  `bazel-profile-<job>[-<shard>]` artifact: `coverage`,
  `osv` (its fetch), `reproducible` (one profile per build), each shard of
  `presubmit`, `full`, `asan` and `ubsan` and each backing file system of `xfstests`. The test jobs add Bazel's compact execution log
  (`<job>.execlog.zst`; 0.9 MB for a warm small-tier run, not measured cold).
  The nightly mutation rotation starts a Bazel per mutant and writes none.
  `tools/ci_profile.py` (`bazel run //tools:ci_profile --
  <profiles>`; unit tested) sums a profile into total wall, repository
  fetches, the `@dcfs_llvm` extraction, third-party builds, our compile and
  link, test execution and the critical path, and `.github/ci/profile.sh`
  appends that table to the job's summary, so a run shows the breakdown
  without a download. To measure the cold path, dispatch the workflow with
  `cold` set (above) and read the tables.
- **KVM.** `.github/ci/prepare.sh` makes `/dev/kvm` usable if the runner has
  one (public repositories' standard Linux runners do; private ones do
  not) and the tests log which accelerator they used. Without KVM the tests
  run under TCG: `bazel test` gets longer timeouts (`--test_timeout`:
  7200 s for each of short, moderate, long, eternal: the classes are
  KVM's and TCG is unmeasured, so each keeps the old ceiling, and the
  guest's share follows; Phase 5.1 measured pjdfstest
  on ext4 at 3502 s) and pjdfstest runs on
  ext4 only (about 3500 s per filesystem under TCG, and xfs and btrfs have
  the other tests' variants); `.github/ci/prepare.sh` sets the timeouts and
  `ci_test_driver` leaves those two out.
- **Failures** upload every test's `test.log`, `test.xml` and `test.outputs/`
  (the guest's serial console) as the `test-logs-<job>` artifact.
- **Kernels.** Every test boots our own kernel (`//test/env:kernel`, series
  6.18, built from kernel.org's release by `//third_party/linux`); the tests
  that need the minimum supported kernel run on `//test/env:kernel_6_12`
  (`test/env/BUILD.bazel`, `docs/design.md`, "Test against the minimum
  supported kernel").
- **Host tools.** `.github/ci/prepare.sh` installs the packages of
  [Host requirements](#host-requirements) explicitly and the pinned
  Bazelisk (sha256-checked).

### Running CI locally with act

The workflow is developed with [nektos/act](https://github.com/nektos/act),
which runs its jobs in containers that resemble GitHub's runners, so it can
be iterated on before anything is pushed. `act` and the runner image are
pinned (`third_party/act/README.md`):

```
bazel run //third_party/act -- -j presubmit   # also full
```

The job container gets `/dev/kvm`, so the QEMU tests run there as on a
hosted runner. Because the container has only what a fresh runner has, a
build or test that quietly depends on this machine's tools fails there:
running the `full` job under `act` is how the host requirements above were
found. Run it again after adding a tool or a test.

### Dependency vulnerability scanning (OSV-Scanner)

The `osv` CI job (every push to `main`, every pull request, and weekly on
Mondays, so new advisories reach unchanged pins) scans with the pinned
`osv-scanner-action` (`tools/sbom/README.md`). Only what the dcfs binaries
**ship** gates the job; everything else is scanned for information.

**Gated: the shipped dependencies**, the external repositories of the Bazel
dependency graph of `//dcfs:main` (`//dcfs:linked_deps`;
`bazel test //tools/sbom:sbom_test` fails when a linked repository has no entry
in `tools/sbom/pins.json` or a test-only one is linked): abseil-cpp, gloop (a
dependency of abseil-cpp) and SQLite, each pinned with the upstream git commit
of its release tag (`sbom.py verify-commits`, run by the job, checks the tag
still points at that commit). The binaries also contain the pinned toolchain's
static C++ runtime (libc++, libc++abi, libunwind, compiler-rt's builtins from
llvm-project 22.1.8), listed under `toolchain_runtime` in `pins.json`, and the
glibc startfiles (`Scrt1.o`, `crti.o`, `crtn.o`) that every dynamic link takes
from the toolchain's Debian sysroot (`libc6-dev`, under `shipped_debs`, scoped
to those files by `tools/sysroot_objects.txt`; the rest of glibc is the
installing host's, linked dynamically, F1627). OSV matches that package by name,
so the job also scans `shipped-debs.cdx.json`, and that scan gates too. The
sysroot's glibc is Debian 13's (trixie, 2.41-12+deb13u6); OSV holds records
against it, none fixed in trixie, and `osv-scanner.toml` ignores each by id with
one reason (it is about glibc code outside the startfiles; the config cannot
scope an ignore to a file) and an expiry date, so a new record fails the job.
The job fails on any finding in the git-commit scan that `osv-scanner.toml` does
not ignore; an ignore needs a reason and an expiry date, and an expired or
unexplained ignore fails the job. A self-check step scans a deliberately old
libfuse (3.2.0, CVE-2018-10906; `tools/sbom/testdata/`) with the very same
invocation and fails the job if the scanner reports nothing.

**Informational, never gating: the test-only dependencies** (the Debian
test image, kernel, QEMU, busybox, e2fsprogs, xfsprogs, btrfs-progs,
util-linux, urcu, inih, dtc, pjdfstest, googletest, google_benchmark,
TLA+ tools, act, Bazelisk, the Bazel rule sets). Their SBOM
(`testonly.cdx.json`) is scanned and the findings are printed in the job log,
but the step cannot fail the job.

Run it with `bazel run //third_party/act -- -j osv`.

How OSV matches each shipped project (observed with osv-scanner v2.6.0 and
`api.osv.dev`, 2026-10-06). OSV has no package ecosystem for C/C++
libraries: a `pkg:github/...` or `pkg:generic/...` purl in an SBOM, even with
a commit as its version, reports nothing. What OSV does hold for these
projects are advisories with `GIT` ranges (a repository URL and the commits
that introduced and fixed the bug), matched against a commit. osv-scanner
takes a commit only from a git root, so the job writes one detached git root
(`.git/HEAD` naming the commit, nothing else) per shipped project and scans
those with `scan source --include-git-root`. Proof that this path works:
libfuse 3.2.0 (commit `cfdca8c6...`) is reported as CVE-2018-10906 (libfuse
is no longer a dependency of dcfs: it is the scanner's self-check input).
What OSV holds per project:

| Shipped project | Matched by | OSV advisories for it today |
|---|---|---|
| SQLite 3.53.4 | git commit of the `sqlite/sqlite` GitHub mirror | yes, many (19 for 3.30.0); OSV's ranges name the `github.com/sqlite/sqlite` mirror of the fossil repository |
| abseil-cpp 20260817.0 | git commit | one (CVE-2025-0838). It is matched for commits on the main branch's history only: the release tags of older LTS branches (`20240116.0`, `20240722.0`) were *not* reported although CVE-2025-0838 affects them, so a vulnerable LTS pin would be missed; the pinned release is a newer one |
| gloop 20260708.rc1 | git commit | none (the repository is new; the scan matches when an advisory appears) |
| glibc 2.41-12+deb13u6 (the startfiles only, from the sysroot) | Debian package `glibc`, release trixie | the Debian tracker's advisories, fixed ones by the `+deb13uN` revision (all ignored by id with expiries, since none is about the startfiles) |

Not covered, by construction: a vulnerability OSV does not hold with a `GIT`
range (the scan reports what OSV holds; nothing is checked against NVD or
CPEs here).

The test-only dependencies are matched as before: the **Debian packages**
(`pkg:deb/debian/<source>@<version>`) against Debian's security tracker; the
other test-only pins (kernel, QEMU, busybox, ...) carry `pkg:github` or
`pkg:generic` purls that OSV does not match, and are listed in the SBOM for
completeness only. Several of those programs are also in the Debian rootfs,
whose copies are scanned.

## Design overview

dcfs is layered so that exactly one module touches the backing filesystem
for request work:

```
kernel FUSE <-> session_loop.cc -> fuse_dispatch.cc -> DirCacheFS
  (/dev/fuse, INIT, DESTROY)                      (dir_cache_fs.cc)
                                  |                    |
                                  v                    v
                        backing (backing.cc)    cache (metadata_cache.cc)
                        syscalls on the          pure SQLite, no syscalls
                        backing filesystem
```

**Identity.** Every backing object dcfs has seen has a row in the cache.
The row id is the FUSE node id, is never reused, and carries a random
32-bit generation; `st_ino` shown to users is the backing inode number.
A row is tied to its backing object by the filesystem's UUID, the inode
number and generation, the file handle bytes and the birth time. dcfs
holds no paths after startup: it reaches objects by reopening stored file
handles and reaches children with `openat` relative to a directory
descriptor. That is what allows mounting dcfs over its own source.

**Explicit states.** Every cached fact is present, absent or unknown, and
a directory listing is either complete (a name without a row is absent) or
not. A lookup in a directory whose listing is not complete lists the whole
directory once, and a name left unknown in a complete one (by a change or a
failed change) is probed alone (`docs/design.md`, "Population policy"); after
that, the directory is served from the cache.

**Write-through in three phases.** Every mutation (1) marks what it is
about to change as unknown and records the affected inodes in a durable
dirty set, committed with an fsync of the WAL; (2) performs the backing
syscall, as the calling user where that matters; (3) records the new
state. A crash at any point leaves at worst unknown entries, which the
next start reads again. Sync points (making sure that what mutations changed
is on the backing's disk, and taking it out of the dirty set; then an fsync of
the cache's WAL, if anything was cached since it was last made durable) run
after a change, no sooner than the kernel's own writeback, never at shutdown,
nor at a start, except the first one of a fresh cache; an `fsync` through dcfs
is the
backing filesystem's own fsync, with the cache made durable too, and no
sync point. A clean shutdown leaves the dirty set as it is: the next start
on the same boot over the same mount of the backing filesystem keeps it,
and any other start forgets everything still in it, as a start after an
unclean shutdown does. This bounds what a power loss costs to re-reading
the entries changed in about the last minute, or more if dcfs was restarted
often (on ext4, also the last ones changed, until dcfs changes something
again), and what was cached in the last few seconds before its
last request. A file that was only read is in the dirty set too, for its
access time only: on a `lazytime` mount that alone makes no sync point run until
the kernel's own dirtytime expiry (12 hours by default,
`fs/fs-writeback.c:64`, Linux v7.3-rc7), and after a crash it costs only that
file's attributes. A new
file or directory is created dirty until it is known durable, like a real
filesystem's: a crash before then re-checks it at the next start (and
forgets it if the backing filesystem lost it), and writing to a file just
created costs no extra fsync of the cache's WAL.

**File contents** go through FUSE passthrough: the kernel reads and writes
its own backing file, opened with the caller's flags, and dcfs registers one
shared descriptor per inode to name it. While a file is open for writing,
its cached attributes stay unknown and are answered from a `statx` of the
open file.

**Future.** The code is deliberately synchronous and single-threaded
today, but follows rules (an explicit context everywhere, no transaction
spanning a backing syscall, guarded cache fills) so that it can move to
C++ coroutines over io_uring.

[`docs/design.md`](docs/design.md) covers all of this in depth: goals and
assumptions, the identity model, the full schema, the write-through and
recovery protocol, concurrency, and the test strategy.

## Limitations

- **An unmount that does not go through the unmount helper does not wait for
  the daemon.** The kernel does not wait for the daemon of a plain FUSE mount
  (it sends FUSE_DESTROY and waits for the answer only for `fuseblk` and
  virtiofs: `fs/fuse/inode.c:1964`, `:1936` and `fs/fuse/virtio_fs.c:1558`,
  Linux v7.3-rc7), so `umount -i`, `fusermount -u`, a program calling `umount2`, a
  plain `umount PATH` without the optional `umount.fuse` link (see
  [Building](#building)), and an installation without any link return while
  the daemon is still closing the cache database, for a moment. A `mount` of the
  same instance in that moment fails with
  `Cache database ... is in use by another dcfs process` (exit status 32),
  and for a mount that
  `local-fs.target` requires (any fstab line without `nofail`) a failed start
  at boot or restart sends systemd to emergency mode. Wait until the daemon has
  let go of its database (`flock <the cache database> true` blocks until then;
  Ctrl-C ends the wait) before mounting. `umount.fuse.dcfs` removes the race
  for the unmounts that use it (systemd's mount units, `umount -c`, and plain
  `umount` with the `umount.fuse` link).
- **dcfs aborts if it is refused `CLOCK_REALTIME`.** Each log line takes its
  time from Abseil, which ends the process when that read fails. No kernel dcfs
  runs on refuses it; a seccomp policy of the administrator's could.
- **The helper does not wait when it cannot know the daemon is stopping.**
  `umount -l` detaches at once as it promises (the daemon exits when the last
  user lets go, which may be never for a busy mount); an unmount that leaves
  the filesystem mounted elsewhere (a bind mount or a copy in another mount
  namespace, `umount -r` on a busy mount) did not stop the daemon, so there is
  nothing to wait for; and `umount -N` (another namespace) and a machine
  where `fusectl` (`/sys/fs/fuse/connections`) is not mounted do not wait
  either. A wait that is expected and does not end (a daemon stuck in the
  kernel on a dead backing disk) ends with Ctrl-C, or when systemd's stop
  timeout kills the helper; there is no timeout of dcfs's own.
- **After a killed daemon, the helper's return means it has stopped, not
  that its cache database is free.** The kernel lets go of a killed
  process's files one at a time, so for an instant after the daemon's lock
  file in `/run/dcfs` is free (when the helper returns) its cache database
  may still be locked, and a `mount` of the same instance in that instant
  fails with `Cache database ... is in use by another dcfs process`; run it
  again. The daemon will not touch the database again (russ, 2026-12-12: "I
  still think flock is safe ... it's guaranteed to not do anything with the
  database, which is the real thing it's protecting"). A daemon that stops in
  order lets go of its database before it exits, and a start after the
  helper's return finds it free.
  Without `fusectl`, then, a mount of the same cache database started right
  after an unmount can find the earlier daemon still finishing and fail with
  "cache database ... is in use by another dcfs process"; run the mount again
  once it has exited. dcfs works without `fusectl`; it works better with it,
  and systemd mounts it whenever the fuse module loads. The limitation goes
  when the kernel can tell the daemon to finish before `umount` returns
  (`docs/plan/notes/kernel-patches.md`, patch 6).
- **A mount started while the daemon of an earlier mount with the same device
  number is still shutting down waits for it.** The daemon of a new mount
  takes its lock after the kernel's mount exists, so for that long the mount
  point is mounted and not yet served: requests block, and `mount` does not
  return. Ctrl-C ends the `mount` command and leaves the daemon waiting (it
  finishes starting when the earlier daemon exits; `kill` it, or `umount -l`
  the mount point, to cancel). If the new mount point covers something the
  earlier daemon needs to finish (another instance's cache directory, or
  `/run/dcfs`, where its lock file is), the two wait for each
  other: the new daemon for the old one's exit, the old one for a path the
  unserved mount hides. Ctrl-C, or systemd's start timeout, breaks it. Keep
  cache databases and `/run/dcfs` out from under dcfs mount points.
- **A POSIX ACL longer than a page (over 511 entries, with 4 KiB pages) is
  `E2BIG`.** The kernel's FUSE client asks for an ACL with one page of room,
  so every check of permissions that needs a longer one fails, root's too,
  and none can be set through dcfs. xfs and btrfs can hold such an ACL, made
  on the backing filesystem itself; ext4 cannot, unless it was made with
  `ea_inode` (`test/qemu/guest/caller_capabilities_test.cc`:
  `AnAclLongerThanAPageIsE2bigOnlyThroughDcfs`).
- **File names are bytes, but only the logs show them escaped.** dcfs
  treats names, symlink targets and xattr names as unmodified bytes (any
  byte but NUL, and `/` in a name; no normalization, no case folding, no
  text decoding), and whatever the backing filesystem accepts or rejects
  (255-byte names, 4095-byte symlink targets, 1023 on xfs) it accepts or
  rejects the same way. Wherever dcfs prints one in a log line or error
  message it escapes it (`\n`, `\xff`; see `dcfs/escape.h`), so a name
  with a newline cannot forge a log line. The escaping of mount points and
  sources in `mountinfo`, `/etc/fstab` and `exports(5)` text (octal
  escapes) does not exist yet: it arrives with the NFS export tooling
  (plan phase 15). The paths given on the command line (SOURCE, the
  mount point, `dcfs.cache_db`) are not escaped in startup messages yet.
- **Setuid and setgid bits on writes follow the backing filesystem, with
  some gaps.** A write, fallocate, copy_file_range, truncate or chown
  through dcfs clears setuid and setgid as the backing filesystem would
  for the caller, by its `CAP_FSETID` as the kernel sees it: on a write,
  fallocate, copy_file_range or truncate, root without it loses the bits,
  and a non-root process that holds it keeps them. A chown clears setuid
  from anyone, and setgid where the file is group-executable; it keeps
  setgid on another file exactly where the caller holds `CAP_FSETID` or
  is in the file's group. The gaps:
  while a setuid or setgid file is open for writing, `chown(path, -1, -1)`
  by someone who does not own it succeeds and clears the bits, where the
  backing filesystem refuses it with `EPERM`, and root's clears setgid
  from a file without group execute in a group root is not in, where the
  backing filesystem keeps it; if a setuid or setgid file open for
  writing has file capabilities (`security.capability`), root's
  `chown(path, -1, -1)` keeps the setuid or setgid bit where the backing
  filesystem clears it: this one is the unsafe direction, and dcfs leaves
  it for the kernel fix (FUSE forwarding the kill bits). Without a
  writable open, a non-owner's `chown(path, -1, -1)` of a
  setuid or setgid file with file capabilities removes the capabilities
  and then fails with `EPERM`; the backing filesystem fails it before it
  touches them. While a setgid file without group execute is open for
  writing, a `CAP_FSETID` holder's `chown(path, -1, -1)` of it clears
  setgid where the backing filesystem keeps it: a `chown(path, -1, -1)`
  of a file held open for writing is still taken for a write's removal.
  And a caller that dcfs cannot confirm from `/proc` holds `CAP_FSETID`
  (a process outside dcfs's pid namespace, a kernel service such as nfsd
  acting for a client) is taken to lack it: writing a file with file
  capabilities, it loses the bits even where the backing filesystem would
  keep them, and as root, its chown of a setgid file without group
  execute, outside the file's group, clears setgid where the backing
  filesystem would keep it.
  A root that holds `CAP_CHOWN` and not `CAP_FOWNER`, and that dcfs cannot
  see, can chown (by any call: `chown`, `fchown`, `lchown`, `fchownat`) a
  setuid file of another user, or a setgid one whose bit the chown clears:
  it succeeds and clears the bits, where the backing filesystem refuses it
  with `EPERM`. dcfs cannot see a process outside its pid namespace, so
  this takes a dcfs that runs in a pid namespace of its own, as in a
  container, and a caller outside it, on the machine or in another
  container; a container below dcfs's pid namespace is seen. Running
  dcfs's container in the machine's pid namespace (`--pid=host`) avoids
  it. It does not help where a security module hides the caller from dcfs.
  Linux 7.3 can mount an overlayfs with mapped user ids, and dcfs cannot
  tell what a root without `CAP_FOWNER` does through one from what it does
  on dcfs itself. So where such an overlayfs is in that root's mount table
  (`/proc/PID/mountinfo`), its chown of another user's setuid or setgid
  file directly on dcfs succeeds and clears the bits, as above. And where
  it uses such an overlayfs that is not in that table, a chown that the
  overlayfs allows it fails with `EPERM`, if the file's owner on dcfs is
  another user: by a descriptor from another container, by one from
  outside the root directory that it has changed to since (`chroot`), or
  by one of an overlayfs that is open but mounted nowhere. Both end with
  a kernel fix (FUSE asking for the owner itself).
  dcfs needs a kernel with
  `FUSE_CAP_HANDLE_KILLPRIV_V2` (Linux 5.11 and later) and refuses to
  mount without it (`docs/design.md`, "Caller credentials").
- **A caller's capabilities reach the backing filesystem only where `/proc`
  vouches for them.** dcfs makes most backing calls as the caller (its
  fsuid, fsgid and groups), which takes every filesystem capability
  (`CAP_CHOWN`, `CAP_DAC_OVERRIDE`, `CAP_DAC_READ_SEARCH`, `CAP_FOWNER`,
  `CAP_FSETID`, `CAP_MKNOD`, ...) out of dcfs's effective set; for a caller
  other than root it raises again exactly the ones the caller's
  `/proc/<tid>/task/<tid>/status` shows in its effective set, so that the
  backing filesystem decides as it would natively. Where `/proc` cannot
  vouch for them dcfs raises none, and the request may get `EPERM` or
  `EACCES` where a native one succeeds: a caller in a user namespace other
  than dcfs's, even one whose namespace capabilities the kernel would
  count over the file, but for a chmod, where dcfs counts them too; and a
  caller acting under overridden credentials (nfsd serving a client,
  overlayfs acting as its mounter, an io_uring worker), which may be
  refused, since its status can show credentials other than the ones the
  request carries. So an overlayfs mounted inside a user namespace over dcfs
  gets `EPERM` for a chmod of a file of another of the namespace's uids.
- **With dcfs chrooted in a directory closed to others, the ACL of a FIFO, a
  socket or a device cannot be set or removed by its owner.** Unless the
  owner may search the daemon's root directory, the `setxattr` or
  `removexattr` gets `EACCES`: Linux 6.12 has no such call by an `O_PATH`
  descriptor, so dcfs makes it as the caller by `/proc/self/fd`, a path that
  begins at that root.
- **A backing filesystem that stops taking writes holds the whole daemon.**
  With the backing filesystem frozen (`fsfreeze -f`, an LVM or storage
  snapshot, a hung network mount), a change through dcfs blocks in its
  backing syscall, and since dcfs serves one request at a time, so does
  every request behind it, a read of cached state included: nothing is
  served until the thaw, and a signal to the waiting process cannot help (the
  daemon is inside the syscall; the interruption points before it have
  passed).
  Measured (`//test/qemu:fault_freeze_test`, `test/qemu/README.md`): while
  nothing is held, a frozen backing filesystem does not stop reads: stat,
  listings of cached directories, lookups, opens and reads (including
  passthrough reads) are answered, and a write through passthrough blocks
  its client in the kernel, not the daemon. A change made during the freeze
  completes after the thaw and what dcfs then serves is the backing
  filesystem's. `SIGTERM` while frozen shuts the daemon down at once (the
  shutdown makes no request to the backing filesystem); with a change
  held it waits behind it, and the next start recovers the dirty entries.
  A sync point during a freeze, a program's or a periodic one, keeps no request
  waiting; on ext4 what it synced leaves the dirty set with the first change
  after the thaw (`//test/qemu:frozen_sync_test_ext4`).
- **A backing device that fails is met, not hidden, but a lost write can
  leave a stale size until a restart.** When the backing device fails reads
  or writes, a change through dcfs returns the filesystem's error (EIO, or
  EROFS once ext4's journal has aborted), nothing is recorded as having
  succeeded, and after the device recovers the same operations work
  (`//test/qemu:fault_recover_test`, `test/qemu/README.md`, "Fault
  injection"). This differs from the backing filesystem: once that has failed,
  btrfs lists nothing, while dcfs still lists the directories it has cached
  in full and still gives the file details it has cached (russ, 2026-12-25:
  "Yes that's fine"). On xfs and
  btrfs an inode the device cannot read makes the backing filesystem answer
  "stale handle"; dcfs then looks the name up in its directory and replies EIO
  while the name is still there, keeping what it cached (step 11.3b). One
  limit: a write through passthrough whose write-back later fails loses its
  pages in the backing filesystem, which then reports its old size once it
  re-reads the inode, while dcfs keeps serving the size it read earlier. Once
  dcfs knows of the failure, the file stays in the dirty set until the machine
  starts again: the kernel tells of it once, so no later sync could show that
  the size is on the disk. The writer is told by its `fsync` (EIO); a writer
  that never calls it is not told by anything, as on any filesystem. Each open
  is told once, as natively, also of what only dcfs's own sync was told ("Who
  is told of a failed write", below). On btrfs the kernel itself warns when it
  cannot read a cold inode (`DISABLED_BTRFS_FAILED_INODE_READ_WARNS`,
  `//test/qemu:fault_recover_btrfs_unpinned_test`; a kernel bug, the test
  tolerates exactly that warning).
- **Who is told of a failed write** is as natively, each open file once, by its
  next `fsync`, but in these cases:
  - Told once more than natively: after an `O_SYNC` or `RWF_DSYNC` write or an
    `msync` that failed, whose program was told, the next program to open and
    `fsync` the file hears `EIO` once. And on a filesystem type dcfs does not
    know, a `close` of a file open for writing may answer `EIO` for a write that
    dcfs's own sync found failed, where natively no `close` there does.
  - Not told: what dcfs alone had been told is forgotten when the daemon is
    killed between the kernel's answer and its own record of it, and when dcfs
    is started again over another mount of SOURCE (a new bind mount of a
    filesystem that stayed mounted). That of a file whose last name is gone is
    dropped at its last close: a program that opens it again through an
    `O_PATH` descriptor it kept hears nothing.
  - A program that was told itself knows that its data failed. What dcfs may
    then hold wrongly, after a crash of the machine, is the file's size and
    times, and only where dcfs did not hear of the failure: a shared writable
    mapping that outlives the file's last close, whose failure an `msync`
    tells of after it; SOURCE on overlayfs, where the error stays with the
    file of the layer below; and ext4 without a journal, where the `fsync` of
    a new file writes its directory too and may be told of that one's failure
    in its place (`fs/ext4/fsync.c:ext4_sync_parent`, Linux v6.18).
- **On a filesystem dcfs has no choices for, and ext4 without a journal, the
  dirty set can grow until a reboot.** There a directory's failure to be written
  is told once too, so after a crash of the daemon alone every directory in the
  dirty set stays in it, with what changes below it, until the machine starts
  again: nothing is served wrongly, and the start after a power loss reads more.
  A program's own sync (`DCFS_IOC_SYNC`) takes nothing out of the dirty set
  there.
- **Interrupting a request is prompt only between backing syscalls.** A
  signal to a process waiting on dcfs (Ctrl+C, `timeout`, even `kill -9`)
  ends the wait with `EINTR` at dcfs's next interruption point, just
  before its next backing syscall: within about a second while dcfs lists a
  large uncached directory on a slow disk. A change past its backing
  syscall takes at most a few more short backing operations (a new name's
  probe, a refresh of attributes); a lookup may still refresh its answer's
  attributes; a directory being read into the cache may finish its current
  batch of up to 16 names and then answer. An `ls` interrupted once the
  directory is read gets the entries it has, at least one, as a short
  listing (the next `getdents` continues), as the kernel's own `getdents`
  does. A backing syscall already blocked in the kernel (a disk spinning
  up, a hung network mount, a long `fsync`) is waited out first. A change
  that already reached the backing filesystem is completed and reported as
  done, never as `EINTR`. See
  docs/design.md, "Cancellation".
- **Exclusive access to the backing tree is required.** Everything that
  changes the backing tree must go through dcfs. There is no fanotify
  watch and no time-based revalidation. Changes made behind dcfs's back
  are unsupported: dcfs notices them only when a syscall it makes anyway
  reveals them (when it reopens an object by handle, or lists a
  directory), then logs a warning and adopts what it sees. Anything
  answered purely from the cache, or from the kernel's caches, notices
  nothing and stays stale until the cache is wiped and the kernel's caches
  dropped (an unmount): their entries and attributes do not expire.
- **O_DIRECT is direct, with gaps.** With passthrough the
  kernel opens its backing file with the caller's flags, so O_DIRECT is
  direct as natively, but an `F_SETFL` that turns it on or off later does
  not reach that backing file (tracked in the plan: 17.6). "As natively"
  includes the backing's own fallbacks: on btrfs before 7.3 an O_DIRECT
  write to a file with data checksums is done as a buffered one
  (`fs/btrfs/direct-io.c:btrfs_direct_write`; v6.15, commit 968f19c5b1b7,
  backported to 6.12.122), whose ordered extent completes after the call
  returns, and an O_DIRECT read in that gap fails with `-ENOTBLK` in
  `lock_extent_direct` and is served through the page cache, natively as
  through dcfs. A write's fdatasync closes the gap; 7.3 writes direct
  again (e9b7b9d9e78e). Measured natively at 6.12.122: 3139 of 5000
  unsynced writes were followed by a cached read, none of 5000 synced
  (`kernel_facts_passthrough_test.cc:DirectPagesAfterWriteAndRead`). Without
  passthrough dcfs reads and writes through a descriptor opened with the
  caller's O_DIRECT, and follows `F_SETFL`, so the backing's alignment
  rules apply to the offset and the length, but not to the caller's buffer
  address, which the kernel does not pass to dcfs (it pins the caller's
  pages and copies them to or from dcfs's own buffer:
  `fs/fuse/file.c:fuse_get_user_pages`, `fs/fuse/dev.c:fuse_copy_args`,
  Linux v7.3-rc7). Natively on ext4 and xfs, a buffer whose address is not
  a multiple of the device's DMA alignment (its queue's `dma_alignment`
  plus one: 512 bytes unless the driver asks for more,
  `block/blk-settings.c:blk_validate_limits`) is EINVAL
  (`fs/iomap/direct-io.c:iomap_dio_bio_iter_one` through
  `block/bio.c:bio_iov_iter_get_pages`; pinned by
  `test/qemu/guest/kernel_facts_passthrough_test.cc:ODirectPassthroughTest.BehavesLikeTheBacking`);
  through dcfs it is served, through the bounce buffer of
  `dcfs/backing.cc:ReadFile` and `WriteFile`. Also without passthrough,
  dcfs reopens the file with O_DIRECT at the first READ or WRITE that
  carries it, not at the open, so a reopen the backing refuses fails that
  I/O. On a backing without direct I/O, the open and the `F_SETFL`
  succeed where natively they are EINVAL (`fs/open.c:do_dentry_open`,
  `fs/fcntl.c:setfl`), and each such READ and WRITE then fails with
  EINVAL. On a file made immutable since a writable open, such a READ is
  EPERM where the native descriptor reads on
  (`dcfs/dir_cache_fs_test.cc:DirCacheFSTest.ADirectReadOrWriteWhoseReopenTheBackingRefusesFails`).
- **A program refused by fanotify or by a security module on the backing
  sees `EIO`.** The kernel opens the backing file itself for each open of a
  file through dcfs, and answers any failure of that with `EIO`, not with
  the refusal's own error (`EPERM`, `EACCES`).
- **`st_blksize` is a power of two.** The kernel's FUSE client rounds what
  dcfs says down to one (`fs/fuse/dir.c:fuse_fillattr`, Linux v6.12 to v7.3).
  Natively xfs says the stripe's width when it is mounted with `largeio`, and
  the extent size for a file of its realtime volume, which need not be one. It
  is the I/O size a program is advised to use, and nothing else.
- **A file's mtime or ctime can be more precise than it would be natively.**
  On ext4, xfs and btrfs from Linux 6.13 the kernel gives a change a
  fine-grained time only if somebody asked for the file's times since its last
  change, and else the coarse time of the last clock tick
  (`fs/inode.c:inode_set_ctime_current`). dcfs asks for them itself right after
  it creates or truncates a file, so the write that follows can get the fine
  one. Each is a time that the kernel could have given natively too, and the
  times never go backwards.
- **Something mounted on a file in dcfs, or on anything once dcfs has died,
  can be detached by a create of that name.** The kernel asks dcfs again for a
  name in the dcfs mount at each exclusive create of it, `mkdir` (so at a
  `mkdir -p` of a path through it) or rename onto it, and at an error it drops
  the name, with the bind mount on it. For a file that is so when the backing
  cannot be read or the cache database's disk is full, and dcfs does not hold
  the file's attributes; for every name when dcfs has died. Later writes then go
  to what is below. Mount it again (`findmnt` shows whether it is there). A
  directory is not at risk while dcfs runs, unless the backing never gave a
  valid time for it
  (`test/qemu/guest/fault_lookup_test.cc`).
- **inotify and fanotify on the mount see only changes made through the
  mount.** A change made on the backing raises no event on the mount, as
  the exclusive-access rule above implies.
- **The kernel's caches are not invalidated** when dcfs does notice an
  out-of-band change. The kernel keeps serving attributes and dentries it
  already has until it evicts them: they do not expire, so a stale one may
  be served until the unmount. This is a deliberate decision: sending
  invalidations safely needs a separate notifier thread, and out-of-band
  changes are unsupported anyway.
- **A mount below the source is not served, and a btrfs subvolume is a
  stub.** dcfs reads the backing through a non-recursive clone of SOURCE's
  mount, so a mount below SOURCE shows the directory it covers, never the
  mounted filesystem (see [Instances, trees and
  boundaries](#instances-trees-and-boundaries)): bind the filesystem you want
  over that name of the dcfs mount. The clone is made at the start from what
  SOURCE's mount is then, which has two limits.
  - Its per-mount flags are SOURCE's as they are at the start. A later bind
    remount of SOURCE's mount (`mount -o remount,bind,ro`, `noatime`) is not
    seen, and neither is the access-time policy it sets (a remount of the
    filesystem itself is).
  - A bind of SOURCE over itself with an idmapped mount (`mount_setattr` with
    `MOUNT_ATTR_IDMAP`), made after dcfs opened SOURCE and before it made
    the clone, is not noticed: dcfs then serves the mapped owners that the
    mount it holds does not show. A bind with other mount flags is noticed and
    refuses the start. russ accepted the race (2026-12-15: "Just let the race
    exist, but add a test to show that the race is present"); the test is
    `dcfs/backing_test.cc`: `ACloneOfAnIdmappedBindOverTheSourceIsAccepted`.

  A btrfs subvolume is not a mount, so it is in the clone, and all objects
  of a FUSE mount share one `st_dev`: so dcfs shows it as a **stub**, an
  empty directory that is a mount point for what you bind over it, and
  serves nothing behind it. This is what a stub is, as the code makes it:
  - **Identity.** The inode number (`st_ino` and `d_ino`) is 2^63 plus the
    subvolume's tree id; the NFS generation is 32 bits of a hash of its
    uuid, never 0. Both are derived from the subvolume, stored nowhere, so
    they are the same across restarts, relistings and a cache wipe, and an NFS
    handle of a subvolume still works after a wipe. The native filesystem
    differs: its `getdents` gives the tree id as `d_ino` and the root's
    `st_ino` is 256 (`kernel_facts_btrfs_subvol_test`), so on dcfs both
    numbers differ from the native filesystem's. dcfs refuses with `ENOTSUP`
    a subvolume whose tree id is 2^62 or more, and any object whose backing
    inode number is 2^63 or more. A 32-bit program built without large-file
    support cannot list a directory that holds a stub: the kernel's compat
    `getdents` returns `EOVERFLOW` for the inode number (`fs/readdir.c:524`,
    Linux v7.3-rc7).
  - **Attributes are live.** Writes inside a subvolume never pass through
    dcfs, so the stub's attributes (mode, owner, size, times) are not cached:
    dcfs holds a descriptor on the subvolume's root and answers each `stat`
    from it (attribute timeout 0), so a write inside, made through the
    subvolume's own bind mount, shows at the next `stat`. A subvolume deleted
    behind dcfs's back is `ESTALE` at the next request that reaches it, and
    is then absent. One renamed or replaced behind dcfs's back is **not
    noticed** while dcfs holds its descriptor: the old name keeps answering
    with the old subvolume's attributes, as a plain directory renamed behind
    dcfs is not noticed either (only subvolumes may be modified behind
    dcfs; `formal/subvol_pins.tla`'s assumptions).
  - **The descriptor is held until dcfs stops** (russ, 2026-12-16: "Pin for
    dcfs's lifetime"), not only while the kernel holds the stub, so that a
    scan that stats the subvolumes does not spin the disks up once the host
    has evicted their inodes (`unbound_subvolume_idle_test`). Cost: one
    descriptor and one inode in memory for each subvolume dcfs has handed
    out; dcfs raises its open-file limit at the start (to `fs.nr_open`, or
    the hard limit), and the held written files leave at least 16384
    descriptors of it for these. **A snapshot deleted behind dcfs's back
    keeps its space allocated until dcfs next stats that name, or until its
    next sync point finds its descriptor unlisted and dead**
    (`DirCacheFS::SweepPins`, which reads no disk, run by the first request
    after each `vm.dirty_writeback_centisecs`; with the kernel's periodic
    writeback off, only at a sync point a dirty entry drives): btrfs frees
    a deleted
    subvolume's tree only when its last inode is gone
    (`fs/btrfs/inode.c:btrfs_del_inode_from_root` adds it to the dead
    roots then, Linux v6.18). Until then, an unlisted subvolume's
    descriptor is held; a live one's is kept.
  - **Inside.** Listing it, looking up, creating, opening, `chmod` and so on
    fail with `ENOTSUP`, logged once per stub; `rmdir` of the stub fails with
    `EBUSY` (as for a mount point; the native filesystem deletes an empty
    subvolume with `rmdir`, so this is stricter and pinned by
    `kernel_facts_btrfs_subvol_test`'s
    `RmdirOfAnEmptySubvolumeThroughTheCloneDeletesIt`); renaming it fails with
    `EXDEV`; a link or rename *into* a stub fails with `ENOTSUP` rather than
    `EXDEV`, because the kernel looks the target name up in the stub first.
  - **NFS handles.** A stub's handle decodes from its tree id alone, after a
    restart and after a wipe. It is `ESTALE` once the subvolume is deleted,
    made again under a new tree id, moved out of SOURCE, nested in another
    subvolume, or SOURCE itself (`subvolume_test`). A subvolume whose root
    item an older kernel wrote has no uuid of its own: btrfs draws one at each
    mount until it writes the item back, so its handles are `ESTALE` after a
    remount, never another object's (russ, 2026-12-04: "Yes", accepting it;
    `formal/README.md`, "The identity model").
  - **A snapshot's placeholder.** A snapshot of a subvolume that holds a
    nested subvolume shows an empty directory where it was (inode 2). dcfs
    serves it as a stub too, with a nodeid of its own from 2^63 + 2^62 up
    (a counter in the cache) and a random generation, so its handle is
    `ESTALE` after a wipe. Its attributes are made as btrfs makes them, with
    no backing call: mode 0755, one link, the owner and access time of its
    parent as dcfs serves them, and the time of the lookup as its change and
    modification times; each lookup of the name makes a new one, as btrfs
    does, and a held one keeps its own while the kernel holds the nodeid. The
    bounded gap: FUSE gives dcfs no sign of a walk of a name the kernel holds,
    so such a walk makes a new instance where btrfs would find the held one,
    and a descriptor held on the placeholder then follows it
    (`subvolume_test`: `APlaceholderIsMadeAsTheBackingMakesIt`,
    `AHeldPlaceholderKeepsItsInstance`).
  - **Creating and deleting a subvolume through dcfs is not forwarded.**
    `btrfs subvolume create` and `delete` on a directory of the dcfs mount
    fail with `ENOTTY`: dcfs forwards only the ioctls named in the
    "Ioctls" item of `docs/design.md` (russ, 2026-12-16: "Let's defer
    creating and deleting subvolumes to later"; row F1545). A subvolume made
    on the backing in a directory dcfs has not listed is seen at the next
    lookup or listing; in a directory it has already listed (complete in the
    cache) it is an out-of-band change, unseen until the cache is wiped
    (`subvolume_test`: `ASubvolumeMadeWhileRunningIsSeen`). A deleted one is
    gone at the next `stat`, as above.
- **NFS clients see writes through a shared writable `mmap` after the last
  `close()` late.** With passthrough, the mapping holds only the backing file,
  so the kernel releases the dcfs file at `close()` and later stores reach
  the backing file without dcfs hearing of them. dcfs re-reads the
  attributes of every file that was open for writing when the kernel
  finally lets go of its inode (which cannot happen before the mapping is
  gone) and at unmount, through a descriptor it keeps on each such file
  until then, so that costs no disk access (dcfs raises its open-file limit
  at startup for these, and leaves half of it, at least 16,384 and at most
  65,536, for everything else; past that, or if the limit cannot be raised
  from the usual 1,024 (dcfs warns at startup then), the re-read waits for
  the next access and reads the disk). Until then every `stat` that reaches
  dcfs reads the backing file's attributes as they are, but NFS clients,
  which detect changes through ctime, are not told of a store and may serve
  stale data. A mapping that is still writing when dcfs ends (a crash,
  `SIGTERM`) keeps writing to the backing file through the dead mount: the
  next start sees that the mount is still held, and does not cache the
  files written in that run until it is gone (above). When dcfs is
  unmounted or stopped by a signal, it asks the kernel of each file it knows
  as written whether any program still has it open or mapped. If none has,
  dcfs records the file as it stops, from memory, and the next start on the
  same boot, over the same mount of the backing filesystem and with the old
  dcfs mount gone, reads nothing of it. If one has, or dcfs keeps no
  descriptor on the file (above), or the backing is an overlayfs, an
  eCryptfs or a FUSE filesystem, that start
  reads the file at its first access once the mapping is gone. Fixing this
  fully needs a kernel change (docs/design.md, "mmap after close"). Such a
  mapping can also write after a read-only remount of dcfs (see
  "Remounting").
- **Without passthrough, `sync(2)` and `DCFS_IOC_SYNC` may miss what a
  program wrote through a shared `mmap` it still holds, on every kernel.**
  They can return before those pages reach the backing filesystem, so a
  power cut just after loses them. `fsync` or `msync(MS_SYNC)` of the file
  is not affected, nor is anything written with `write(2)`. dcfs runs
  without passthrough for a backing that is an overlayfs on another
  overlayfs, for files of a FUSE filesystem inside the backing, on a kernel
  built without `CONFIG_FUSE_PASSTHROUGH`, and for a file the kernel had no
  memory to register; never otherwise for ext4, xfs or btrfs. For
  `sync(2)`, the kernel starts writing the pages to dcfs and does not wait
  (`sync_inodes_sb` returns early for FUSE from v7.0, 76f9377cd2ab, and in
  6.18.68; before 6.16 it waited only until the WRITEs were queued); the
  ioctl does not start it (`kernel_facts_sync_calls_test`).
- **On Linux before 6.16, without passthrough, a read-only remount or
  `DCFS_IOC_SYNC` may miss a shared mapping's last writes.** There the
  kernel ends a mapped page's writeback once it has queued the WRITE to
  dcfs (`fuse_writepage_locked`'s temporary folio, `fs/fuse/file.c`,
  v6.12; removed by 0c58a97f919c in v6.16), and the WRITEs of a mapping
  unmapped just before may wait in FUSE's background queue while the
  helper's request, sent in the foreground, is served first: dcfs then
  writes them after its sync point, and the remount has already returned.
  With passthrough (the default where the kernel allows it) the mapping
  writes to the backing file directly and nothing waits. Closing it needs
  the kernel (an fsync of each file waits for its WRITEs:
  `fuse_sync_writes`); `formal/limitations/app_sync_queued_writes.cfg`.
- **After a poisoned cache, a file left open on the dead mount is cached
  again at once.** When dcfs discards its cache after a failed fsync of
  the WAL (see "What the log messages mean"), the record of its own
  mount's FUSE connection, and of the earlier ones it was still watching,
  goes aside with the database, so the next start does not know the
  files open through them: their writes (size, times,
  `security.capability`) can leave the new cache stale (row F1607).
  Restart the programs that held files open through the dead mount.
- **NFS handles do not survive deleting the cache database.** They fail
  with `ESTALE`, never by resolving to a different file. Handles do survive
  restarts of dcfs, and crashes, but a power loss can lose those of rows
  recorded since the database's last durable commit (see "Shutdown,
  crashes and restarts"; the same `ESTALE`).
- **Single-threaded.** dcfs serves one request at a time, so a request that
  has to wait for a disk to spin up delays every other request, including
  ones the cache could answer. The coroutine and io_uring design that
  lifts this is future work.
- **A backing filesystem that went read-only by itself is refused.** After
  an error, ext4 (`errors=remount-ro`) and btrfs (a transaction abort) go
  read-only while their mount stays read-write, and still show changes
  their disk never got. dcfs keeps everything changed since that moment
  dirty (its sync points fail, and a stop syncs nothing) and refuses
  to start over such a filesystem until it is unmounted, checked and
  mounted again; the next start then re-reads those entries. On Linux
  6.12 to 6.14 ext4 shows no read-only mark after an error (it stops, as
  after `FS_IOC_SHUTDOWN`), so dcfs starts over it, still keeping
  everything changed dirty until a sync point succeeds. A filesystem
  mounted read-only on purpose is fine. `mount -o remount,ro` of another
  mount of the same filesystem (a bind mount, another btrfs subvolume)
  looks the same to dcfs, since it makes the shared superblock read-only:
  dcfs refuses to start over SOURCE then, and a running dcfs keeps
  every change dirty (its sync points fail); remount it read-write, or
  mount SOURCE read-only too.
- **A failed ext4 journal commit can go unseen by a program's sync.** When
  ext4's journal cannot write a commit (an I/O error), jbd2 aborts the journal,
  and ext4 notices only at its next change. Exactly one later `syncfs` on the
  device, by any process, reports `EIO`: the failed write marked the block
  device, not the descriptor, and the first `syncfs` to reach the device clears
  the mark. `DCFS_IOC_SYNC` and a read-only remount of dcfs after it return
  success until ext4's next change detects the abort: the `syncfs`, the fsync
  of SOURCE's root and `statfs` all succeed, as they do natively (Linux 6.12,
  6.18 and 7.3; `test/qemu/guest/kernel_facts_test.cc`,
  `AbortedJournalFactsTest`; `formal/limitations/writeback_syncfs_idle_abort`).
  dcfs itself is not misled: what it changed stays in its dirty set until a
  later change of its own succeeds, which an aborted journal refuses, so it
  serves nothing the disk lost.
- **A full disk fails requests.** With the backing filesystem full, a
  change that needs space fails with `ENOSPC`, as on the backing
  filesystem itself, and nothing about it is cached (on btrfs, which
  keeps metadata space apart, only writes of data may fail). With the
  cache database's disk full, a change fails with `ENOSPC`, and so does
  opening a file (dcfs must first record that its access time may change
  unseen), the first listing of a directory, or a look-up of a name that is
  there and that the cache does not know: in a directory that was never
  listed, or one that an interrupted change left to be looked up again (dcfs
  has to record what it finds). What is cached already is still served, and
  what dcfs has to read again of an object it
  knows (attributes, extended attributes, a symlink's target) is read from
  the backing filesystem at each request. A create that reached the backing
  filesystem but could not be recorded fails with `EEXIST`: the file
  exists, and the kernel then asks dcfs about the name again instead of
  remembering it as absent. A program that creates names until one is
  new (`mkstemp`, `mkdtemp`) takes `EEXIST` as "try another name", so
  while the cache cannot record anything but its first write still
  succeeds, each retry can leave a new empty file or directory behind on
  the backing filesystem (in practice the next create's first, durable
  write fails with `ENOSPC` first and ends the loop). Free space and
  everything works again; the entries changed meanwhile are re-read after
  the next restart.
- **Passthrough writes go past quota limits and may use the blocks
  reserved for root.** The kernel makes a passthrough write itself, with
  the credentials of the thread that registered the backing file
  (fs/fuse/backing.c:`fuse_backing_open`'s `get_current_cred()`, kept by
  fs/fuse/passthrough.c:`fuse_passthrough_open` and put on by
  fs/backing-file.c:`backing_file_write_iter`, Linux v7.3-rc7), and dcfs
  registers it as root, once per file for every opener. So on an ext4
  backing filesystem a user's `write(2)` that would get `EDQUOT` at a
  quota's hard limit, or `ENOSPC` at the root reserve (`mkfs -m`),
  succeeds through dcfs. `APassthroughWriteUsesRootsReserve` in
  `test/qemu/guest/caller_capabilities_test.cc` shows the reserve through
  dcfs; `WhoMayExceedAQuotaThroughPassthrough` and
  `WhoMayUseTheReserveThroughPassthrough` in
  `test/qemu/guest/kernel_facts_passthrough_rights_test.cc` show both for
  a backing file registered as dcfs registers it, on Linux 6.12, 6.18 and
  7.3. By reading, btrfs's qgroup limits are skipped the same way, only
  with `quota_override` on, and xfs's quota is not. A store through a
  mapping is judged by the rights of the process that makes it, as
  natively (`AStoreThroughAMappingUsesTheFaultersRights`). It stays so
  until the kernel can make these checks with the writer's own rights (row
  14 of `docs/plan/notes/kernel-patches.md`). The calls dcfs makes as the
  caller (create, mkdir, fallocate, `copy_file_range`, truncate, xattrs, a
  declined write) decide the reserve as natively
  (`CallsAsTheCallerUseRootsReserveAsNatively`), and the quota limits by
  the same capability (not tested yet), but for a root caller that dropped
  `CAP_SYS_RESOURCE`: it still skips quota hard limits through dcfs.
- **A root caller without `CAP_SYS_ADMIN` sees `trusted.*` names.** ext4
  and xfs list `trusted.*` xattr names only to a holder of `CAP_SYS_ADMIN`;
  through dcfs a caller of another uid is listed as natively (dcfs leaves
  them out of its cached list for it, or on a filesystem type it does not
  know asks the backing as the caller:
  `TrustedXattrNamesAreListedAsNatively`), but uid 0 without the
  capability, as in a container that drops it, is listed them all: dcfs
  does not read root's capabilities. Their values stay out of its reach
  (the kernel refuses the `getxattr` itself).
- **Power loss re-reads recent changes.** After a power loss or kernel
  crash, everything cached about entries changed since the last sync point
  that cleared them, up to `vm.dirty_expire_centisecs` plus a
  `vm.dirty_writeback_centisecs` plus 10 s ago (45 s by default; longer if
  dcfs was restarted more often than that, and on ext4 the last entries
  changed, however old, until dcfs changes something again), is forgotten and
  re-read from the backing filesystem, which spins it up; so is what the
  cache recorded in the last period (lookups and listings) and had not yet
  made durable (at a sync point or an `fsync`), and, with the kernel's
  periodic writeback off, all of it since the last `fsync`, change past its
  expiry or start. An idle dcfs has a timer for its changes alone, so what
  lookups and listings cached last is only made durable by
  the next request or a shutdown; that is safe but makes
  the re-read larger
  (`formal/durability.tla`; `limitations/durability_idle.cfg`,
  `durability_zero_period.cfg`). The start reads what it forgot at once:
  the listings, names, attributes and extended attributes. Every start that
  has to forget entries does this, also after a crash of dcfs alone, when
  it may have to spin the disk up. What dcfs had cached but not yet saved
  safely in its own database is read when it is next asked for.
- **A writeback setting changed through another proc mount is not seen.**
  dcfs follows `vm.dirty_writeback_centisecs`, `vm.dirty_expire_centisecs`
  and `vm.dirtytime_expire_seconds` with an inotify watch on each file, on
  the inode its own `/proc` makes. A write through another mount of proc
  (a container's `/proc`, a second `mount -t proc`) changes the setting
  through that mount's own inode (every proc mount is a superblock of its
  own, `fs/proc/root.c:proc_get_tree`, and makes its own inodes,
  `fs/proc/proc_sysctl.c:proc_sys_make_inode`, Linux v7.3-rc7), so no event
  reaches dcfs, and it keeps the value it read last until the next change
  it does see or its next start. The kernel's sysctls offer nothing else
  to wait on: these files do not support `poll(2)`
  (`fs/proc/proc_sysctl.c:proc_sys_poll` serves only entries that declare
  it, the host and domain names). A missed change leaves dcfs on the old
  value: a missed increase makes it sync sooner than the kernel would
  write the same changes back, a missed decrease later; either costs
  spin-ups or re-reads, not correctness (`formal/durability.tla`'s
  properties hold for any values;
  `limitations/durability_missed_change.cfg`). A write through a bind
  mount of `/proc/sys` is seen (the same inode), and so is one after the
  kernel drops its cached dentries: dcfs holds each file open, which keeps
  its dentry, and so the watched inode, the one a later open of the path
  reaches (`fs/dcache.c:dentry_lru_isolate`;
  `SysctlInotifyTest` in `test/qemu/guest/kernel_facts_test.cc`,
  `WritebackWatchTest` in `dcfs/backing_test.cc`).
- **`fsync` is the backing filesystem's, no stronger.** dcfs passes
  `fsync` and `fdatasync` of a file or a directory through and adds no
  barrier of its own (no `syncfs`), so a program gets the crash guarantees
  the backing filesystem gives it and no more: on ext4 as Ferrite's model
  specifies it, a new file's directory entry may be lost after the file's
  `fsync`, and a directory's `fsync` alone may leave a new file's data
  behind; fsync both, as on any filesystem. `formal/no_stronger/` pins
  these.
- **`syncfs(2)` of a dcfs mount, and a read-only remount made without the
  helper, do not reach the backing filesystem.** The kernel sends a FUSE
  server `FUSE_SYNCFS` only where `fc->sync_fs` is set (virtiofs, and
  fuseblk from Linux 6.18), not for a `/dev/fuse` server like dcfs, and
  answers 0 (`fs/fuse/inode.c:fuse_sync_fs`, Linux v7.3-rc7); its
  read-only remount (`fuse_reconfigure`) ends at the same place. So
  `syncfs` on a file or directory of the mount, and a read-only remount
  made by `mount(2)` itself (a program's own call, or `mount -i`, which
  runs no helper), return having written back only what the kernel holds
  dirty for dcfs's own inodes (with passthrough none: file data is the
  backing file's page cache), with nothing below dcfs synced (row F1643).
  `mount -o remount,ro` through mount(8) runs `mount.fuse.dcfs`, which
  syncs (see "Remounting"); `fsync`, `sync(2)` and `DCFS_IOC_SYNC`
  reach the backing too (see "Making a dcfs mount
  durable"), and dcfs's own sync points are unaffected. xfstests'
  generic/474 fails on the syncfs, and generic/622 on its case of an
  access time under `lazytime`. Closing it needs the kernel:
  `fc->sync_fs` set for a `/dev/fuse` mount of a privileged server (the
  kernel withholds it because an untrusted server could stall `sync(2)`:
  2d82ab251ef0, v5.14), which would carry both. The contract and these
  exceptions are `formal/app_sync.tla`'s.
- **xfs writes to the disk by itself for about a minute after the last
  write.** Not dcfs: after the last change to an xfs filesystem, its log
  worker writes two small log records (+4 block writes in all), one per
  30-second tick (`fs.xfs.xfssyncd_centisecs`), to mark the log clean. A
  disk that spins down after less than about a minute of inactivity can
  spin up once more because of it; after that an idle xfs and an idle dcfs
  on top of it do no I/O (measured in the test guest: 240 s with
  dcfs mounted, 100 s with dcfs stopped; ext4 and btrfs did not show it in
  the 60 s idle test). Syncing and freezing/thawing the filesystem
  (`fsfreeze -f` / `-u`) does that work immediately, which is what the idle
  test does before its measurement. No mount option was needed or tested.
- **Generation 0 objects.** dcfs reads the backing inode generation
  (`FS_IOC_GETVERSION`) only for regular files and directories; symlinks,
  device nodes, FIFOs and sockets, and every object on a filesystem without
  generations, have generation 0. For them, detecting a recycled inode
  number relies on the stored file handle and the birth time. ext4, xfs
  and btrfs encode the generation in their handles, so this is covered
  there; on a filesystem whose handles carry no generation and which
  reports no birth time, a stale row could match a new object.
- **Removed objects that are still referenced behave as on the backing
  filesystem.** A process whose working directory was removed, or an
  `O_PATH` descriptor on an unlinked file, sees and can change what a local
  filesystem allows (`stat` reports `nlink` 0, `chmod`, `truncate` and
  xattrs work, an unlinked file can be reopened through
  `/proc/<pid>/fd/<n>`), and linking one back gets the local filesystem's
  answer: `ENOENT` for a file with no link left (Linux links such a file
  only if `O_TMPFILE` made it, `fs/namei.c:5945`, Linux v7.3-rc7, which works
  through dcfs), `EPERM` for a
  directory.
- **Access times of directories and symlinks are dcfs's own.** A regular
  file's access time is the backing filesystem's: reads go through
  passthrough and the backing filesystem stamps them by its mount's rule
  (relatime, strictatime, noatime) and the file's own flags (`chattr +A`,
  `O_NOATIME`), and while dcfs has the file open it caches none of the
  file's attributes: a stat reads them from the open descriptor, and the
  last close records them, so a stat shows exactly what the backing
  filesystem has. A
  directory's listing and a symlink's target are served from the cache and
  never read on the backing filesystem, so dcfs stamps the access time the
  backing mount's rule gives in its own database, never on the backing
  filesystem: it survives a restart of dcfs and is lost when the cache is
  wiped (the backing filesystem's older one comes back). It stamps none where
  the backing filesystem takes none: read-only, `nodiratime`, an owner that
  an idmapped mount does not map, and a directory with `chattr +A`. That last
  flag dcfs knows of a directory that it has listed on the backing filesystem,
  or whose flags were set through dcfs, only while the kernel keeps the
  directory's inode. After that, or a restart of dcfs, one listed from the cache
  alone is stamped all the same. So is one made through dcfs in a directory
  with the flag, which it inherits on ext4 and xfs, until it is listed on the
  backing filesystem; and a symlink that inherited it always. Neither is
  mended yet (rows F3164 and F3165). After a power loss while a
  file was open, the next start leaves its attributes unknown and reads
  nothing; the first stat then shows what the backing filesystem kept,
  which may be the access time from before the last reads (the backing
  filesystem had not written theirs back). `st_blocks` can lag
  behind delayed allocation until the file's attributes are next refreshed
  (not while the file is open).
- **Under atime or relatime, a read can spin the backing disk up later.**
  A read of a file stamps its access time on the backing filesystem even
  when the kernel serves it from its page cache and the disk stays asleep
  (the page cache's `filemap_read` calls `file_accessed`, Linux 6.18). The
  kernel writes that stamp back later (with the journal's next commit, or
  under `lazytime` at its dirtytime expiry, 12 hours by default), and the
  write spins up a disk that has gone to sleep meanwhile. A listing or a
  readlink through dcfs stamps the cache alone. Mount the backing filesystem
  `noatime` to keep a sleeping disk asleep after reads; dcfs still supports
  atime, relatime and strictatime, as the backing mount sets them. Under
  `noatime` a file opened for reading still leaves dcfs an access-time mark,
  and the sync point for it (after 45 s, or the dirtytime expiry on a
  `lazytime` mount) is an `fsync` of the file on xfs and on a type dcfs does
  not know, which sends the disk a cache flush even if nothing is unwritten.
  The formal model shows each case
  (`formal/limitations/spinup_strictatime_writeback.cfg`,
  `spinup_relatime_writeback.cfg` and `spinup_noatime_open_sync.cfg`;
  [`formal/README.md`](formal/README.md),
  "Spin-ups").
- **Reflinks fail with `EOPNOTSUPP`; most ioctls with `ENOTTY`.** The
  kernel answers `FICLONE`, `FICLONERANGE` and `FIDEDUPERANGE` itself and
  FUSE has no way to forward them (`fs/ioctl.c:540`; FUSE's
  `file_operations` has `.copy_file_range`, `fs/fuse/file.c:3094`, and no
  `.remap_file_range`; Linux v7.3-rc7), so `cp --reflink=always` fails on every
  backing filesystem. `copy_file_range` does reach the backing filesystem,
  which on btrfs and xfs shares the extents as a reflink would:
  `cp --reflink=auto` (coreutils' default) gets that. Of the other
  ioctls only `FS_IOC_GETFLAGS`/`FS_IOC_SETFLAGS` and
  `FS_IOC_FSGETXATTR`/`FS_IOC_FSSETXATTR` (`chattr`, `lsattr`),
  `FS_IOC_GETVERSION`, `FITRIM` (`fstrim`) and `FS_IOC_GETFSLABEL`/
  `FS_IOC_SETFSLABEL` (`xfs_io -c label`, `btrfs filesystem label` on the
  mount) reach the backing filesystem (but `chattr +F`, which
  would make a directory case-insensitive, fails with `EOPNOTSUPP`); any
  other fails with `ENOTTY`. A set, a trim and a label go to the backing
  as the caller, with the caller's capabilities, so the backing
  filesystem's own checks answer as natively (`chattr +j` on ext4 needs
  `CAP_SYS_RESOURCE`, `fstrim` and a label set `CAP_SYS_ADMIN`; a
  read-only backing refuses a label set with `EROFS`, but a dcfs mount
  started or remounted `dcfs.ro`, or bound read-only, does not), and a
  label read through dcfs fills the
  caller's whole buffer (the rest with zeros) where the backing writes
  only its own label size.
  The kernel keeps its cached attributes of a FUSE file after a
  successful `FS_IOC_SETFLAGS` or `FS_IOC_FSSETXATTR`, so dcfs drops them
  before it replies: a `stat` right after `chattr` shows the new ctime,
  and after an xfs `FS_IOC_FSSETXATTR` the setuid and setgid bits it
  cleared, as natively. `O_TMPFILE`, and linking such a file into a name,
  work. File
  locks are handled by the kernel, locally within the mount.
- **`statx(2)` does not report the `chattr` attributes.** `chattr +a +i +d`
  reaches the backing file, but the
  attributes (`STATX_ATTR_APPEND`, `_IMMUTABLE`, `_NODUMP`, `_COMPRESSED`) are
  not in `statx(2)`'s answer through dcfs: FUSE has no way to carry them
  (generic/424). A
  second dcfs over a source another dcfs already serves needs its own cache
  database, and then sees the other's changes as out-of-band (xfstests mounts
  its scratch device several times at once in generic/411, 589 and 732).
- **An unappended write at the end of an append-only file succeeds where
  the kernel refuses it, when dcfs serves the write itself.** A file that is
  `chattr +a` takes only appends, and a `pwritev2(RWF_NOAPPEND)` (which
  musl's `pwrite` is) answers `EPERM` at any offset. Through passthrough
  the write goes straight to the backing file and answers so (pinned by
  `test/qemu/guest/kernel_facts_passthrough_test.cc:NoAppendPassthroughTest`). Where
  dcfs serves it, a write off the end of the file gets
  that `EPERM` and changes nothing, but one at the end reaches dcfs as an
  append does and appends: the kernel's request does not say which it was.
- **A Linux bug can oops the kernel when casefold is enabled online.**
  `EXT4_IOC_SET_TUNE_SB_PARAM` turns the casefold feature on under a
  mounted ext4 without loading the filesystem's encoding, so the next
  `readdir` of a `chattr +F` directory dereferences NULL (Linux 6.18 to
  7.3-rc). It needs no dcfs; the guest check
  `casefold-tune-online-oops` (`DISABLED_casefold-tune-online-oops`)
  reproduces it and is kept disabled.
- **Filesystem coverage.** ext4, xfs and btrfs are all exercised by the
  test suite (step 5.2). ZFS is refused until it supports
  `FS_IOC_GETFSUUID`.
- **A listing's order is not always the backing's.** A directory that dcfs
  lists for the first time comes in the backing's order, and in the same from
  the cache. Names that dcfs met before that listing come first, and names
  created after it last, as POSIX allows; boundary stubs come after the rest.

## Further reading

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
