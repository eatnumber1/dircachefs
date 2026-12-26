# Runbook: dcfs on russ's file server

For: Ubuntu 24.04 with the HWE kernel 7.0, a btrfs media pool at
`/mnt/btrfs`, dcfs over the whole pool at `/mnt/btrfs.cached`, the cache in
`/var/lib/dcfs` on the OS disk, subvolumes and submounts bound natively
over dcfs's view of them, snapshots left unbound, the export over NFS
(Samba later), local services reading `/mnt/btrfs.cached`.

Commands first, the reason in one line. Each step cites its source:
"manual" is `docs/manual.md` and "limitations" is `docs/limitations.md`.
"Not tested" means no test runs the step; it rests on those pages and the
README alone.
`TEST` is `test/qemu/guest/deployment_systemd.cc`, which runs this layout
from `/etc/fstab` under systemd (boot, clean reboot, power cut), with the
loopback NFS client standing in for the network.

All commands run as root (`sudo -i`).

## 1. Prerequisites

1. The kernel has FUSE passthrough:

   ```bash
   grep FUSE_PASSTHROUGH /boot/config-$(uname -r)
   ```

   Expect `CONFIG_FUSE_PASSTHROUGH=y`. Manual "Requirements" says dcfs
   needs Linux 6.12 or later (passthrough and `FS_IOC_GETFSUUID` came in
   6.9). Not tested
   on Ubuntu's 7.0 kernel; the QEMU tests run dcfs's own guest kernels.
