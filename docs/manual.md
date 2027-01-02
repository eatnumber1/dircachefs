<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# The dcfs manual

For whoever runs dcfs. The man page dcfs(8) is made from this page, from
"Usage" on, and from [Limitations](limitations.md).

## Requirements

- **Root, with every capability.** There is no unprivileged mode. `mount.dcfs`
  refuses to start as another user, as the root of a user namespace other than
  the host's, and as a root that lacks a capability (a container's default set
  lacks some); it names each one missing.
- **Linux 6.18 or later.** The tests run on 6.18, the minimum supported kernel,
  and the newest stable release; the versions between are assumed to work. Two
  legacy `6_12` guests (`source_id_map_test_6_12`,
  `fault_shutdown_test_ext4_6_12`) and the `plant_attribute_a_mount_asked_in_turn`
  attribute canary on Linux 6.12 stay until D2 of row F1431 drops the product
  branches they guard. dcfs does not compare the release at the start, but
  refuses a kernel that lacks a FUSE feature it cannot do without (see
  [Limitations](limitations.md)).
  - `CONFIG_FUSE_PASSTHROUGH` lets the kernel read and write a file's data on
    the backing filesystem directly. Without it dcfs does that itself.
  - `CONFIG_PERF_EVENTS`, which distribution kernels have, is required: dcfs
    uses it to tell a `chown` from a write, and does not start without it.
  - `CONFIG_CROSS_MEMORY_ATTACH` is needed only to forward `FS_IOC_SHUTDOWN`,
    which fails with `ENOTTY` without it, and with `EPERM` where a security
    module refuses dcfs the call (Yama's `ptrace_scope` 3).
  - In a container, the seccomp filter must allow `fchmodat2(2)`, as Docker's
    current default does. Otherwise every `chmod` through dcfs fails. It must
    allow `perf_event_open(2)` too, or dcfs does not start; Docker's default
    does for a container with `CAP_SYS_ADMIN`.
- **The FUSE control filesystem.** dcfs mounts it for itself, where no mount
  table shows it, and does not start if that fails. The daemon does not need
  `/sys/fs/fuse/connections`; the unmount helper does (see
  [Limitations](limitations.md)).
- **No time limit on FUSE requests.** Leave the sysctls
  `fs.fuse.default_request_timeout` and `fs.fuse.max_request_timeout` (Linux
  6.15 and later) at 0, their default. With either set, the kernel aborts the
  dcfs mount when a request takes longer than the limit, so a limit shorter than
  the disks' slowest answer, spin-up included, ends the mount. dcfs warns of a
  limit when it starts, and serves. It does not look again later: a change
  counts from the next mount.
- **SOURCE on ext4, xfs or btrfs**, which the tests cover. Another filesystem
  needs file handles (`name_to_handle_at(2)`) and a UUID that
  `FS_IOC_GETFSUUID` reports; dcfs serves it with a warning. ZFS reports none,
  so dcfs refuses it.
- **The cache database on a filesystem whose crash behaviour is known to be
  safe**: xfs, btrfs (`nodatacow` too), or ext4 with a journal and
  `data=ordered` (the default) or `data=journal`. On ext4 with `data=writeback`
  or without a journal, a power loss can leave a torn or stale cache that dcfs
  then serves wrongly. No other filesystem has been examined. dcfs warns of such
  a place at each start, and serves. A cache on a tmpfs is lost with the
  machine's memory, so the next start is a cold one; dcfs does not warn of it
  ([An in-memory cache](#an-in-memory-cache)).

An overlayfs, such as Docker's storage, can have a directory of dcfs as a layer
if SOURCE is on ext4, xfs or btrfs. If SOURCE is on an overlayfs whose own layer
is on another overlayfs, the kernel grants no passthrough, and nothing can be
stacked on dcfs.

## Installing

The daemon is `bazel-bin/dcfs/dcfs`. It needs **Linux 6.18 or later** and
**glibc 2.38 or later** (`kGlibcFloor` in `tools/shipped_glibc.h`), so it does
not run on Alpine and other musl systems. Everything but glibc is linked in.
`//dcfs:main_static` is for the tests only.

```bash
sudo install -m 0755 bazel-bin/dcfs/dcfs /usr/local/bin/dcfs
sudo ln -s /usr/local/bin/dcfs /sbin/mount.dcfs    # mount -t dcfs runs this
sudo ln -s /usr/local/bin/dcfs /sbin/mount.fuse.dcfs    # and this, on a remount
sudo ln -s /usr/local/bin/dcfs /sbin/umount.fuse.dcfs   # systemd's unmounts run this: it waits for the daemon
sudo ln -s /usr/local/bin/dcfs /sbin/fsck.dcfs     # fsck on a dcfs line runs this
sudo ln -s /usr/local/bin/dcfs /sbin/umount.fuse    # optional: a plain `umount PATH` waits too (below)
```

**The unmount helper** makes `umount` return only when the daemon has exited.
`systemctl restart`, `umount X && mount X` and a reboot depend on that: without
it `umount` returns while the daemon is still closing its cache database. The
helper runs `umount -i`, with the same flags, messages and exit status, and then
waits, with no timeout. With `-v` it says what it unmounts and that it waits. It
only unmounts a mount that is not dcfs's. [Limitations](limitations.md) says
when it cannot wait.

Which name `umount(8)` looks for depends on how it finds the mount:

- `umount.fuse.dcfs` for `umount -c`, which systemd runs. Only dcfs's mounts use
  this name.
- `umount.fuse` for a plain `umount PATH`, of any FUSE filesystem. So this link
  is your choice: do not make it if the machine has an `umount.fuse` already.

## Usage

```text
mount.dcfs SOURCE MOUNTPOINT [-sfnv] [-N ns] -o OPTIONS
```

`mount(8)` runs `mount.dcfs` for a mount of type `dcfs`, as in
`mount -t dcfs -o cache_db=/var/lib/dcfs/media.db /srv/media /mnt/media`.
SOURCE is the directory to cache; MOUNTPOINT is where dcfs appears.
`mount.dcfs -V` prints the version. `-f` checks the options and mounts nothing;
`-s`, `-n` and `-v` are accepted and ignored; `-N` is not supported. The same
binary run as `dcfs` has only `--help` and `--version`.

`mount.dcfs` returns once dcfs is serving, or with a message on its standard
error and an exit status as `mount(8)` has them: 1 for a usage mistake or a
refusal to run (an unknown option, not root), and 32 for a start that failed. A
daemon that later stops because of a failure (a failed read of `/dev/fuse`, a
failed fsync of its cache) exits with 32 too.

Relative paths (SOURCE, MOUNTPOINT, `cache_db`) start at the working directory
of that moment. dcfs must run as root, so fstab's `user` option cannot work.

To fill the cache up front, for example after the first mount or before you
rely on the disks staying spun down, run `find /mnt/media -xdev > /dev/null`
(`-xdev` keeps it out of other filesystems mounted below). After one such walk
every listing is complete, and later lookups, of missing names too, are answered
without the disks.

### Options

Any option that is neither in the table nor a logging flag (see "Flags") is an
error, also one of the filesystem that holds SOURCE (`subvol=`, `noatime`, ...):
dcfs makes no mount to give it to.
The exceptions are mount(8)'s generic flags. `nosuid`, `nodev` and `noexec` are
set on the dcfs mount if the backing mount has them or the line asks for them. A
`suid`, `dev` or `exec` where the backing mount has the opposite is refused, so
the dcfs mount is never looser than the backing.

| Option | Default | Meaning |
|---|---|---|
| `cache_db` | (required) | The SQLite cache database, created with mode 0600 if missing. Put it on an SSD, not on the backing disks, and on a local filesystem: dcfs does not start if SQLite cannot use WAL mode there. While dcfs has it open no other program can read it (`sqlite3` says `database is locked`), and dcfs does not start while another program, an idle `sqlite3` shell too, has it open. It holds every cached name, attribute, xattr and symlink target, so think before you let others read it. If its directory is missing it is created with mode 0700. dcfs does not check or change the mode or the owner of a directory or a database that is there already, and follows a symlink to the database. |
| `ro` | off | Mount dcfs read-only. The backing directory is not made read-only: remount its mount for that. Of `ro` and `rw` the last one named wins. See "Remounting" to change it later. |
| `foreground` | off | Stay in the foreground, and log to standard error only (debugging, tests). |
| `mountpoints` | (none) | A name of SOURCE's root (no `/`) where a mount, such as a bind of the raw directory, is expected; give the option once per name. dcfs serves it as an empty directory, refuses changes at or in it with `EROFS`, and never caches what may be below it. Each must be a directory on the backing at the start. See "Binding a raw directory over its name". |
| `context` | (none) | The SELinux label of the dcfs mount, the kernel's `context=`. Put a label that has commas in double quotes right after the `=` (`context="system_u:object_r:t:s0:c1,c2"`). Mind the closing quote: without it mount(8) drops the option and the rest of the line without a word, and dcfs cannot see it. Where SELinux is off, mount(8) removes the option before dcfs runs, and the mount has no label; `mount.dcfs` run directly refuses it there. A remount cannot change the label, and ignores it with a warning. |

Up to 0.3.0 the names of dcfs's options had a prefix (`dcfs.cache_db`,
`dcfs.ro`). A line that still has it is refused as one with an unknown option.

A comma ends an option, so the value of `vmodule` cannot contain one.

**`allow_other` is always on**, so users other than root, and nfsd, can reach
the mount; the kernel checks the mode bits of every access. A line that names
`allow_other` is refused with exit status 1. For a mount that only root can
reach, make it below a directory that only root can search.

`mount`, `df` and `findmnt` show SOURCE as it was given to `mount.dcfs` as the
mount's source, and `fuse.dcfs` as its type.

### Flags

dcfs has no flags of its own; `dcfs --version` prints the version. The logging
flags at the end of this section are given as options, e.g. `stderrthreshold=0`.

**What the kernel caches never expires**: names, missing names and attributes.
Every change goes through dcfs, and dcfs drops what a change makes stale from
the kernel's caches before it replies. Only a file that is open for writing, or
was and is still known to the kernel, has each `stat` ask dcfs.

**When changes become durable** follows the kernel's own writeback
(`/proc/sys/vm`), so that dcfs wakes a disk no sooner than the kernel would:

- **The periodic sync point.** 10 seconds after the kernel should have written a
  change back, dcfs makes sure that it is on the disk, and then makes its own
  cache durable. That is `vm.dirty_expire_centisecs` and one
  `vm.dirty_writeback_centisecs` after the change, plus the 10 seconds: 45
  seconds by default. A request that comes earlier, but at least one
  `vm.dirty_writeback_centisecs` after the last sync point, does the same for
  the changes that are old enough. Without a change there is no timer. dcfs
  serves requests in between.
- **An access time alone** waits for `vm.dirtytime_expire_seconds` instead (12
  hours by default) if the backing is mounted `lazytime`, or if dcfs cannot read
  its mount flags.
- **`vm.dirty_writeback_centisecs = 0`** turns the periodic sync point off, as
  it does the kernel's writeback. A sync point then comes only with a request
  that finds a change past its expiry, and what was only cached waits for the
  next `fsync`, change or clean shutdown to become durable in the cache.
- **A change of these three settings** (`sysctl -w`) takes effect at dcfs's next
  request. One made through another mount of proc is not seen.
- An `fsync` through dcfs is a sync point of that one file or directory. It does
  not move the next periodic one.

**The logging flags** are Abseil's, with its semantics:

- `stderrthreshold` (default `WARNING`): Lines at this level or above go to
  standard error (in a daemon: to syslog). `stderrthreshold=0` (or `INFO`) adds
  the lifecycle lines: the start, the recovery, each sync point and its
  duration, the shutdown and why, and the first backing access after an idle
  period. `ERROR` hides warnings.
- `minloglevel` (default `0`): Lines below this level (0 INFO, 1 WARNING,
  2 ERROR, 3 FATAL) are dropped everywhere, whatever the threshold.
- `v` (default `0`): Enables verbose lines up to this level: `1` is one line per
  request that reached the backing filesystem, and why (and, on a cold listing,
  each btrfs subvolume that dcfs serves as an empty stub: see Limitations); `2`
  is every request with its reply; `3` adds the SQL statements. Verbose lines
  are INFO lines: also pass `stderrthreshold=0`.
- `vmodule` (default (empty)): Verbosity per source file, e.g.
  `vmodule=backing=2`, overriding `v` for those files.

An error is what dcfs itself failed at; a warning is what it noticed or
survived. An errno answer such as `ENOENT`, `ESTALE` or `EINTR` is not logged.

**The dcfs mount has the backing mount's `nosuid`, `nodev` and `noexec`**, as
they are when dcfs starts. So over a backing mounted without them, setuid
binaries, file capabilities and device nodes work on the dcfs mount as they do
on the backing. To be stricter, name the flags on the dcfs line, or mount the
backing stricter and start dcfs again: it does not see a later bind remount.

### Example

```bash
sudo mkdir -p /var/lib/dcfs /mnt/media
sudo mount -t dcfs -o cache_db=/var/lib/dcfs/media.db \
    /srv/media /mnt/media
```

(Where `mount` does not run mount helpers, run `mount.dcfs` itself with the
same arguments, e.g. `sudo mount.dcfs -o ... /srv/media /mnt/media`.)

The first lookup of a name reads the backing disk and records everything about
what it finds (attributes, file handle, symlink target, xattrs), and so does the
first listing of a directory, of each file whose attributes it is asked for: an
`ls` that shows names alone may read just those. A directory listed to its end
once, by `find /mnt/media -ls` or `ls -lR`, is read from the cache afterwards,
also after dcfs is restarted. Opening a file for reading or writing does spin
the disk up.

### Remounting

`mount -o remount,ro /data` makes the dcfs mount read-only, and
`mount -o remount,rw /data` makes it read-write again. mount(8) puts the options
of the matching fstab line before the ones you give, and of `ro` and `rw` the
last one wins: so `remount,rw` makes a mount writable whose line has `ro`, and a
bare `remount` makes it what the line says.

Nothing else changes: neither the underlying filesystem's options, nor the
running daemon, nor the dcfs mount's other flags. dcfs's own options are checked
and ignored. Native options (`noatime`, `sync`, `vers=4.2`, ...) are ignored
with a WARNING that names them, since they may come from the fstab line; those
that mount(8) itself reads (`rw`, `defaults`, `nofail`, `_netdev`, `noauto`,
`user`, `x-*`, ...) are ignored without one. To change other options, unmount
and mount again. A mount point that is not a dcfs mount is refused.

**A read-only remount makes everything durable** that was written through the
mount, as one of ext4, xfs or btrfs does. It wakes the backing disks if anything
is unwritten.

- It fails with `EBUSY` while a program has a file of the mount open for
  writing, or mapped shared and writable, even if it has closed the descriptor.
- If the sync fails, the remount fails with the reason, over btrfs too (a native
  btrfs ignores that), and nothing is known to be durable. The helper puts the
  mount back as it was. The mount stays read-only only if the backing itself is
  read-only, or if putting it back fails, which the message says. If the cache's
  own disk failed, the daemon has ended: unmount the mount.
- On a dead mount (its daemon gone) it fails at once with
  `Transport endpoint is not connected`: unmount it instead.
- The sync is done by the helper `mount.fuse.dcfs`. A remount that runs no
  helper (`mount -i`, or a program's own `mount(2)`) syncs nothing below dcfs
  (see "Limitations").

The underlying mount is yours, and can be remounted directly while no dcfs mount
covers it (`mount -o remount,ro /srv/media`). dcfs then sees the filesystem go
read-only, and its writes fail with `EROFS`.

### Making a dcfs mount durable

`fsync` and `fdatasync` of a file or directory through dcfs are the backing
filesystem's own. `sync(2)` and a read-only remount (above) sync the backing
filesystems too. The one exception is a file that the kernel serves without
passthrough and a program changes through a shared `mmap`: use `fsync` or
`msync(MS_SYNC)` of the file there (see "Limitations").

**Unmounting or stopping dcfs makes nothing durable.** Its shutdown makes no
request to the backing disk, unlike the unmount of a local filesystem. What was
written through dcfs is then in the backing filesystem, which stays mounted, and
becomes durable when the kernel writes it back or that filesystem is unmounted,
as at an orderly system shutdown. If the power fails before that, it is lost.

- With the kernel's defaults that usually takes a minute or two at most. On a
  backing filesystem mounted `lazytime`, a file's times can take up to a day.
- With the kernel's periodic writeback off (`vm.dirty_writeback_centisecs=0`)
  there is no limit.
- To be sure, run `sync`, before or after the unmount.

`syncfs(2)` of a dcfs mount makes nothing durable either: the kernel does not
pass it on (see "Limitations"). A program that wants its effect makes the
`DCFS_IOC_SYNC` ioctl on any file of the mount: `ioctl(fd, _IO(0xDC, 1))` in C
(`<sys/ioctl.h>`), or `dcfs::kDcfsIocSync` from `dcfs/dcfs_ioctl.h` in C++.

- It runs `syncfs` of the backing filesystem and makes dcfs's cache durable. It
  returns 0 only if all of that succeeded: everything written through the mount
  before the call is then durable, as far as the backing's own `syncfs` tells
  (see "Limitations", "A failed ext4 journal commit").
- Any user may make it, as any user may call `sync(2)`.
- It fails with the backing's own error, with `EROFS` if the backing went
  read-only during the run, with `EIO` if the cache's disk failed (dcfs then
  stops), and with `ENOTTY` on a filesystem that is not
  dcfs or from an older dcfs.
- Every other request through the mount waits while it runs.

### Logging

A daemonized dcfs (the default) logs to syslog under the identity `dcfs`,
facility `daemon`. Under systemd, `journalctl -t dcfs` shows it. With
`foreground` it logs to standard error only.

`stderrthreshold` sets the level from which a line goes to syslog, or to
standard error with `foreground`. The default, `WARNING`, gives warnings and
errors only. `stderrthreshold=0` adds the lifecycle lines, and `v` and `vmodule`
need it too. At `v=2` or more dcfs logs every request, which is a lot for
syslog.

The daemon's standard error goes to syslog too, so that what a C library or
another library writes there, such as the message of an abort, is in the log.
Such a line has no `dcfs` identity or `daemon` facility: the syslog daemon
files it under its own default, so `journalctl -t dcfs` may not show it, while
`journalctl -u` of the mount unit does. It is not subject to
`stderrthreshold`. It is lost if the syslog daemon restarted and dcfs has
logged no line since.

A mistake found before the daemon forks (a bad option, not root) and a start
that fails are printed by `mount.dcfs` on its standard error, not in syslog.

dcfs never waits for the syslog daemon. A line is lost when its queue is full or
when no syslog daemon runs; the next line that gets through is preceded by a
warning that says how many were lost. If none runs as dcfs starts, `mount.dcfs`
warns of it, and the mount succeeds. dcfs connects again when the syslog daemon
restarts, except in four cases, which need an unmount and a mount:

- its socket is not on tmpfs (`/dev` and `/run` are, unless a container or
  chroot has them elsewhere);
- the directory of its socket was replaced;
- `/dev/log` was a symbolic link that led nowhere when dcfs started;
- the socket is itself a bind mount, such as a `/dev/log` given to a
  container.

### The bind form and the native bind recipe

dcfs opens SOURCE where it is, and then serves a private clone of the mount that
holds it (`open_tree(2)`), which is in no mount table. For you that means:

- The mount that holds SOURCE stays reachable at its path, and `umount` of it
  fails with `EBUSY` while dcfs runs.
- A mount below SOURCE is not served, only the directory that it covers (see
  [Instances, trees and boundaries](#instances-trees-and-boundaries)).
- dcfs takes the flags of SOURCE's mount (`ro`, `nosuid`, `noatime`, ...) as
  they are when it starts. It does not see a later bind remount of that mount:
  stop dcfs and start it again. A remount of the filesystem itself
  (`mount -o remount,ro` without `bind`) reaches it at once.

**Mounting over the source directory.** dcfs uses no path after its start, so it
can be mounted on SOURCE itself:

```bash
sudo mount -t dcfs -o cache_db=/var/lib/dcfs/media.db \
    /srv/media /srv/media
```

Everything that used `/srv/media` before now goes through dcfs and cannot
bypass it by accident. That is the easiest way to give dcfs the exclusive access
that it needs (see [Limitations](limitations.md)). Unmounting dcfs brings the
original directory back.

**The native bind recipe: consumers' paths unchanged, a raw path for the tools
that need the real filesystem.** Snapshot and parity tools (snapper, snapraid)
need the real filesystem, not a FUSE mount. Bind the directory to a raw path for
them first, and then mount dcfs over the original path:

```bash
mkdir -p /srv/raw/media
sudo mount --bind /srv/media /srv/raw/media          # the kernel's bind
sudo mount --make-private /srv/raw/media             # see below
sudo mount -t dcfs -o cache_db=/var/lib/dcfs/media.db \
    /srv/media /srv/media                            # dcfs over the original
```

Do not leave `--make-private` out: where mounts are shared, as systemd makes
them, the raw path would show dcfs too. What the tools write into the tree is an
out-of-band change (see [After an out-of-band
change](#after-an-out-of-band-change)).

In fstab under systemd do it the other way round, since a raw bind there would
be a cycle (`Transaction order is cyclic`): mount the disk once, at the raw
path, and dcfs on the consumers' path:

```text
UUID=aaaa-aaaa   /srv/raw/media  ext4  defaults                                                       0 2
/srv/raw/media   /srv/media      dcfs  nofail,x-systemd.requires-mounts-for=/srv/raw/media,cache_db=/var/lib/dcfs/media.db  0 0
```

### Instances, trees and boundaries

Run one dcfs per backing filesystem: each ext4 or xfs filesystem, each btrfs
subvolume. One filesystem's cache can then be wiped, or its daemon restarted,
without touching the others.

To make a tree of them, mount the parent, and then mount the child on an (empty)
directory inside the parent's mount. The child's SOURCE is its own filesystem,
not a path inside the parent:

```text
/srv/raw/data  /data      dcfs  nofail,x-systemd.requires-mounts-for=/srv/raw/data,cache_db=/var/lib/dcfs/data.db      0 0
/srv/raw/sub   /data/sub  dcfs  nofail,x-systemd.requires-mounts-for=/srv/raw/sub,cache_db=/var/lib/dcfs/data-sub.db  0 0
```

The parent must be mounted first: `mount -a` goes by the order of the lines, and
systemd by the paths. `umount -R /data` unmounts the child first.

**What a mount below SOURCE does.** Nothing: dcfs shows the directory or file
that the mount covers, whether it was made before dcfs started or after.

- A file made through dcfs at such a name goes into the covered directory. The
  host sees it there only once its own mount is gone.
- `rmdir`, `rename` and `unlink` of a name the host has a mount on fail with
  `EBUSY`, as they do natively.

So mount or bind what should appear at a name over that name of the dcfs mount,
in an fstab line after dcfs's. Requests below it never reach dcfs, and `umount`
of dcfs fails with `EBUSY` until it is unmounted.

**Binding a raw directory over its name.** This lets a tool change part of the
backing filesystem natively. Bind the raw path of a directory of SOURCE's root
over the same name in the dcfs mount, and name it in `mountpoints`. Everything
below that name is then outside dcfs's cache and outside the exclusive-access
requirement. SnapRAID's native snapshots are the case it was made for. On btrfs
it keeps its snapshots in `.snapraid`, an ordinary directory, and leaves out the
subvolume `snapraid-ignore`:

```text
/srv/raw/disk1                  /srv/disk1                  dcfs  nofail,x-systemd.requires-mounts-for=/srv/raw/disk1,cache_db=/var/lib/dcfs/disk1.db,mountpoints=.snapraid,mountpoints=snapraid-ignore  0 0
/srv/raw/disk1/.snapraid        /srv/disk1/.snapraid        none  bind,x-systemd.requires-mounts-for=/srv/raw/disk1,nofail  0 0
/srv/raw/disk1/snapraid-ignore  /srv/disk1/snapraid-ignore  none  bind,x-systemd.requires-mounts-for=/srv/raw/disk1,nofail  0 0
```

To set it up:

- **Give the option once per name.** Mount options are split at commas, so
  `mountpoints=a,b` would make `b` an option of its own, which is refused.
- **Make the directory before the first mount with the option**, or dcfs refuses
  to start. If the tool made it natively while dcfs ran without the option, dcfs
  does not show the name and the bind fails with `ENOENT`; a start with the
  option mends that.
- **List the tree once after setting a name** (`find MOUNTPOINT -ls`), while the
  disk is spinning anyway. dcfs forgets what may be below the name (logged at
  INFO, `mountpoints: N cached rows may be below a name ...`), and reads those
  that are outside after all again when each is next used.
- **Watch for a missing bind yourself**, with `systemctl --failed`, an
  `OnFailure=` drop-in for the bind's mount unit, or `findmnt` of the mount
  point. dcfs does not detect it.

What you can rely on, and what you must keep to:

- **While the bind is there, the tool may change anything below it**: create,
  rename and delete, subvolumes included. No such change reaches dcfs, and a
  deleted snapshot's space is freed at once.
- **Without the bind, the name is an empty directory of dcfs's own**, whatever
  the raw directory holds. Every change at or below it is refused with `EROFS`,
  so a tool that runs while the bind is missing fails instead of writing into
  dcfs's view. A `stat` shows the raw directory's owner, group, mode and
  extended attributes, with two links and the epoch as its times. systemd looks
  at the directory at each boot before it mounts the bind, so the INFO line
  `reached mountpoint .snapraid before anything was mounted over it` is no sign
  of a missing bind.
- **Native changes may begin with the first start with the name, and must end
  before the start without it.** A program that still has a file from below open
  or mapped at either moment must not write to it any more, nor link it below
  again through `/proc/self/fd`.
- **Only what is below a name may change natively.** Do not link an outer file
  below by the raw paths (that changes its link count), nor move an outer
  directory there.

What the option changes elsewhere:

- **An NFS client cannot move a directory across the name** if it has handles
  below it from before the option was set: the rename or exchange fails with
  `EXDEV`, and `mv` then copies. Files can be renamed and linked across.
- **What an NFS client has in use below the name can be opened by its path**
  (`.snapraid/x`), by whoever the raw directory lets search it, though a listing
  does not show it.
- **dcfs never serves what may be below a name from its cache**, not to such a
  handle either, nor by a hard link outside. After a crash it forgets again what
  may be below.
- **The kernel asks dcfs for each file name again**, as a client may have moved
  one below. dcfs answers from its cache, with no disk access.
- **The first record of each object counts as a change**, since the object may
  have come out from below a moment ago, by a change that a power loss undoes.
  So the sync point after the first `find` has every object to look at, which on
  xfs is one flush of the disk for each file, and a reboot before it makes dcfs
  read them all again. On ext4 that is so at each reboot until something is
  changed through dcfs and a sync point follows.

**Without `mountpoints`** the tool works as well while the bind is there. But if
the bind is ever missing, or a program opened the directory before the bind,
dcfs silently serves what it cached, such as the empty directory without the
tool's snapshots, or lists the directory from the disk, with an
`out-of-band change` WARNING. Such a listing of btrfs snapshots keeps each one's
space allocated, after its deletion too, until dcfs stops. systemd makes such a
listing at every boot. So name every bound directory in `mountpoints`.

**What a btrfs subvolume below SOURCE does.** dcfs shows it as a stub: it is
listed and can be `stat`ed, and is a mount point for what you bind over it, but
nothing inside it is served. dcfs says so at `v=1`. Its inode number is 2^63
plus its tree id, which differs from the native one, and stays the same across
restarts and after the cache is wiped. [Limitations](limitations.md) has the
details.

**Case-insensitive and encrypted directories.** dcfs cannot cache the names in a
directory with `chattr +F` or one encrypted with fscrypt, so it serves none. As
SOURCE, one fails the mount. Below SOURCE it is an empty stub, and dcfs logs an
ERROR that names it. To use it, bind the directory itself over its name and name
it in `mountpoints` if it is in SOURCE's root:

```sh
mount --bind /srv/raw/data/private /data/private
```

### Running under systemd

dcfs mounts from `/etc/fstab` like any other filesystem, with or without
systemd. There is no unit file to install.

```text
# SOURCE          MOUNTPOINT     TYPE  OPTIONS                                                                                             DUMP PASS
UUID=aaaa-aaaa    /srv/raw/data  ext4  defaults                                                                                            0 2
/srv/raw/data     /data          dcfs  nofail,x-systemd.requires-mounts-for=/srv/raw/data,cache_db=/var/lib/dcfs/data.db             0 0
/srv/raw/sub      /data/sub      dcfs  nofail,ro,cache_db=/var/lib/dcfs/sub.db                                                          0 0
/mnt/disk         /mnt/fast      dcfs  nofail,cache_db=/var/lib/dcfs/fast.db                                                                 0 0
```

- **Each line needs a `cache_db` of its own.** dcfs creates the database's
  directory if it is missing, but only that one level, on whatever is mounted
  there at that moment. If the cache is on a filesystem of its own, mount that
  first.
- **Options**: `defaults`, `rw`, `noauto`, `nofail`, `_netdev` and `x-*` are
  accepted besides dcfs's own (see "Options"). Write absolute paths.
- **Put `nofail` on every dcfs line.** Otherwise a mount that fails, as for a
  cache database in use or a backing that is not there, sends the machine to
  emergency mode at boot. With `nofail` it boots without the mount, so alert on
  the failure: an `OnFailure=` drop-in on the mount unit
  (`systemctl edit data.mount`: `[Unit]` and `OnFailure=notify-me.service`, a
  unit of yours that mails or pages) fires when the start fails. A service with
  `RequiresMountsFor=` is then not started either.
- **The sixth field** (the fsck pass): use `0`. systemd runs no fsck for a dcfs
  line whatever the field says, since SOURCE is a directory, so run `fsck.dcfs`
  by hand. util-linux `fsck -A` does run it for a non-zero field. See [Checking
  a dcfs filesystem](#checking-a-dcfs-filesystem).

**Network backings are not supported yet.** dcfs refuses to start on an NFS (or
other network) backing. Support for NFS is planned;
[NFS as a source](nfs-source.md) says what it will need.

**Without systemd**, `mount -a` mounts the lines in file order, so put parents
before the children mounted inside them. Restart one instance with
`umount /data/sub && mount /data/sub`. `umount -c /data/sub` always returns only
when the daemon has let go of its cache database; plain `umount` needs the
`umount.fuse` link for that (see [Installing](#installing)). Unmount a tree with
`umount -R /data`.

**With systemd**, each line becomes a mount unit at boot and at
`systemctl daemon-reload`; `systemd-escape -p --suffix=mount /data/sub` prints
its name (`data-sub.mount`). Units that depend on the mount start once dcfs is
serving. systemd mounts parents first and stops children with their parent, but
does not see what else a line needs: name a SOURCE that is itself a mount, and a
cache database on another filesystem, with `x-systemd.requires-mounts-for=` (for
example `x-systemd.requires-mounts-for=/var/lib/dcfs`). Restart one instance
with `systemctl restart data-sub.mount`. After a daemon that systemd's stop
timeout killed, the start may find the cache database still locked for an
instant (see [Limitations](limitations.md)).

A mount that fails prints its message on the standard error of whatever ran
`mount` (the journal, under systemd), exits with a status from [Usage](#usage),
and leaves nothing mounted.

### Responsibilities of the administrator

dcfs trusts what it has cached, so the setup has to keep it true.

- **Give each instance exclusive access to what it serves.** Nothing else may
  write to the backing tree: no other program on the machine, nothing from
  another one, and no second dcfs over the same or an overlapping directory,
  which dcfs does not detect. Mounting dcfs over its source (above) keeps local
  writers out. The one exception is a directory named in `mountpoints` whose raw
  path is bound over its name: see "Binding a raw directory over its name" in
  [Instances, trees and boundaries](#instances-trees-and-boundaries).
- **Out-of-band changes are unsupported.** If one happens anyway, see
  [After an out-of-band change](#after-an-out-of-band-change).
- **Place and protect the cache database**: on a local SSD, not on the backing
  disks, in a directory only root can read. It belongs to one instance: dcfs
  refuses one made for a different filesystem or source directory.
- **Order the mounts**: parents before children, the cache's filesystem before
  the instance.

### Exporting over NFS

Export the dcfs mount point itself, and give each exported dcfs mount an `fsid=`
of its own (exports(5)), since a FUSE filesystem has no device:

```text
/mnt/media  192.168.1.0/24(rw,fsid=1,no_subtree_check)
```

**Binds over dcfs need `crossmnt`.** Without it a client does not see what you
bound over a name of the dcfs mount, but what dcfs has there: the covered
directory, or a btrfs subvolume's stub, whose reads fail with
`Unknown error 524`. `crossmnt` shows a bound filesystem to every client the
export names:

```text
/mnt/btrfs.cached  192.168.1.0/24(rw,fsid=1,no_subtree_check,crossmnt)
```

The alternative is one export of each bound path with an `fsid=` of its own.
NFSv3 clients also need `nohide` on each of these.

**After a restart of dcfs**, flush the export cache. Until then nfsd answers
`EIO`, as for any filesystem that is unmounted and mounted again. Clients keep
their handles:

```bash
sudo exportfs -f
```

If you export a bind mount of the dcfs mount point instead, it keeps the dead
mount alive and has to be made again too:

1. Unexport the bind directory (`sudo exportfs -u <client>:<bind-path>`).
2. Unmount the bind mount (`sudo umount -l <bind-path>`: nfsd holds what a
   client read of it for a while, and a plain `umount` says `target is busy`).
3. Stop dcfs (`sudo umount <dcfs-mount>`).
4. Start dcfs (`sudo mount <dcfs-mount>`).
5. Remount the bind mount (`sudo mount --bind <dcfs-mount> <bind-path>`).
6. Re-export the directory (`sudo exportfs -r` or `sudo exportfs -a`).
7. Flush the export cache (`sudo exportfs -f`).

**If the cache database is deleted**, the clients' handles stay valid over ext4,
xfs and btrfs: dcfs makes them from the inode number and the generation that the
file has there. Over any other filesystem (NFS, tmpfs) only the cache knows
whose a handle is, so they become stale. They fail with `ESTALE`, or `EBADF` for
a file that a client holds open and could not recover (it logs
`state recovery failed for open file ..., error = -116`). They never reach a
different file.

**A source inside its filesystem.** If the source is a directory of an ext4, xfs
or btrfs filesystem and not all of it, a client that makes up a handle can reach
a file outside the source, if it guesses the file's inode number and generation.
An export of a directory straight from the disk has the same gap (exports(5),
`no_subtree_check`). Make the source a filesystem of its own, or a btrfs
subvolume, where clients are not trusted. A directory outside the source is
never reached.

### Shutdown, crashes and restarts

**A clean shutdown** is an unmount of the mount point (`umount`, or
`systemctl stop` of its mount unit). dcfs records in its cache database that it
stopped cleanly, and exits 0. It makes no request to the backing disk, no sync
and no read, since a shutdown may be an emergency one, on battery. So it does
not make what was written durable (see "Making a dcfs mount durable").

dcfs remembers which entries may not yet be on the backing disk. The next start
on the same boot, over the same mount of the backing filesystem, keeps that
list, again without the disk, and dcfs empties it once the changes are old
enough ("Flags"): at the first request 35 seconds or more after the start, by
default. If dcfs is restarted more often than that, the list keeps growing.
After a reboot, or if the backing filesystem was unmounted meanwhile, the start
reads the entries of the list again, as after a crash.

**A cache made after a write had failed** cannot know of it, and the kernel goes
on showing until a reboot what the disk does not have. So the start that makes a
cache over ext4 asks it, and logs a WARNING if a write may have failed (see
"What the log messages mean"). That cache is read again after the next reboot,
each directory when it is next used. Later reboots keep it. Until the next
reboot, a start over another mount of the source reads it again too.

ext4 counts its errors until an `e2fsck`, so each cache made over one with an
old error is read again once; run `e2fsck` to end that. If ext4 gives no answer
(no free inode, an immutable root directory, no `/sys` for dcfs to read), a
WARNING says so and the cache is kept.

Any other filesystem is not asked, and its cache is kept. Nor does ext4 tell
everything. If the kernel's log names a failed write of before the cache was
made, delete the cache after the next reboot
([docs/limitations.md](limitations.md), "A new cache may trust a write that
failed before it").

**`SIGTERM`, `SIGINT` and `SIGHUP`** also stop dcfs, but it never unmounts
itself. The mount stays, dead (`Transport endpoint is not connected`), until you
unmount it (`umount -l MOUNTPOINT` if it is busy). Do that before you start dcfs
again. `SIGKILL` ends a shutdown that hangs.

**A program can go on using a file it has open through a dead mount**; that
needs no daemon. If the file was open for writing, the shutdown is not a clean
one, and the next start treats the file as after a crash. Until every such
program has closed its files, dcfs does not cache the files that were open when
the old mount's run ended: each `stat` of one reads the backing filesystem, and
may wake the disk.

**After a crash** (of dcfs or the kernel, `SIGKILL`, or a power loss) the next
start logs a warning with the number of entries that it recovers. It forgets
what was cached about the entries changed since the last sync point, which is
about the last half minute of use, and reads them from the backing filesystem
before it serves the mount. With many such entries, or large directories among
them, `mount` takes longer: a systemd mount unit may need a longer timeout
(`x-systemd.mount-timeout=` in fstab). If only dcfs died, and its mount is gone
with no program holding a file in it, only what that run changed or had itself
just recovered is read again.

After a shutdown that was not clean, the files written before it stay in the
list until the machine starts again, whatever is synced, and each start that
follows a crash looks at them again.

NFS handles keep working after a crash of dcfs, and over ext4, xfs and btrfs
after a power loss or kernel crash too. Over another filesystem, what the cache
recorded since it was last made durable is then lost, and the handles of those
objects fail with `ESTALE`. That is about one
`vm.dirty_writeback_centisecs` before the last request, and has no bound with
the kernel's periodic writeback off. An old handle can reach a different file
only with a probability of 2^-32.

**The dead mount of a crashed dcfs stays in place.** The kernel goes on
answering from it what it had cached, and reads and writes of files that were
open. Closing such a file succeeds too, except on NFS if it was open for
writing. All else fails with `ENOTCONN`. Unmount it (`umount -l MOUNTPOINT`)
and mount dcfs again; `mount.dcfs` does not do that for you. You must do so
where dcfs is mounted over its own source, since the dead mount hides the
source.

**Only one dcfs may use a cache database at a time.** dcfs refuses to start on
one that another process holds, and on one made for a different filesystem or
source directory. To start with a cold cache, delete it as
[Wiping the cache of one instance](#wiping-the-cache-of-one-instance) says.

### An in-memory cache

Put the cache database on a tmpfs, and dcfs writes nothing to a disk of its own.
There is no option for it: name a path there.

```text
tmpfs            /run/dcfs-cache  tmpfs  X-mount.mkdir=0700,size=256M,mode=0700  0 0
/srv/raw/media   /srv/media       dcfs   nofail,x-systemd.requires-mounts-for=/srv/raw/media,x-systemd.requires-mounts-for=/run/dcfs-cache,cache_db=/run/dcfs-cache/media.db  0 0
```

- **When dcfs is restarted, or crashes,** the cache is still there and the next
  start is warm, as with a cache on a disk.
- **After a reboot or a power loss** the cache is gone, and the next start is a
  first one: each directory's first listing reads the backing disk again, and
  what else a deleted cache loses is under
  [Wiping the cache of one instance](#wiping-the-cache-of-one-instance).
- **`size=`** bounds the memory. A tree of 16,000 names took 9.5 MB at its
  largest: 5.5 for the database and 4 for its log (`-wal`), which grows little
  with the tree. Long names, ACLs and other extended attributes take more, and
  the first start after an update of dcfs may convert the cache, which can need
  as much again as the database for a while. A tmpfs that is full is a cache
  disk that is full: some requests fail with `ENOSPC`. The kernel may move a
  tmpfs to swap.

`X-mount.mkdir` makes the directory, since `/run` is empty after a boot.

Do not use `/run/dcfs` itself: dcfs keeps its lock files there, and a tmpfs
mounted over them hides those of the instances that run.

## Operations

### Checking a dcfs filesystem

`fsck.dcfs` checks the cache database. It does not check the backing filesystem:
dcfs serves a directory, so there is no device. `fsck(8)` runs it for a `dcfs`
line of fstab. Unmount the filesystem first, since a running instance holds its
database (status 8):

```bash
sudo fsck /data                  # the line in /etc/fstab, interactively where the type asks
sudo fsck /data -- -n            # report only: nothing is changed
sudo fsck /data -- -y            # repair; a corrupt cache is deleted
sudo fsck.dcfs -n -o cache_db=/var/lib/dcfs/data.db /srv/raw/data
sudo fsck.dcfs -n --with-source \
    -o cache_db=/var/lib/dcfs/data.db /srv/raw/data   # -y repairs
```

`fsck.dcfs` finds the options in the fstab line of the source it is given; `-o`
gives them for a source with no line. If `cache_db` is a symlink, `fsck.dcfs`
follows it, deletes only the real files on repair (leaving the link), and
reports an operational error (status 8) if a dangling link's target directory
is missing.

- **A corrupt cache is deleted, not repaired**, with `-a`, `-p` or `-y`, and the
  next mount starts cold. With `-n`, or with none of these, it is only reported.
  Before a repair, unmount every dcfs mount of the source, or reboot. While an
  earlier mount of it still lives, which a program's open file keeps, a repair
  deletes nothing and says so (status 4).
- **A missing or damaged root row** can be rebuilt from the source. If the
  cache also holds records of earlier mounts or hidden names, the check
  reports the root fault and keeps the database (status 8). It also keeps
  a cache whose only fault is an invalid mount connection number. A program
  may still be writing through that mount.
  With `--with-source` such a cache is never deleted (status 8).
- **A cache that could not be checked is never deleted** (status 8): its disk
  did not read, memory was short, or somebody else has
  it open (an idle `sqlite3` shell too). Mend that and
  check again. If the disk has a bad sector there, delete the cache by hand
  ([Wiping the cache of one instance](#wiping-the-cache-of-one-instance)); that
  loses no file of the source.
- **A cache whose disk failed a write since the last boot is not touched**
  (status 4): see [When the cache's disk fails](#when-the-caches-disk-fails).
- **No error** is what an unclean stop left (the next mount recovers it), a
  cache of an older version (the next mount brings it up to date or, if it is
  from before 0.3.0, starts cold), and no cache at all. One of a newer version
  is reported (status 4) and never deleted.

With `--with-source` the check also compares the cache with the source. It never
changes the source. It reads every directory, and the attributes and extended
attributes of every object, but no file's contents: about what `find -ls` reads.
Give it the `mountpoints` of the next mount: what that mount reads again by
itself is not compared, only counted. Access times and allocated blocks are no
difference. Each difference is a line on the standard error. It means that
something changed the source while no dcfs was mounted over it, or that dcfs has
a bug, and dcfs goes on serving what its cache has. `-a` and `-p`, which a boot
gives, are refused with it.

- **`-y` has the cache forget what is wrong**, and the next mount reads it from
  the source. The file handles that NFS clients hold stay valid. So do those of
  a cache row with a bad value. Only a row that has lost what identifies the
  file in such a handle is deleted, and the handle is stale. A symlink's wrong
  target cannot be repaired (status 4). Where more than a tenth of the cache,
  and more than 1000 things, are wrong, nothing is repaired: wipe the cache
  ([Wiping the cache of one instance](#wiping-the-cache-of-one-instance)).
- **`-y` deletes the cache's rows of files that are gone**, which a crash in the
  middle of a removal can leave. It keeps them all, and says why, if a part of
  the source could not be read, if the source is read-only or could not be
  synced, if it is a directory and not a whole filesystem or btrfs subvolume (a
  file may have a link outside), or if the cache is too wrong to be repaired. A
  row whose file a program still holds open stays too.
- **Nothing else may write to the source** while `-y` runs. A file that is moved
  meanwhile, and that the disk cannot read, could be taken for gone, and an NFS
  client's handle of it would then be stale.
- **If the cache's own disk fails** while it takes the repair, the cache is
  deleted, as a power loss might leave it damaged (status 1 and 8).

The exit status is `fsck(8)`'s: 0 no errors (rows of files that are gone are
none, kept or deleted), 1 errors corrected (the cache was deleted, or has
forgotten what was wrong), 4 errors left uncorrected (a difference from the
source too), 8 operational error (the database is in use or could not be
checked, a part of the source could not be read, no fstab line, no `cache_db`),
16 usage, 32 cancelled; several are added together.

### Statistics

`dcfs stats` says how much of the work the cache did since dcfs started, and how
many spin-ups of the source's disks that avoided. Any user may run it, and it
never wakes a disk:

```console
$ dcfs stats /data
/data, since 2026-12-20 08:00:00 PST (149 h 00 min)

Metadata requests answered from the cache: 90210 of 91034

Estimated spin-ups of the source's disks:

If they spin     Without       With    Avoided  Extra sleep       Times
down after          dcfs       dcfs                          left out
     5 min           131         22        109  61 h 12 min           2
    10 min           102         19         83  58 h 40 min           2
    20 min            48         14         34  44 h 05 min           1
    30 min            37         12         25  39 h 51 min           1
    60 min            20          9         11  30 h 02 min           0

Left out: quiet times in which the disks were used, dcfs does not know when.
```

- **Read the line of your disks' own spin-down time** (`hdparm -S`, or what the
  enclosure does). dcfs does not ask the disks for it. If they never spin down,
  no line applies.
- **The spin-ups are an estimate.** dcfs knows when the disks did I/O, from the
  kernel's counters, and which of its answers would have needed them. It takes
  them to sleep after the time of the line. See "Limitations", "Access times and
  spin-ups", for what it cannot see.
- **"Avoided" can be negative**, with extra sleep beside it: the disks slept
  between two requests that would have kept them awake.
- **The disks are those under the source's filesystem**, all of them as one. If
  dcfs cannot find them, the report has the requests alone.
- **The numbers start again** when dcfs does.
- **Asking counts**: `dcfs stats` opens the mount's root, which is a request or
  two that the cache answers. It adds no spin-up to either column.

`--format=prometheus` prints the same for Prometheus, for example into the
directory of the node exporter's textfile collector:

```bash
dcfs stats /data --format=prometheus > /var/lib/node_exporter/dcfs.prom.new &&
  mv /var/lib/node_exporter/dcfs.prom.new /var/lib/node_exporter/dcfs.prom
```

Spin-ups avoided are `dcfs_estimated_disk_spinups_total` with
`history="without_dcfs"` less the one with `history="with_dcfs"`, for one
`spindown_minutes`.

The command exits with 0, or with 1 and the reason on standard error. It asks
through an ioctl on the root of the mount (`dcfs::kDcfsIocStats` in
`dcfs/dcfs_ioctl.h`), which a program can make itself. A dcfs of another version
may refuse it.

### Wiping the cache of one instance

Unmount every dcfs mount of the source, without `-l`, and what is mounted inside
it. Delete the database with its `-wal`, `-shm` and `-recorded` files, and mount
again:

```bash
sudo umount -R /data/sub
sudo rm -f /var/lib/dcfs/sub.db{,-wal,-shm,-recorded}
sudo mount /data/sub
```

Nothing is lost on the backing filesystem, and no other instance is touched. The
first listing of each directory reads the backing disk again. NFS clients keep
their handles where the source is on ext4, xfs or btrfs, and get `ESTALE`
elsewhere (see "Exporting over NFS"); run `sudo exportfs -f` after the mount if
the instance is exported.

The access times that dcfs stamped for directories and symlinks go with the
cache: `stat` then shows the backing filesystem's own, which may be older. dcfs
keeps them only in its cache because writing them to the backing filesystem
would wake its disk in daily use.

**If a daemon has died or a mount was detached with `umount -l`**, reboot, or
end the programs that still use the old mount, before you delete the database.
Such a program can go on writing a file through the old mount. The database
knows of that mount; a new one does not, and dcfs could serve the size and times
from before such a write.

For the same reason dcfs refuses to replace a cache from before 0.3.0 while such
a mount lives. `lsof` and `fuser` may find nobody, so the refusal names the
programs (ten at most, and how many more there are) and what each one holds:

```text
PID 123 (name): an open file, its working directory
```

Stop them and start again. A program in another PID namespace is not found, nor
a mount namespace that only a bind mount or an open file keeps, a descriptor in
flight on a socket, or the working directory of a single thread. `fsck.dcfs`
refuses a repair in this case too, but names no programs.

### When the cache's disk fails

If the disk of the cache database fails a write or an fsync, what the kernel
shows of the cache may not be on the disk. dcfs then stops at once: the request
gets an I/O error, dcfs exits with status 32, and its mount stays, dead, so that
no program writes to the directory below it by mistake. dcfs leaves the cache
database as it is.

Until the next boot dcfs and `fsck.dcfs` refuse that database, also when systemd
starts dcfs again. The record of it is a file `cache-*.failed` in `/run/dcfs`,
which names the database. Mend or replace the disk first. Then do one of these:

- **Reboot**, which keeps the cache. What the disk did not get is lost, as after
  a power failure, and the next mount recovers the rest.
- **Wipe the cache**, as above. The next mount starts cold. dcfs refuses it
  while a program still uses an earlier mount, since it could write through that
  mount what the new cache does not know: end that program, or reboot.

A full disk is no failure of this kind: the request that needed the space fails,
and dcfs goes on.

### After an out-of-band change

dcfs assumes nothing else changes the backing tree. If something did (a restore,
an administrator working on the raw filesystem), dcfs notices only what a
request it makes anyway reveals. It then logs a WARNING saying
`out-of-band change on the backing filesystem (unsupported)` and adopts what it
sees. Everything else stays stale, in dcfs's cache and in the kernel's, and a
restart does not help: a cleanly stopped instance trusts its database.

So stop the change from recurring, and then wipe that instance's cache as above.
The warnings list the inodes that dcfs adopted, but only a wipe makes sure of
everything.

### Upgrading dcfs

A new version takes effect for an instance when it is unmounted and mounted
again; `mount -o remount` leaves the running daemon in place. The links in
`/sbin` need no change.

```bash
sudo install -m 0755 bazel-bin/dcfs/dcfs /usr/local/bin/dcfs.new
sudo mv /usr/local/bin/dcfs.new /usr/local/bin/dcfs
sudo umount -R /data
sudo mount -a      # or per instance, parents first
```

Programs that use the mount have to be stopped, or the unmount fails with
`EBUSY`. Exported instances need `sudo exportfs -f` afterwards (see "Exporting
over NFS").

The cache is kept: a newer version brings the database up to date at its first
start. From 0.4.0 or older, over ext4, xfs and btrfs, that happens once and

- takes a minute or two for some millions of files, with a line in the log
  before it. A systemd mount unit may need a longer timeout
  (`x-systemd.mount-timeout=` in fstab);
- needs free space of twice the size of the database, where the database is.
  With less the mount fails, says how much it needs, and leaves the cache as it
  was;
- ends the handles that NFS clients hold: they get `ESTALE`, so mount the export
  again on the clients. Later updates and a deleted cache keep them.

There are three exceptions:

- **From before 0.3.0** the newer version starts with a cold cache, and a
  WARNING says so. It refuses to start while an earlier dcfs mount of the source
  still lives (see "Wiping the cache of one instance").
- **From 0.3.0** it keeps every name and listing, but reads the owner, mode,
  size and xattrs of each file again when they are next used.
- **Going back to an older version**, delete the database first: a version
  refuses a database that is newer than it knows.

### What the log messages mean

These are the messages of the default level (`stderrthreshold=WARNING`), by
their opening words. An error is what dcfs itself failed at; a warning is what
it noticed or survived. "The kernel log" is `dmesg`.

| Message | What it means and what to do |
|---|---|
| WARNING `inode N: out-of-band change on the backing filesystem (unsupported): ...; adopting the new attributes` | Something changed the backing tree behind dcfs. Find the writer and stop it; then see "After an out-of-band change". |
| WARNING `... its handle now reaches a different object ...; forgetting it (ESTALE)` | An object was replaced behind dcfs, and its inode number reused. Clients that hold it get `ESTALE`. Same remedy. |
| ERROR `refusing OP on or inside the boundary stub ...` | A program listed or changed something inside a btrfs subvolume, or a case-insensitive or encrypted directory, which dcfs does not serve. Bind the subvolume or the directory over that name (see "Instances, trees and boundaries"). |
| ERROR `directory NAME under inode N is case-insensitive: ...`, or `is encrypted: ...` | dcfs met a directory whose names it cannot cache, and serves an empty stub for it. Bind the directory over that name (see "Instances, trees and boundaries"). |
| WARNING `FS_IOC_SHUTDOWN answered ENOTTY: this kernel has no process_vm_readv(2) (CONFIG_CROSS_MEMORY_ATTACH) ...` | This ioctl is not forwarded on such a kernel. Nothing else needs the option. |
| WARNING `the cache database X is on an ext4 mounted data=writeback, outside the cache's crash contract ...` | After a power loss the cache may be stale or torn. Mount that ext4 `data=ordered`, or move `cache_db`. |
| WARNING `the cache database X is on an ext4 with no journal, outside the cache's crash contract ...` | The same. Run `tune2fs -O has_journal` on the unmounted filesystem, or move `cache_db`. |
| WARNING `the cache database X is on a filesystem of type T, which the cache's crash contract does not cover ...` | The same may be so: nobody has examined this filesystem. Move `cache_db` to xfs, btrfs or an ext4 with a journal. |
| WARNING `could not tell whether the filesystem of the cache database X keeps the cache's crash contract: ...` | dcfs started unchecked, as a call failed or procfs or sysfs is missing. See "Requirements" in the manual for what the filesystem must be. |
| WARNING `the kernel has a time limit on FUSE requests (fs.fuse.default_request_timeout=N, ...` | The kernel aborts the mount when a request takes longer than N seconds, as one that waits for a disk to spin up can. Set `fs.fuse.default_request_timeout` and `fs.fuse.max_request_timeout` to 0, then unmount and mount again. |
| WARNING `could not read fs.fuse.default_request_timeout: ...` (or `max_request_timeout`) | dcfs started without knowing whether the kernel has such a limit. See "Requirements" in the manual. |
| WARNING `the source is on a filesystem of type T, which dcfs has no choices of its own for and no tests on: it is served the generic way, ...` | SOURCE is not on ext4, xfs, btrfs or tmpfs. dcfs has not been tested there, and cannot see a failed write that `fsync` does not report: after a power loss the cache may name what the disk lost. Test the filesystem yourself before you rely on it. |
| WARNING `no periodic sync point, and no access time of a listing, while the time cannot be read: ...` | Something that supervises dcfs (seccomp, a tracer) refused it `clock_gettime(2)`. Requests are served. Remove what refuses the call. |
| WARNING `the stop will not tell whether this mount is gone, ...` | A call failed at the start, or a security policy refuses `quotactl(2)`. dcfs serves as ever, but a file closed right before an unmount may make the next start read the disk. |
| WARNING `a write to SOURCE's filesystem may have failed before this cache was made, so it is read again after the next reboot: ...` | The cache is new. The end of the line says what the filesystem told. If ext4 has counted errors, run `e2fsck` on it. |
| WARNING `SOURCE's filesystem did not say whether a write failed before this cache was made: ...` | The cache is new, and is kept. Nothing to do, unless the kernel log names a failed write since the filesystem was mounted: then delete the cache after the next reboot. |
| WARNING `the last run did not shut down cleanly (... a crash or power loss / the daemon died; same boot); recovered N dirty cache entries` | dcfs read again the N entries that may not have been on the disk. Nothing to do, unless it recurs: then find out why the daemon dies (the kernel log, and the syslog before the line). |
| WARNING `the last run stopped cleanly, but (the machine rebooted meanwhile / the backing filesystem was mounted again meanwhile / a FUSE connection of an earlier run lives); recovered N dirty cache entries` | The same after a clean shutdown, which syncs nothing. Nothing to do. |
| ERROR `could not probe recovered inode N ...` | The backing filesystem could not be read for an entry during a recovery (printed for the first ten). It is checked again when it is used. Check the backing filesystem. |
| WARNING `forgot N rows of objects removed by mutations the last run's end cut short` | Part of a recovery. Nothing to do. |
| WARNING `recovery: kept N rows whose handles answer ESTALE: their objects are gone, or cannot be read` | dcfs cannot tell which, so it keeps them. Removals that the crash cut short leave such entries, and are no fault; otherwise check the backing filesystem. |
| WARNING `periodic sync of the backing filesystems failed, keeping N dirty rows; the last sync point that succeeded was D ago (while it fails the same way, at most one such line a minute): ...` (or `no sync point has succeeded since the start D ago`) | The backing filesystem has errors, went read-only or is gone. Nothing written through dcfs since D ago is known to be durable. Look at the kernel log. dcfs loses nothing and tries again after the next change; meanwhile its cache grows by a few bytes for each file changed. |
| WARNING `sync point: passed over N changed objects whose handles answer ESTALE, not known to be gone (...); their rows stay (said once of each)` | dcfs cannot tell whether these files are gone; everything else was synced. A file that was changed through dcfs and deleted in the raw directory after its name was put in `mountpoints` is no fault. If the files are there, check the backing filesystem. |
| WARNING `sync point: the data of inode N could not be written; its row stays dirty until the machine starts again: ...`, or `data of inode N was not written: ...; its row: ...` | A file's data did not reach the disk, and its size there may be the old one. In the first case each program that has or opens the file hears of it at its next `fsync`; in the second a program was told already. Look at the kernel log. |
| WARNING `the source's mount has lazytime, or its flags cannot be read: each file that changes gets an fsync of its own at a sync point` | At the start, on ext4. The disk gets more flushes. |
| WARNING `no sync timer: ...` | The kernel gave dcfs no timer. Sync points then come only with requests, and one may wake a sleeping disk. |
| ERROR `the storage of the cache database X failed (...): dcfs stops, and leaves the cache as it is and its mount dead. ...` | The cache's disk failed a write or an fsync, so what the kernel shows of the cache may not be on the disk. dcfs exits with status 32. Until the next boot no mount takes that cache: see "When the cache's disk fails". |
| ERROR `the failure could not be recorded, so the next start may not refuse the cache database X: ...` | The same, and `/run` could not be written. Do what "When the cache's disk fails" says before you mount again: dcfs may not stop you. |
| ERROR `...: database disk image is malformed [...] [rus.har.mn/bedrock/status/errno='EIO'] ...` | The cache database cannot be read: its disk or filesystem refused a read, or the file is damaged. Every request that needs the cache gets `EIO`. Mend the disk and restart dcfs; if the database itself is damaged, wipe the cache. |
| INFO `The daemon of an earlier mount (device M:N) is still shutting down (/run/dcfs/M_N.lock is locked); waiting for it to exit` | The new daemon waits, with no timeout, and nothing is mounted until then. Ctrl-C ends `mount`, not the daemon: `kill` it to cancel. See [Limitations](limitations.md). |
| WARNING `clean shutdown incomplete, the next start will recover the dirty set: ...` | A file was still open for writing through the mount, or the cache database could not be written. The next start recovers by itself. |
| ERROR `inode N: answered with the ... the backing gave, but recording it in the cache failed; leaving it unknown: ...` | The answer was right, but the cache's disk is full or failing. Free space or mend it. At most once a minute. |
| ERROR `OP: the backing change happened, but recording it in the cache failed; leaving it unknown: ...` | The same for a change, which is on the backing filesystem. |
| WARNING `inode N: its attributes could not be read again; answered with what dcfs had: ...` | The backing filesystem failed a read that a lookup or a listing needed. A program that uses the object itself gets the error. Check the backing filesystem. At most once a minute. |
| ERROR lines that are a bare status (`INTERNAL: ...`, `RESOURCE_EXHAUSTED: ...`) | A request failed inside dcfs, and its caller got an error. The message has the cause, such as the cache database, or too few descriptors. |
| WARNING `could not raise RLIMIT_NOFILE ...` or `holding no descriptors on written files ...` | The limit of open files is 16,384 or less, or could not be raised. dcfs works, but a `stat` of a file just written may read the disk. Raise the hard limit of the environment that runs `mount`. |
| WARNING `a remount of dcfs changes only the dcfs mount (ro or rw); ignoring the options ...` | See [Remounting](#remounting). |
| WARNING `pid N: supplementary groups unreadable ...; using none` | dcfs could not read the groups of the process that made a request, and checked it without them, so it may have got `EACCES`. At most once a minute. |
| WARNING `pid N: capabilities unverifiable ...; using none` | The same for the capabilities of a process that is not root (such as `CAP_CHOWN`): it had exited already, or a security module refused dcfs the look. It may have got `EPERM` or `EACCES`. At most once a minute. |
| ERROR `cannot restore root's filesystem credentials after a request, exiting at once: ...` | Memory was short, and dcfs must not go on as the wrong user. It exits with status 32 and leaves its mount dead. Look at the kernel log, unmount the dead mount (`umount -l MOUNTPOINT` if it is busy) and mount again. |

A start that fails prints its reason on the standard error of `mount`, with
exit status 32 (or 1 for a usage mistake). The common reasons:

- `Cache database X is in use by another dcfs process`: another instance has it,
  or the old daemon is still finishing after an unmount that did not wait for it
  (see [Limitations](limitations.md)).
- `Cache database X was created for filesystem A, but SOURCE is on B; ...`, and
  `... for a different source directory ...`: `cache_db` is wrong, or the source
  was replaced. Delete the database only if the new source is the intended one.
- `Cache database X was created for another NFS server or export ...`,
  `SOURCE's NFS server says nothing of the N objects ...` and
  `SOURCE is on NFS, and ... directory_delegations says "Y", not N ...`: dcfs
  does not serve NFS yet ([NFS as a source](nfs-source.md)).
- `Cache database X is not used: the disk of the cache failed a write ...`, and
  `Cache database X is new, but ...` or `... is new, and ...`: see
  [When the cache's disk fails](#when-the-caches-disk-fails).
- `Cache database X is damaged, or not dcfs's: ...`: do as the message says
  ([Wiping the cache of one instance](#wiping-the-cache-of-one-instance) has the
  commands). Nothing in the database was changed.
- `... is not the directory dcfs opened as SOURCE`, and
  `... is another mount of SOURCE ...`: SOURCE's path was replaced or mounted
  over while dcfs started. Start dcfs again once SOURCE is as you want it.
- `... is on a filesystem whose superblock is read-only`
  `under a read-write mount`: the filesystem went read-only after an error;
  unmount, check and mount it again.
- `cache_db is required`.
