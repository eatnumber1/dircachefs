<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# The dcfs manual

For whoever runs dcfs. The man page dcfs(8) is made from this page, from
"Usage" on, and from [Limitations](limitations.md).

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
  v6.8 and v6.9 tags). The tests run on dcfs's own builds of kernel.org's 6.12
  and 6.18, and the newest stable release for the kernel facts
  (`KERNELS` in `test/env/kernel.bzl`; `third_party/linux/README.md`); every
  kernel between two tested ones is assumed to work (`docs/design.md`, "Test
  against the minimum supported kernel"). dcfs does not compare the release
  at start: a kernel without `FUSE_CAP_HANDLE_KILLPRIV_V2` is refused (see
  [Limitations](limitations.md)), and `dcfs/backing_filesystem.h` reads the
  release only to know whether a stopped ext4 or xfs fails a `syncfs`. dcfs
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
  (`bedrock/fusectl.h`; `kernel_facts_fusectl_test`).
- **A backing filesystem that supports file handles
  (`name_to_handle_at`) and a stable filesystem identity.** ext4, xfs and
  btrfs are all tested (step 5.2: every e2e test runs on all three). ext4
  and xfs report that identity through `FS_IOC_GETFSUUID` directly; btrfs
  does not answer `FS_IOC_GETFSUUID` (it sets `sb->s_uuid`,
  `fs/btrfs/disk-io.c:open_ctree`, but never `sb->s_uuid_len`, and the
  generic ioctl returns `ENOTTY` when that is 0,
  `fs/ioctl.c:ioctl_getfsuuid`; Linux v7.3-rc7), so dcfs falls back to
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

## Installing

The daemon is `bazel-bin/dcfs/main`: glibc linked dynamically, everything
else (libc++, Abseil, SQLite) static. It runs on a host with
**Linux 6.12 or later** and **glibc 2.38 or later** (`kGlibcFloor` in
`tools/shipped_glibc_test.cc`, which measures the binary's highest required
`GLIBC_` symbol version and its dynamic dependencies: glibc's `libc.so.6`,
`libm.so.6` and the loader, nothing else). A host with an older glibc, or
without glibc (Alpine and other musl systems), cannot run it. The fully
static `//dcfs:main_static` is for the test initramfs only, not for
installing.

```bash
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
[Limitations](limitations.md)). For a mount that is not dcfs's it does nothing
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
without it (systemd's stops wait; see [Limitations](limitations.md) for what
does not).

## Usage

```text
mount.dcfs SOURCE MOUNTPOINT [-sfnv] [-N ns] -o OPTIONS
```

dcfs is the `mount.dcfs` mount helper (the dcfs binary installed under that
name: it dispatches on its own name, and run as `dcfs` it only has `--help` and
`--version`): `mount(8)` runs it for a mount of type `dcfs`, as in
`mount -t dcfs -o dcfs.cache_db=/var/lib/dcfs/media.db /srv/media /mnt/media`.
SOURCE is the directory to cache (a directory: a file is refused), as `mount`
would take it; MOUNTPOINT is where dcfs appears. `mount.dcfs -V` prints the
version. `-f` checks the options and mounts nothing; `-s`, `-n` and `-v` are
accepted and ignored; `-N` is not supported.

`mount.dcfs` returns once dcfs answers the kernel's first request (it is
serving) or with the failure's message on its standard error and a non-zero
exit status, in `mount(8)`'s terms: 1 for a usage mistake or a refusal to run
(an unknown option, not root), and 32 for a start that failed. A daemon that
stops serving for a failure (a refused FUSE_INIT, a failed read of `/dev/fuse`,
a failed fsync of the cache's WAL, which discards the cache) also exits with
32. Relative paths (SOURCE, MOUNTPOINT, `dcfs.cache_db`) are resolved against
the working directory at that moment. It must run as root: FUSE passthrough
needs `CAP_SYS_ADMIN`, `open_by_handle_at` needs `CAP_DAC_READ_SEARCH`, and
acting with each caller's credentials needs `setfsuid`, `setfsgid` and
`setgroups`; so fstab's `user` option cannot work.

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
| `dcfs.ro` | off | Mount dcfs read-only. `mount -o remount,dcfs.ro` toggles it, and `-o remount` alone makes it read-write again, without touching the underlying mount. |
| `dcfs.foreground` | off | Stay in the foreground (debugging, tests). |
| `dcfs.mountpoints` | (none) | A name of SOURCE's root (no `/`) where a mount, such as a bind of the raw directory, is expected; give the option once per name. dcfs serves it as an empty directory, refuses changes at or in it with `EROFS`, and never caches what may be below it. Each must be a directory on the backing at the start. See "Binding a raw directory over its name". |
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

- `dcfs.stderrthreshold` (default `WARNING`): Log lines at this level or above
  go to standard error (in a daemon: to syslog). `dcfs.stderrthreshold=0` (or
  `INFO`) adds the lifecycle lines: start with the source, cache and mount
  point, the recovery summary, each sync point with the rows it cleared and its
  duration, shutdown clean or unclean and why, and the first backing access
  after an idle period. `ERROR` hides warnings. (dcfs's default is `WARNING`
  where Abseil's is `ERROR`.)
- `dcfs.minloglevel` (default `0`): Lines below this level (0 INFO, 1 WARNING,
  2 ERROR, 3 FATAL) are dropped everywhere, whatever the threshold.
- `dcfs.v` (default `0`): Enables verbose lines up to this level: `1` is one
  line per request that reached the backing filesystem, and why (and, on a cold
  listing, each subvolume below SOURCE that dcfs serves as an empty stub
  directory: see Limitations); `2` is every request with its reply; `3` adds
  the SQL statements. Verbose lines are INFO lines: also pass
  `dcfs.stderrthreshold=0`.
- `dcfs.vmodule` (default (empty)): Per source file verbosity, e.g.
  `dcfs.vmodule=backing=2`, overriding `dcfs.v` for those files.

At the default level the daemon only logs warnings and errors: errors are what
dcfs itself failed at (a request that failed inside dcfs, such as its cache
database or running out of descriptors, a backing change it could not record, a
refused start, a failed recovery probe; an errno answer such as `ENOENT`,
`ESTALE` or `EINTR` is not logged); warnings are what it noticed or survived
(out-of-band changes, recovery after an unclean shutdown, a loose cache mode).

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

```bash
sudo mkdir -p /var/lib/dcfs /mnt/media
sudo mount -t dcfs -o dcfs.cache_db=/var/lib/dcfs/media.db \
    /srv/media /mnt/media
```

(Where `mount` does not run mount helpers, run `mount.dcfs` itself with the
same arguments, e.g. `sudo mount.dcfs -o ... /srv/media /mnt/media`.)

The first lookup or listing in each directory reads the whole directory from
the backing disk and records everything about its entries (attributes, file
handle, symlink target, xattrs). After that, `find /mnt/media -ls` or `ls -lR`
reads nothing from the backing disk, also after dcfs is restarted. Opening a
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
returned is then durable. As natively, the remount is refused (`EBUSY`) while
a program has a file of the mount open for writing, or mapped shared and
writable, its descriptor closed or not. It costs what a sync point costs: it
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

- Native options in a remount (`noatime`, `vers=4.2`, ...) are ignored with a
  WARNING that names them
  (`a remount of dcfs changes only the dcfs mount (dcfs.ro);`
  `ignoring the underlying mount's options noatime, vers=4.2`),
  because mount(8) may merge the options of the matching fstab line into the
  ones you gave. What mount(8) itself consumes (`rw`, `defaults`, `nofail`,
  `_netdev`, `noauto`, `auto`, the `user` family and `x-*` options) is not
  reported, and neither is `ro`, the VFS read-only flag that dcfs applies. The
  other VFS flags (`sync`, `dirsync`, `lazytime`, `mand` and their negations)
  are reported, as dcfs does not apply them.
- The other `dcfs.` options (`dcfs.cache_db`, the logging flags) are
  checked and ignored without a message: to change them, unmount and mount
  again.
- A mount point that is not a dcfs mount is refused with an error and left
  alone.

To change the underlying filesystem's options, unmount and mount again with the
new options. The underlying mount is the administrator's own and can be
remounted directly (`mount -o remount,ro /srv/media`): dcfs then sees the
filesystem go read-only and its writes fail with `EROFS`. That needs a mount
that is not over-mounted by dcfs itself, so that it stays reachable.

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

```bash
sudo mount -t dcfs -o dcfs.cache_db=/var/lib/dcfs/media.db \
    /srv/media /srv/media
```

Everything that used `/srv/media` before now goes through dcfs and cannot
bypass it by accident, which makes this the easiest way to honour the
exclusive-access requirement (see [Limitations](limitations.md)). Unmounting
dcfs brings the original directory back, and from then on it is reachable
without dcfs.

**The native bind recipe: consumers' paths unchanged, a raw path for the tools
that need the real filesystem.** Snapshot and parity tools (snapper, snapraid)
want the real path of the filesystem, not a FUSE mount. A native bind mount of
the disk's mount to a raw path first, then dcfs over the original path, gives
both: the consumers keep `/srv/media`, which is dcfs, and the tools use
`/srv/raw/media`, which is the same filesystem and not through dcfs:

```bash
mkdir -p /srv/raw/media
sudo mount --bind /srv/media /srv/raw/media          # the kernel's bind
sudo mount --make-private /srv/raw/media             # see below
sudo mount -t dcfs -o dcfs.cache_db=/var/lib/dcfs/media.db \
    /srv/media /srv/media                            # dcfs over the original
```

dcfs mounts over the original because it opens SOURCE before the mount and
never uses a path again; the raw path is another mount of the same filesystem,
below nothing dcfs serves. `--make-private` is not optional on a system whose
mounts are shared (systemd's default): a bind of a shared mount is its peer,
and a mount made over the original would propagate to the raw path too, which
would then show dcfs (measured in the systemd guest). What the tools write into
the tree itself is an out-of-band change (see [After an out-of-band
change](#after-an-out-of-band-change)); dcfs keeps the original mount busy, and
the raw one is not touched.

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
  before the bind was made. A `stat` shows the raw directory's owner, group
  and mode, read from the disk each time, but two links and its times the
  epoch; its extended attributes are the raw directory's too (a
  subvolume's are not shown); a listing shows only `.` and `..`, and needs
  no disk.
  **That emptiness is not the backing's truth**: it is what an unmounted
  mount point looks like, and it does not change while the tool fills the
  raw directory. Every change at or below the name is refused with
  `EROFS`: a create (so the tool's save of a file there fails instead of
  landing in dcfs's view), `mkdir`, `mknod`, `symlink`, `link` into it,
  `rename` into, out of, of or exchanging it, `rmdir`, `O_TMPFILE`, a
  change of its attributes or extended attributes. dcfs never lists,
  relists or pins anything below it, so a snapshot deleted there is freed
  at once (`formal/subvol_pins.tla`: `MountpointsNeverPinned` for a
  subvolume at the name, `NothingBelowPinned` for those below it). The
  first request on each name in a run is logged once at INFO, saying it
  `reached mountpoint .snapraid before anything was mounted over it`;
  that line comes at every boot, from systemd's check, so it is not a
  sign that a bind is missing.
- **An NFS client cannot move a directory across the name**: a handle that it
  got before the option was set still leads below. Renaming a directory with
  such handles into or out of a named directory fails with `EXDEV`, as between
  two filesystems, and so does exchanging one (`RENAME_EXCHANGE`); `mv` then
  copies it. A file may be renamed or linked across, and a directory within its
  side (`RenameAcrossTest` in `dcfs/dir_cache_fs_test.cc`).
- **A missing bind is not detected by dcfs**: watch for it with the bind's
  own mount unit, which fails: `systemctl --failed`, the unit's status, an
  `OnFailure=` drop-in, or `findmnt` of the mount point.
- **What may be below a name is never served from the cache**: not by an NFS
  handle that a client got before the option was set, which stays valid, nor by
  another hard link of a file. dcfs reads such an object from the backing at
  each request and records nothing of it (`NamesBelowTest`). For that, a start
  with a name that the last start had not forgets what its cached names do not
  show to be outside: a file with more links than cached names, and whatever no
  cached directory leads to. A start after a crash does the same. Logged at
  INFO, `dcfs.mountpoints: N cached rows may be below a name ...`. Those that
  are outside after all wake the disk once more, each when it is next used:
  **after setting a name, list the tree once** (`find MOUNTPOINT -ls`), while
  the disk is spinning anyway.
- **What an NFS client has in use below the name can be opened by its path**
  (`.snapraid/x`), as it could in the raw directory, by whoever the raw
  directory lets search it, though a listing of the name does not show it. A
  name that is not in use is not found (`dcfs/handle_walks.h`).
- **When native changes below a name may begin and must end**: from the first
  start with the name until the start without it. Before the one and after the
  other the directory is like any other of SOURCE, and dcfs must see every
  change. A program that still has a file open or mapped from below then, or
  that has a file from below which has kept only links outside, must not write
  to it any more, nor link it below again through `/proc/self/fd`. A writer that
  a dead dcfs mount still holds open below the name (see "Shutdown, crashes and
  restarts") writes to the raw directory, outside dcfs's view.
- **Only what is below a name may change natively**: not an outer file by a new
  link below (`ln OUTER .snapraid/x` by the raw paths changes the outer file's
  link count), nor the place of an outer directory (`mv` by the raw path).
- **While a name is set, the kernel asks dcfs for each file name again**, as one
  may be moved below by a client: a `stat` by path of a file then makes a
  `LOOKUP` request of dcfs each time, which it answers from its cache, with no
  disk access. Attributes, and the names of directories, stay in the kernel.
- **The first time that dcfs records an object with a name set, it marks it as
  if it had been changed**: it may have come out from below a moment ago, by a
  change that a power loss undoes. So after a first `find` a sync point has
  every object to look at once, which on xfs sends the disk one flush for each
  file found, and a reboot before that makes dcfs read them all again at its
  start, while the disk is awake. That is so at each reboot, until something is
  changed through dcfs and a sync point follows. On ext4 the `find`'s own sync
  point clears no mark, nor does it on a filesystem dcfs has no choices for.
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
[Limitations](limitations.md).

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
  with `EACCES` (see [Limitations](limitations.md), on the ACL of a FIFO).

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
[Installing](#installing)); unmount a tree with `umount -R /data`.

**With systemd**, `systemd-fstab-generator` turns each line into a mount unit at
boot and at `systemctl daemon-reload`;
`systemd-escape -p --suffix=mount /data/sub` prints a unit's name
(`data-sub.mount`). The unit is finished when `mount.dcfs` exits, which it does
once dcfs answers the kernel's first request, so units that depend on the mount
start when dcfs is serving. A mount unit requires and orders after the mount
units of the directories above its mount point, so parents mount first and
stopping a parent stops its children. systemd does not see what a line needs
besides its mount point: a SOURCE that is itself a mount, and a cache database
on another filesystem, need `x-systemd.requires-mounts-for=` on the line (for
example `x-systemd.requires-mounts-for=/var/lib/dcfs`). Restart one instance
with `systemctl restart data-sub.mount`: systemd calls a mount unit stopped when
`umount` returns, and `umount.fuse.dcfs` returns when the daemon has exited,
having let go of its cache database first, so the start finds the cache database
free. A daemon killed by systemd's stop timeout may leave it locked for an
instant longer (see [Limitations](limitations.md)).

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

```text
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

```bash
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
way ([Limitations](limitations.md)). dcfs writes no line to `/etc/mtab`:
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

`fsck.dcfs` is what `fsck(8)` runs for a `dcfs` fstab line (install it like the
other helpers, [Installing](#installing)); `fsck -A` runs it for a
non-zero sixth field, systemd does not (see [Running under
systemd](#running-under-systemd): use `0` there and run it by hand). It checks
the cache database:

1. **The backing filesystem**: dcfs serves a directory, so there is no device
   to check; it notes that and goes on.
2. **The cache database**: that no daemon holds it (reported, never waited
   for), SQLite's `integrity_check`, the schema version, that every stored flag
   is 0 or 1, and that a clean-shutdown flag goes with no file held open for
   writing. A dirty set left by a crash or by a clean shutdown is not an error:
   the next mount recovers or keeps it. A cache that is corrupt is **rebuilt,
   not repaired**: with `-a`, `-p` or `-y` the file (with its `-wal` and `-shm`)
   is deleted and one line on the standard error says that the next mount starts
   cold; with `-n`, or with no mode flag, it is only reported.
   Before a repair, unmount every dcfs mount of the source, or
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

dcfs assumes nothing else changes the backing tree. If something did (a restore,
an administrator working on the raw filesystem, another machine writing to an
NFS export), dcfs notices only what a request it makes anyway reveals, logs a
WARNING saying `out-of-band change on the backing filesystem (unsupported)` and
adopts what it sees. Anything it answers from the cache alone stays stale, and
the kernel keeps serving the attributes and names it already holds until it
evicts them, which may be never: they do not expire. A restart does not make
dcfs re-read: a cleanly stopped instance trusts its database.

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
`/sbin/fsck.dcfs` (and `/sbin/umount.fuse`, if you chose it) are symbolic links
to the binary (see [Installing](#installing)) and need no change.
Unmounting shuts the daemon down cleanly (see "Shutdown, crashes and
restarts"), so the cache is kept, by a version with a newer schema than the
database's too, which brings the database up to its own at the first start, in
one transaction. That is so from 0.3.0 on: over a cache of 0.2 a newer version
starts a cold cache in its place (a WARNING says so), but refuses to start
while an earlier dcfs mount of the source still lives, which a program's open
file keeps after a dead daemon or `umount -l`.
After the first start of a newer version over a cache of 0.3.0, dcfs keeps
every name and listing, but reads the owner, mode, size and xattrs of each file
again when they are next used: 0.3.0 did not record how the source's mount maps
user and group ids.
A version refuses a database whose schema is newer than it knows (after a
downgrade, delete the database as
[Wiping the cache of one instance](#wiping-the-cache-of-one-instance) says).
Exported instances need `sudo exportfs -f` afterwards (see "Exporting over
NFS"). Programs using the mount have to be stopped, or the unmount fails with
`EBUSY`.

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
| WARNING `forgot N rows of objects removed by mutations the last run's end cut short` | Recovery housekeeping after a crash; informational. |
| WARNING `recovery: kept N rows whose handles answer ESTALE: their objects are gone, or cannot be read` | At a start after a crash: dcfs cannot tell which, so these entries stay, and a file that the disk can read again later keeps its NFS handle. Of removals that the crash cut short it is no fault; else check the backing filesystem's health. |
| WARNING `periodic sync of the backing filesystems failed, keeping N dirty rows; the last sync point that succeeded was D ago (while it fails the same way, at most one such line a minute): ...` (or `no sync point has succeeded since the start D ago`) | A sync of the backing filesystem, or of one file or directory, failed: the filesystem has errors, went read-only or is gone. Nothing is lost in dcfs (the entries stay dirty and cost a larger re-read after a crash), but nothing written through dcfs since D ago is known durable on the backing filesystem, and the dirty rows grow by one per file changed or first opened, deleted ones included (about 9 to 15 bytes each in the cache database, derived from SQLite's file format for ids below 2^28 and the row's `seq` below 2^31, not measured). Look at the kernel log. dcfs tries again after the next change; the first failure after a success, and one with another error than the last line's, is always logged; the same failure again at most once a minute. |
| WARNING `sync point: passed over N changed objects whose handles answer ESTALE, not known to be gone (...); their rows stay (said once of each)` | dcfs cannot tell whether these files are gone, so it neither syncs nor forgets them. It costs their space in the cache; everything else was synced. It comes also of a file that was changed through dcfs below a name before it was in `dcfs.mountpoints`, and then deleted in the raw directory: that is no fault. If the files are there, check the backing filesystem's health. |
| WARNING `sync point: the data of inode N could not be written; its row stays dirty until the machine starts again: ...`, or `data of inode N was not written: ...; its row: ...` | A file's data (or, on a filesystem dcfs has no choices for, a directory's) did not reach the disk. In the first case dcfs's own sync was told, and tells the next `fsync` of each program that has or opens the file; in the second a program was told by its own write or `msync`, and dcfs heard of it when the file was closed. The file's size on the disk may be the old one. Look at the kernel log. |
| WARNING `the source's mount has lazytime, or its flags cannot be read: each file that changes gets an fsync of its own at a sync point` | At start, on ext4: a commit of the journal does not write the times that `lazytime` holds back, so each changed file is synced by itself, which sends the disk more flushes. |
| WARNING `no sync timer: ...` | The kernel gave dcfs no timer. Sync points then come only with requests, and one may wake a sleeping disk. |
| ERROR `the cache database's storage failed (...) ... dcfs discarded the cache, renaming it to X.poisoned (and its -wal.poisoned and -shm.poisoned), and stops ...` (with `sync point: fsync of the cache's WAL failed; dcfs discards the cache and stops: ...` before it when a sync point's fsync failed) | The cache database's disk failed an fsync of its WAL (an I/O error), or a write of a commit. Linux reports a failed writeback to one fsync only; later fsyncs return 0 (`Documentation/filesystems/vfs.rst`, "Handling errors during writeback", Linux v7.3-rc7), while the pages it could not write may never reach the disk (`fs/ext4/page-io.c:ext4_finish_bio`, Linux v7.3-rc7), and SQLite's recovery stops at the first WAL frame that is missing, so no later commit could be trusted to survive a power loss. The request that hit it got `EIO` (an `fsync` through dcfs, or a change whose first step failed); dcfs serves nothing more, renames the cache database, its `-wal` and its `-shm` to `*.poisoned` (replacing an older set) for a later look, and exits with status 32, leaving its mount dead (`Transport endpoint is not connected`). Check the cache's disk, unmount the dead mount (`umount -l MOUNTPOINT` if it is busy) and mount again: the next start makes a fresh cache. Delete the `*.poisoned` files when you no longer want them. If the line says the rename failed, unmount every dcfs mount of the source without `-l`, or reboot, and then delete the cache database and its `-wal` and `-shm` before mounting again. |
| ERROR `...: database disk image is malformed [...] [rus.har.mn/dcfs/status/errno='EIO'] ...` | SQLite could not read the cache database: its disk or filesystem refused a read (SQLite reports a read's I/O error as a malformed database; on Linux 6.6 to 6.14 an ext4 that hits an error under `errors=remount-ro` refuses every read after it), or the file is damaged. The request got `EIO`, as every request that needs the cache will. Fix the cache's disk and restart dcfs; if the database itself is damaged, unmount every dcfs mount of the source without `-l`, or reboot, and then delete it (the next start begins with an empty cache). |
| INFO `The daemon of an earlier mount (device M:N) is still shutting down (/run/dcfs/M_N.lock is locked); waiting for it to exit` | A mount got the device number an earlier mount had, and that mount's daemon is still finishing (closing its database). The new daemon waits for it, with no timeout, and goes on; the mount point is not served until then. Ctrl-C ends `mount`, not the daemon: `kill` it to cancel. See [Limitations](limitations.md). |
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
| ERROR `cannot restore root's filesystem credentials after a request, exiting at once: ...` | After acting as a caller, dcfs could not switch back to root (the kernel could not allocate the group list: memory is short). It must not touch the backing filesystem as the wrong user, so it ends at once, with exit status 32 and without a clean shutdown, leaving its mount dead (`Transport endpoint is not connected`) for you to unmount; the next start recovers the entries that were dirty. Look at the kernel log for memory pressure, then unmount the dead mount (`umount -l MOUNTPOINT` if it is busy) and mount again. |

A start that fails prints its reason on the standard error of `mount`, with
exit status 32 (or 1 for a usage mistake). The
common reasons:

- `Cache database X is in use by another dcfs process`: another instance has
  that database; two daemons cannot share one. After an unmount that did not
  wait for its daemon (see [Limitations](limitations.md)) it is the old daemon,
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
- `... is on a filesystem whose superblock is read-only`
  `under a read-write mount`: the filesystem went read-only after an error;
  unmount, check and mount it again.
- `dcfs.cache_db is required`.