2. The pool is mounted `relatime` (step 3 has the fstab line): russ
   uses access times to decide what moves to colder storage (2026-12-18).

   ```bash
   findmnt -no OPTIONS /mnt/btrfs
   ```

   `TEST` mounts the pool with `defaults`, which is `relatime`. The
   cost: a reread served from the page cache still stamps the file's
   access time, and btrfs's next commit writes it and wakes a sleeping
   disk, at most once per file per day (limitations, "Under atime
   or relatime, a read can spin the backing disk up later"). A file's
   access time is btrfs's own; a directory's is kept in dcfs's database
   (limitations, "Access times of directories and symlinks are
   dcfs's own"), so read directories' times through `/mnt/btrfs.cached`,
   and expect them to fall back to btrfs's older ones if the cache is
   wiped or poisoned.
3. You are root. dcfs refuses to run as anyone else (manual "Usage").
4. The pool and every submount are mounted before dcfs starts: the fstab
   lines in step 3 order that.
5. The filesystem under `/var/lib/dcfs` (russ's OS disk) keeps the cache
   database's crash contract: xfs, btrfs (NOCOW is fine) or ext4 with a
   journal mounted `data=ordered` (manual "Requirements"). dcfs checks at
   each start and logs a WARNING naming the violation, then starts; the
   line is in the journal (manual "What the log messages mean"):

   ```bash
   findmnt -no FSTYPE,OPTIONS -T /var/lib/dcfs
   ```

   Expect no `data=writeback` on ext4 (`dumpe2fs -h` shows `has_journal`).
   A power loss on a cache outside the contract can leave a torn or stale
   cache database that dcfs serves wrongly; wipe it then.

## 2. Install dcfs

There is no package. dcfs is built from source with Bazel and copied into
place by hand (manual "Installing"). On a build machine with the repository:

```bash
bazel build //dcfs:main //man:dcfs.8
sudo install -m 0755 bazel-bin/dcfs/main /usr/local/bin/dcfs
sudo ln -s /usr/local/bin/dcfs /sbin/mount.dcfs
sudo ln -s /usr/local/bin/dcfs /sbin/mount.fuse.dcfs
sudo ln -s /usr/local/bin/dcfs /sbin/umount.fuse.dcfs
sudo ln -s /usr/local/bin/dcfs /sbin/fsck.dcfs
sudo install -m 0644 bazel-bin/man/dcfs.8 /usr/local/share/man/man8/
```

`main` is the one to carry to another machine: it links glibc dynamically,
so the target needs glibc 2.38 or later and Linux 6.12 or later (manual
"Installing"). The links are the
names `mount`, systemd and `fsck` look for; `umount.fuse.dcfs` makes
"unmounted" mean "the daemon has stopped". The manual also lists an
optional `/sbin/umount.fuse` link: skip it if the machine has its own.
The Bazel build needs the host packages of `docs/contributing.md`, "Host
requirements".
Not tested as a sequence on Ubuntu 24.04. `TEST` runs the test-only static build
with these links in the guest image.

Then make the cache directory on the OS disk:

```bash
install -d -m 0700 /var/lib/dcfs
```

dcfs creates that directory mode 0700 if it is missing, one level only
(manual "Running under systemd").

## 3. The fstab lines

Source: `WriteFstab` in `TEST`, with the manual "Running under systemd"
text on `nofail`. Replace the two UUIDs with `blkid` output; the media
line is the submount (here an ext4 filesystem at `/mnt/btrfs/media`).

```text
UUID=<pool>   /mnt/btrfs        btrfs  relatime 0 0
UUID=<media> /mnt/btrfs/media  ext4   defaults 0 0
/mnt/btrfs    /mnt/btrfs.cached dcfs   x-systemd.requires-mounts-for=/mnt/btrfs,x-systemd.requires-mounts-for=/var/lib/dcfs,dcfs.cache_db=/var/lib/dcfs/btrfs.db,dcfs.stderrthreshold=0,dcfs.mountpoints=.snapraid,dcfs.mountpoints=snapraid-ignore,nofail 0 0
/mnt/btrfs/subvol  /mnt/btrfs.cached/subvol  none  bind,x-systemd.requires-mounts-for=/mnt/btrfs,nofail 0 0
/mnt/btrfs/media   /mnt/btrfs.cached/media   none  bind,x-systemd.requires-mounts-for=/mnt/btrfs,nofail 0 0
/mnt/btrfs/.snapraid        /mnt/btrfs.cached/.snapraid        none  bind,x-systemd.requires-mounts-for=/mnt/btrfs,nofail 0 0
/mnt/btrfs/snapraid-ignore  /mnt/btrfs.cached/snapraid-ignore  none  bind,x-systemd.requires-mounts-for=/mnt/btrfs,nofail 0 0
```

(Write the dcfs line and each bind line as one line each; they are long.
The pool line's `relatime` is what `TEST`'s `defaults` gives.)

- One `bind` line per subvolume or submount you want uncached, bound over
  its name inside dcfs's view. Snapshots (snapper, btrbk) get no line:
  dcfs shows them as stubs (manual "What a btrfs subvolume below SOURCE
  does").
- `nofail` on every dcfs and bind line, so a failed start does not send
  the machine to emergency mode (manual "Running under systemd").
- `dcfs.cache_db` is required and is one database per mount.
- `dcfs.stderrthreshold=0` adds the INFO lifecycle lines to the journal;
  `TEST` reads them (`journalctl -t dcfs`) to see how the last run ended.
- Create the mount points once: `mkdir -p /mnt/btrfs /mnt/btrfs.cached`.
  The covered directory of a bind must exist inside the pool
  (`/mnt/btrfs/media`); the bind target names exist in dcfs's view because
  dcfs lists them from the pool.
- SnapRAID 15.3's `.snapraid` (an ordinary directory, where it makes and
  deletes snapshots of the pool) and `snapraid-ignore` (a subvolume it
  leaves out) are bound like the others, and the dcfs line names them in
  `dcfs.mountpoints`, once per name (mount options are split at commas),
  so that they are outside dcfs's cache (manual "Binding a raw directory
  over its name").
- Make `.snapraid` once before the option is first used, through dcfs
  (`mkdir /mnt/btrfs.cached/.snapraid`) or on `/mnt/btrfs`. Made on
  `/mnt/btrfs` while dcfs runs without the option, dcfs does not see it
  until dcfs is started with the option, which finds it again.
- systemd orders each bind after `/mnt/btrfs.cached`, its parent path's
  mount, and `x-systemd.requires-mounts-for=/mnt/btrfs` after the pool.
  Before mounting a bind, systemd checks that its mount point is empty,
  through dcfs: it is, as dcfs serves a `dcfs.mountpoints` name, and dcfs
  logs one INFO line per name per run that a request
  `reached mountpoint .snapraid before anything was mounted over it`. That
  line comes at every boot: it does not mean a bind is missing.
- A missing bind is shown by its own unit, not by dcfs: check
  `systemctl --failed`, `systemctl status` of the bind's unit
  (`systemd-escape -p --suffix=mount /mnt/btrfs.cached/.snapraid` names
  it), or
  `findmnt /mnt/btrfs.cached/.snapraid`, or add the `OnFailure=` drop-in
  below to each bind unit. Without it, dcfs serves the name as an empty
  directory (not what the raw directory holds) and refuses writes there
  with "Read-only file system". `systemctl start` of the bind's unit (or
  `mount /mnt/btrfs.cached/.snapraid`) puts it back, with no restart and no
  wipe. A snapshot deleted on `/mnt/btrfs/.snapraid` is freed at once
  either way: dcfs never holds one there.

Order the work that needs the mount after it. A `nofail` mount is not
ordered before `local-fs.target`, so a unit that needs the cache must name
it (`TEST` does this with `After=` in a drop-in, `WriteAfterDropIn`):

```bash
systemctl edit mnt-btrfs.cached.mount
```

```ini
[Unit]
OnFailure=notify-me.service
```

`notify-me.service` is a unit of yours that mails or pages; the drop-in
fires when the mount's start fails (manual "Running under systemd", "Put
`nofail` on every dcfs line"). Add the same drop-in to each bind unit
(`systemd-escape -p --suffix=mount /mnt/btrfs.cached/subvol`). Whatever
has `RequiresMountsFor=/mnt/btrfs.cached` then does not start either. The
`OnFailure=` drop-in itself is not tested.

```bash
systemctl daemon-reload
systemctl start mnt-btrfs.cached.mount mnt-btrfs.cached-subvol.mount \
    mnt-btrfs.cached-media.mount
```

`TEST` starts the mounts in this order and checks each is active:
`/mnt/btrfs`, `/mnt/btrfs/media`, `/mnt/btrfs.cached`, then the two binds.
Check the binds show the real contents, not stubs:
`ls /mnt/btrfs.cached/subvol` must list what `ls /mnt/btrfs/subvol` does.

## 4. The NFS export

Source: manual "Exporting over NFS" and `kExportOptions` in `TEST`.
`/etc/exports`, with your network in place of the loopback address:

```text
/mnt/btrfs.cached  192.168.1.0/24(rw,fsid=1,no_subtree_check,crossmnt)
```

```bash
exportfs -ra
```

- `fsid=` because a FUSE filesystem has no device to name an export by.
- `crossmnt` because without it knfsd shows the stub of the subvolume
  (clients print `Unknown error 524`) or the covered directory, not what is
  bound. `TEST` has a red-then-green case for this.
- `TEST` also uses `no_root_squash`; add it only if your clients need it.

Order the NFS server after the dcfs mount, so that knfsd never exports the
bare directory:

```bash
systemctl edit nfs-server.service
```

```ini
[Unit]
RequiresMountsFor=/mnt/btrfs.cached /mnt/btrfs.cached/subvol
RequiresMountsFor=/mnt/btrfs.cached/media
```

Not tested: `TEST` starts nfsd by hand after the mounts. The drop-in is
the manual's own rule for a service that depends on a mount
("Running under systemd"). Name every bind in it.

## 5. The first mount: a cold cache

The first mount starts with an empty database. Each directory is read from
the pool the first time it is listed. Warm it once, in a maintenance
window (manual "Usage"):

```bash
find /mnt/btrfs.cached -xdev > /dev/null
```

Cost: it reads every directory of the pool, so every disk spins up and
stays busy until the walk ends, and the walk is slow on a large tree. It
also warms the kernel's caches. After it, listings and lookups (also of
missing names) are answered without touching the pool. `-xdev` keeps the
walk out of the bound filesystems: those are native, and not dcfs's to
warm. `TEST` checks the warm case after a reboot: a listing of 600 files
reads zero sectors from the pool's disk, while the same listing of the
pool itself reads some. The `find` command itself is not tested.

## 6. Running it

- **While dcfs is stopped, nothing may change the pool outside the
  subvolumes** (russ's assumption). dcfs trusts its cache and does not
  re-read after a clean stop (manual "After an out-of-band change"). A
  change anyway: wipe the cache (step 8). Not tested.
- **Write to the pool through `/mnt/btrfs.cached`, never through
  `/mnt/btrfs`.** A write to `/mnt/btrfs` is an out-of-band change: dcfs
  logs `out-of-band change on the backing filesystem (unsupported)` and
  what it answers from the cache stays stale (manual "Responsibilities of
  the administrator"). Writes through the bound subvolumes at
  `/mnt/btrfs.cached/subvol` go to the native filesystem and are fine.
  `TEST` checks an NFS write shows in both views.
- **Keep `/var/lib/dcfs` out of backups and restores.** A restored database
  describes a pool that has moved on. Back up the pool, never the cache.
  Losing the cache costs a cold cache and stale NFS handles, never data
  (README, introduction).
- **Subvolume create and delete through dcfs fail with `ENOTTY`** (F1545).
  Make and delete them on `/mnt/btrfs`. A subvolume made in a directory
  dcfs has already listed is unseen until a cache wipe; one made in a
  directory it has not listed is seen at once. A deleted one is gone at the
  next `stat` (limitations; `subvolume_test`:
  `ASubvolumeMadeWhileRunningIsSeen`).
- **Do not unmount or rename the bound names**: `rmdir` and `rename` of
  them fail with `EBUSY`, as on the native filesystem (`TEST`: `CheckBusy`).
- **Do not remount the pool read-only** while dcfs runs: every change goes
  dirty and sync points fail (limitations, "A backing filesystem
  that went read-only by itself is refused"). Not tested on this layout.

## 7. Seeing what woke a disk

Add `dcfs.v=1` to the dcfs line's options (with `dcfs.stderrthreshold=0`,
which `VLOG` lines need to be seen; manual "Logging"), then:

```bash
umount /mnt/btrfs.cached/subvol /mnt/btrfs.cached/media   # the binds first
umount /mnt/btrfs.cached
systemctl daemon-reload && systemctl start mnt-btrfs.cached.mount \
    mnt-btrfs.cached-subvol.mount mnt-btrfs.cached-media.mount
journalctl -t dcfs -f
```

An option change needs an unmount and a mount (manual "Remounting"); an
NFS export needs `exportfs -f` after. Lines to look for (`dcfs/fuse_dispatch.cc`
`LogRequest`, `dcfs/backing.cc`):

- `<request> reached the backing: N calls, the first ...`: a request that
  went to the pool. Every one is a possible spin-up; the request names the
  operation and inode.
- `populating directory D: N entries ...`: a first listing read from the
  pool (expected after a cold start).
- `resolving "name" in directory D`: a lookup the cache could not answer.

Then ask the disk, from another terminal:

```bash
hdparm -C /dev/sdX      # "drive state is: standby" or "active/idle"
```

Match the time of a spin-up with the journal. A spin-up during
metadata-only activity is a bug (21.1 in
`docs/plan/phases/21-real-hardware-checks.md`).
Set `dcfs.v` back to 0 afterwards; at `dcfs.v=2` the log has every request.
Not tested on real hardware (`TEST` counts sectors read in the guest).

## 8. Recovery

### A dead daemon (`Transport endpoint is not connected`)

Order matters: the export and the binds hold the dead mount. Source:
manual "Exporting over NFS" (the bind-mount restart order) and "Shutdown,
crashes and restarts". Not tested: no test kills the daemon under this
layout.

```bash
exportfs -u 192.168.1.0/24:/mnt/btrfs.cached
umount /mnt/btrfs.cached/subvol /mnt/btrfs.cached/media
umount -l /mnt/btrfs.cached
mount /mnt/btrfs.cached
mount /mnt/btrfs.cached/subvol
mount /mnt/btrfs.cached/media
exportfs -r
exportfs -f
```

`umount -l` because the dead mount is busy. dcfs does not unmount itself.
`exportfs -f` because nfsd's cache holds the old mount and answers `EIO`
until it is flushed. NFS clients keep their handles through a restart on
the same database; after a crash the rows since the last sync point are
lost and those handles get `ESTALE`.

### Access through the mount hangs

Three dcfs guest tests on btrfs have each hung once, every process asleep,
with the cause unknown (followups F1573, F1578). If a process stalls on
`/mnt/btrfs.cached` and dcfs uses no CPU, capture the kernel's stacks
before anything else, then restart:

```bash
echo w > /proc/sysrq-trigger   # tasks blocked in uninterruptible sleep
echo t > /proc/sysrq-trigger   # every task, dcfs's included
journalctl -k -b > /root/dcfs-hang-$(date +%F-%H%M).txt
```

Then stop the daemon by its PID (`pgrep -x dcfs` lists it; check it is
the one serving `/mnt/btrfs.cached`) with `kill -TERM PID` and follow "A
dead daemon" above. Keep the saved file: its stacks name what dcfs and
the stalled process were waiting on, which no test has caught yet.

### The cache was poisoned

If an fsync of the cache database fails (the cache disk's I/O error),
dcfs fails the request with `EIO`, renames the cache database
(`/var/lib/dcfs/btrfs.db`) and its `-wal` and `-shm` to `*.poisoned`
beside it for later inspection, and exits with status 32, logging where
the files went. Its mount is then dead: follow "A dead daemon" above. The
next start makes a fresh cache, which re-reads the pool (a cold cache,
step 5). Check the cache disk first.

### A start that refuses

The reason is on the standard error of `mount`, in the journal under
systemd: `journalctl -u mnt-btrfs.cached.mount` (manual "What the log
messages mean"):

- `Cache database X is in use by another dcfs process`: a second dcfs, or
  the old daemon still finishing. Wait, or find the daemon.
- `Cache database X was created for filesystem A, but SOURCE is on B`: the
  database is another filesystem's. Wrong `dcfs.cache_db`, or the pool was
  replaced. Wipe it only if the pool is the intended one.
- A refusal that names a newer schema: the database was written by a newer
  dcfs, after a downgrade (manual "Upgrading dcfs"). Wipe it.
- A refusal that says the superblock is read-only under a read-write
  mount: btrfs went read-only after an error. Unmount everything over it,
  check the filesystem, mount it again.

Wipe one cache (manual "Wiping the cache of one instance"):

```bash
exportfs -ua
umount /mnt/btrfs.cached/subvol /mnt/btrfs.cached/media
umount /mnt/btrfs.cached
rm -f /var/lib/dcfs/btrfs.db{,-wal,-shm}
mount /mnt/btrfs.cached
mount /mnt/btrfs.cached/subvol
mount /mnt/btrfs.cached/media
exportfs -ra
```

Before the `rm`, every dcfs mount of the pool has to be gone, one
unmounted with `umount -l` after a dead daemon included: end the programs
that still hold files open on it, or reboot. The new cache does not know
of that mount and would miss what they write (manual).

NFS clients holding handles get `ESTALE` (`EBADF` on a file held open);
they never get another file. Nothing is lost on the pool. Then warm the
cache again (step 5). Not tested.

`fsck.dcfs -n -o dcfs.cache_db=/var/lib/dcfs/btrfs.db /mnt/btrfs` checks
the database while unmounted (manual "Checking a dcfs filesystem"; not
tested here).

### After a power cut

On the next boot the mounts come up from fstab. dcfs sees that the last
run did not end cleanly, logs a WARNING ("did not shut down cleanly", with
the count of dirty cache entries it recovered), and forgets what it cached
about entries changed since dcfs last synced the backing filesystem (about
the last half minute of use); it reads them again before it serves the
mount. Rows recorded after the cache database's last durable
commit are lost with their NFS handles (`ESTALE`); a handle for a file that
existed before then still opens it. `TEST` boot 3 checks all of it: the
unclean-end line is in the journal and the clean-end line is not, a handle
saved before the cut still opens the file, and what NFS wrote and synced is
there. What the cut does to a write nothing synced is printed, not judged. Do
nothing unless it recurs; then find why the machine loses power.

## 9. Upgrades

```bash
sudo install -m 0755 bazel-bin/dcfs/main /usr/local/bin/dcfs.new
sudo mv /usr/local/bin/dcfs.new /usr/local/bin/dcfs
```

A running dcfs keeps its old binary: the upgrade takes effect when the
mount is unmounted and mounted again. Do that as the recovery sequence of
step 8 (export off, binds off, dcfs off, dcfs on, binds on, export on,
`exportfs -f`); stop programs that use the mount first, or the unmount
fails with `EBUSY` (manual "Upgrading dcfs").

From 0.3.0 on an update keeps the cache, whose schema the first start brings
up to the new version's. An update from 0.2 means a cold cache: it starts an
empty one in its place and logs a WARNING. NFS clients get `ESTALE`. Plan a
maintenance window for that one: the whole pool is re-listed and the disks
spin up (step 5). A downgrade over a newer database refuses to start: wipe it.
Not tested on this layout.

## 10. The final hardware check (21.2)

Source: `docs/plan/phases/21-real-hardware-checks.md`, steps 21.1 and
21.2. QEMU cannot show that a real disk stays spun down; this is that
check on the server, through `mount.dcfs` and fstab, with the subvolumes
and submounts as used there. Record the result in `docs/plan/log.md`.

1. Mount as in steps 3 and 4, cache on the OS disk. Warm the cache:
   `find /mnt/btrfs.cached -xdev > /dev/null`.
2. Write back the access times the warm-up stamped (under `relatime` the
   first listing of each directory stamps it, and btrfs's next commit
   would wake the disks), then spin the pool's disks down and confirm
   standby:

   ```bash
   sync
   hdparm -y /dev/sdX
   hdparm -C /dev/sdX      # standby
   ```

   (`smartctl -n standby -i /dev/sdX` also checks without waking it.)
3. For an hour, run a metadata workload through `/mnt/btrfs.cached`: `ls -R`,
   `find`, `stat`, `updatedb` restricted to the mount, `df`, and browsing
   over NFS from another machine. Check standby every few minutes. The
   disks must stay in standby. Any spin-up during metadata-only activity
   is a bug: send the journal (step 7) and reproduce it in QEMU as a
   failing test before it is fixed.
4. Read a file: the disk spins up (expected). Let it spin down again and
   repeat step 3 briefly. Reading that file again from memory may wake
   the disk once more: `relatime` stamps it at most once a day, and
   btrfs's commit writes the stamp (expected, limitations).
5. Unmount and mount again (the sequence of step 8); repeat step 3 briefly
   (a warm restart).
6. The unclean shutdown: with the disks idle and in standby, power the
   server off (pull the power, not `shutdown`). Start it. Check:

   ```bash
   journalctl -b -t dcfs | grep -i 'did not shut down cleanly'
   findmnt /mnt/btrfs.cached
   ls /mnt/btrfs.cached/subvol
   ```

   The line is there, the mounts are up, the binds show real contents.
   An NFS client that mounted before the cut can read a file it had open
   (rows made after the last durable commit get `ESTALE`, step 8). Repeat
   step 3 briefly: the disks must stay in standby after the recovery's
   re-reads, which spin them once.

The snapraid and snapper notes for this layout are in
`docs/plan/phases/21-real-hardware-checks.md` ("21.1 notes for russ's
setup"): they predate the clone layout, so read them for what to run, not
for the dcfs options they name.
