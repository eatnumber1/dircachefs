# Phase 21 — Real-hardware checks (manual, russ)

QEMU cannot show that a real disk stays spun down. These checks are run by
russ on real hardware, from a written procedure, and recorded in `log.md`.

**21.1 Trial on a spare disk (after Phase 11).** On a disk holding nothing
precious:
1. Mount dcfs over it (command-line form current at that point) with the
   cache on an always-on disk; warm the cache (`find` over the tree).
2. Spin the disk down (`hdparm -y`) and confirm standby (`hdparm -C`, or
   `smartctl -n standby -i`).
3. For an hour, run a metadata workload: `ls -R`, `find`, `stat`,
   `updatedb` restricted to the mount, `df`, browsing over NFS from
   another machine. Check standby every few minutes; the disk must stay
   in standby throughout.
4. Read a file: the disk spins up (expected); let it spin down again and
   repeat step 3 briefly.
5. Unmount and remount; repeat step 3 briefly (warm restart).
Any spin-up during metadata-only activity is a bug: reproduce it in QEMU
as a failing test (Phase 10's idle test or a new one) before fixing.

**21.2 Final check before deployment (after every other phase).** Dropped
(russ, 2026-12-27: "drop this"), and not done. The
same procedure on the target setup, through the `mount.dcfs` wrapper and
fstab, including submounts or btrfs subvolumes as used there, and an
unclean shutdown (power off during idle) followed by a restart.

**Target server** (russ, 2026-10-05): x86_64 (the architecture all tests
use). Its kernel is upgraded to at least 6.9 before 21.2 (dcfs needs FUSE
passthrough and `FS_IOC_GETFSUUID`); the same applies to the machine used
for 21.1.

**Deployment rule (russ; amended 2026-12-16):** dcfs goes on the server
with precious data only after every correctness phase is done, all tests
pass, the slow tier included. (Until 2026-12-27 it also asked for a soak
run and for 21.2, which russ dropped that day; "dcfs is deployed on one
disk on my server".) russ,
2026-12-16: "Drop the \"until every phase is done\" rule. Replace it with
\"until every correctness phase is done\"". Work that is not a correctness
issue, such as multi-threading (F1552), waits until after deployment.

## 21.1 notes for russ's setup (2026-10-10)

**Superseded for 21.2 and deployment (2026-12-16).** These notes predate
the clone of SOURCE (F1346): there is no `dcfs.fstype=bind` or directory
form now, subvolumes are served as stubs with derived identities and live
attributes from pins held for dcfs's lifetime (F1549), mounts below
SOURCE show their covered directory, and the administrator binds the
uncached subvolume or submount over dcfs. The kernel floor is the tested
kernels (docs/rules/design/test-minimum-kernel.md), which cover russ's
7.0. Follow docs/runbook-file-server.md (F1551), whose layout
//test/qemu:deployment_systemd_test runs (F1548). The snapraid points
below still hold in substance: snapper's `.snapshots` and snapraid's
content subvolume are subvolumes dcfs does not enter, so their native
writes do not reach the cache; noatime on the pool.

- **Kernel floor.** The dev host runs 6.8.0-146-generic; dcfs needs 6.9
  (FS_IOC_GETFSUUID, FUSE passthrough). Boot an HWE kernel (6.11 or 6.14
  on 24.04) before the trial; 6.13+ only matters if the connectable-handle
  path (13.5) ever returns.
- **snapraid-btrfs** (snapper snapshots of each data disk, snapraid run
  against the snapshot paths). Through dcfs a snapshot is a subvolume and
  so a boundary stub (contents ENOTSUP), so snapraid keeps running against
  the backing btrfs directly, outside dcfs. It coexists if: (1) nothing
  writes to the served tree behind dcfs: snapper writes only inside
  `.snapshots`, a subvolume dcfs does not cache, fine; snapraid's `content`
  file must not be cached by dcfs if snapraid writes it natively; russ's
  layout puts it on its own subvolume
  (`/mnt/<disk>-data/snapraid-ignore/snapraid.content`), which is a
  boundary stub to dcfs, so the native writes are invisible to the cache
  and the rule holds as is (the stub cannot be entered through the mount,
  which nothing needs); (2) native reads are fine except atime
  (dcfs caches file atimes from held fds and directory atimes cache-only,
  so a native read's relatime update is not seen): `noatime` on the backing
  or indifference; (3) no native restores or `fix` into the served tree
  while mounted. dcfs does not make snapraid's scans cheaper (they read the
  snapshot on the backing); its benefit is for the live tree's readers
  while the disks sleep. A dcfs instance per snapshot
  (`dcfs.fstype=btrfs,subvol=`) is cold every time (new identity).
  To verify in the trial: `.snapshots` appears as a stub, the rest of the
  tree is unaffected (15.4 finishes the stub behaviour), a snapraid sync
  during the trial changes nothing dcfs serves.
- **First configuration.** The directory form (`dcfs.fstype=bind` since
  15.9) over a directory of the spare disk, or the production shape the
  systemd guest asserts: the disk mounted at a raw path and dcfs on the
  consumers' path with `dcfs.fstype=bind,x-systemd.requires-mounts-for=<raw>`
  (snapper and snapraid use the raw path). The other shape, a native bind
  of the original to a raw path and dcfs over the original, works only by
  hand with `mount --make-private` on the raw path and cannot be written in
  fstab (systemd sees a cycle),
  `dcfs.cache_db` on the fast disk, a tree without submounts, the
  README's operations table at hand; collect the daemon's CPU seconds and
  the sync-point cadence against the disk's spin-down (what the design
  promises and no test measures on real hardware); expect a slow first
  cold listing of a big tree (17.3 measures why).
- **Worth having first:** 15.5 (`fsck.dcfs`, for the sixth field) and 15.8
  (`allow_other` on by default), both in flight; 17.2's setgid fix is
  minor for a trial.

## 21.1 runbook (2026-10-11)

`docs/plan/notes/trial-runbook-2026-10-11.md` (348 lines, written from
the README and the sources, no step of it executed): kernel, build and
install, the disk and the two fstab lines, warm-up, spin-down and the
watcher one-liner, the hour of metadata work, a read, the warm restart,
the optional control hour, what to send back, a known-limits box. The
writer's guesses, for russ to check as he goes: passno `0` on the dcfs
(bind) line and `2` on the raw ext4 line, per the README (fsck.dcfs runs
through fstab only for device-backed lines; see the 15.11 note below);
the install has no target, so `install` and `ln` commands, with an
`/sbin/fsck.dcfs` link the README's install section omits (README gap);
the row-count query on `inodes`/`dentries` is the writer's; the daemon's
process name is found with `ps ... | grep '[d]cfs'`; the `updatedb`
flags are from memory; stopping smartd and the locate timers and waiting
for ext4lazyinit are the writer's additions; `hdparm`/`smartctl` output
text from memory.

## 21.1 first run, 2026-10-11 (notes/trial-2026-10-11.md)

Server side done by russ's own agent on the production file server, from
the minimal runbook: metadata-only work kept the disk in standby; a
one-byte read woke it through passthrough. Client leg over NFS in
progress from the dev host (an orchestrator subagent, staged so the
server can spin the disk down between stages). Not yet: the hour-long
watch, CPU and sync-point cadence, the control hour, the fstab shape.

**21.1 verdict (russ, 2026-10-11): success.** Metadata-only work, local
and from an NFS client over 175k files, left the disk in standby; one
data read woke it; an hour of remote rounds produced one wake, traced to
an unrelated read through the media pool's own export, not through dcfs.
Findings for the plan: 15.12 (an NFS export that is a bind of the
mountpoint across a daemon restart), the 524 stub error over NFS (15.4),
the fd-across-restarts design candidate. Still to do on hardware: the
cadence numbers, the control hour, the fstab shape, a write test on a
spare disk, handle survival with a read that must reach the server.
