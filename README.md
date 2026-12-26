# dcfs: directory cache filesystem

[![CI](https://github.com/eatnumber1/dircachefs/actions/workflows/ci.yml/badge.svg?branch=main&event=push)](https://github.com/eatnumber1/dircachefs/actions/workflows/ci.yml?query=event%3Apush)
[![Nightly](https://img.shields.io/github/actions/workflow/status/eatnumber1/dircachefs/ci.yml?branch=main&event=schedule&label=nightly)](https://github.com/eatnumber1/dircachefs/actions/workflows/ci.yml?query=event%3Aschedule)
[![Mutation testing](https://github.com/eatnumber1/dircachefs/actions/workflows/mutation.yml/badge.svg)](https://github.com/eatnumber1/dircachefs/actions/workflows/mutation.yml)
![Kernel 6.12+](https://img.shields.io/badge/kernel-6.12%2B-informational)
![C++20](https://img.shields.io/badge/C%2B%2B-20-informational)
[![PolyForm Noncommercial](https://img.shields.io/badge/license-PolyForm%20Noncommercial%201.0.0-informational)](LICENSE)
[![Coverage](https://img.shields.io/endpoint?url=https://raw.githubusercontent.com/eatnumber1/dircachefs/badges/coverage.json)](#coverage)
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

Contents:

- [Status](#status)
- [Requirements](#requirements)
- [Building](#building)
- [Usage](#usage)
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
  and says why (see [Responsibilities](docs/manual.md#responsibilities-of-the-administrator)),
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
[CI](docs/ci.md)); `.github/ci/prepare.sh` installs these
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

```bash
sudo mkdir -p /var/lib/dcfs /mnt/media
sudo mount -t dcfs -o dcfs.cache_db=/var/lib/dcfs/media.db \
    /srv/media /mnt/media
```

The first listing of each directory reads the backing disk; later ones do not.
[The manual](docs/manual.md) has the options, the `/etc/fstab` lines, the NFS
export, shutdown and recovery, upgrades and the log messages. `man 8 dcfs` is
the same text.

## Testing

Supported file systems: ext4, xfs, btrfs.

Every test runs as root in a QEMU guest, through Bazel (`bazel test //...`).
[`docs/running-tests.md`](docs/running-tests.md) says how to set up and run
them, [`docs/ci.md`](docs/ci.md) what CI runs, and
[`docs/testing.md`](docs/testing.md) what the tests establish.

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

The gate (`//tools:coverage_gate_tool`, run by `.github/ci/coverage.sh`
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
`//tools:coverage_gate_test` runs the gate over canned lcovs below,
equal to, within tolerance of and above a canned baseline (above passes with
the note).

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

## Further reading

- [`docs/manual.md`](docs/manual.md): running dcfs; with
  [`docs/limitations.md`](docs/limitations.md) the source of dcfs(8).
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
