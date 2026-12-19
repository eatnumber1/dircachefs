# FS_IOC_SHUTDOWN through dcfs (F1442): design note

Researched by: Claude Opus 5.5 (dcfs-protocol worker), 2026-12-19

Row F1442 (russ, 2026-12-11, relayed: "For filesystem shutdown on a dcfs
mount, yes I want it. Behave like the backing."). Nothing was built or run
for this note. Kernel statements are from reading source: Linux v7.3-rc7
and v6.12 (`git show v6.12:PATH`). xfstests statements are from the pinned
archive (`MODULE.bazel`, `xfstests-2026.05.17`) as Bazel fetched it, and
from the repository's `test/qemu/guest/xfstests.*.notrun` lists.

## Summary

- Forwarding the ioctl is small; three things around it are not. (1) FUSE
  never gives dcfs the caller's flag. (2) After the stop, native ext4 and
  native xfs answer differently. (3) Nothing in the xfstests guest remounts
  a stopped backing, so no shutdown test can get past its first cycle
  mount.
- dcfs's own state needs nothing new. dcfs serves one request at a time,
  so a forwarded stop never lands in the middle of a dcfs mutation. Every
  row describing a backing change that may not be durable is already
  dirty. After the stop every sync point fails (the step 11.5 and 24.4
  guards), so the dirty set survives to the next start. That start, over
  the remounted backing, recovers. This is the power-loss case the dirty
  set exists for, with the cache disk keeping everything.
- Proposed behaviour: forward the ioctl as the caller. Pass the caller's
  flag unchanged, read from the caller's own memory. Send no bytes back.
  Afterwards keep the existing crashed-backing behaviour: cached answers
  are served, and everything that reaches the backing fails with the
  backing's error. The mount stays like that until the administrator
  unmounts dcfs, remounts the backing and mounts dcfs again.
- Of the 31 xfstests cases, 25 would run. The other 6 move to another
  "not run" reason that is a good one.
- russ decided the three questions on 2026-12-19; see "Decisions" at the end.

## 1. What exists

### Forwarded ioctls

`dcfs/dir_cache_fs.cc:kForwardedIoctls` is the allowlist. Every other
command, and every command from a 32-bit caller whose layout differs, gets
`ENOTTY` (`dcfs/dir_cache_fs.cc:DirCacheFS::Ioctl`). The design text is in
`docs/design.md`, "Ioctls" and "Discard and the label". The governing rule
is `docs/rules/design/behave-like-backing.md`.

Each entry has an `IoctlEffect`:

- `kReadsObject`: `FS_IOC_GETFLAGS`, `FS_IOC_FSGETXATTR`,
  `FS_IOC_GETVERSION`, sent as root.
- `kChangesObject`: `FS_IOC_SETFLAGS` and `FS_IOC_FSSETXATTR`, made as a
  mutation of the object's attributes, as the caller.
- `kAddressesFilesystem`: `FITRIM`, `FS_IOC_GETFSLABEL`,
  `FS_IOC_SETFSLABEL`. These are sent as the caller, with the
  capabilities /proc shows for it, root's included
  (`dcfs/backing.h:FilesystemIoctlFd`,
  `dcfs/fuse_request.cc:FuseRequest::CallerWithItsCapabilities`). A
  capability counts only if the caller shares dcfs's user namespace, which
  is the init namespace (`dcfs/fuse_request.cc:CapabilitiesShown`). There
  is no mutation, refresh or drop.

The shutdown ioctl is a whole-filesystem call, so it belongs with the
third kind. It cannot simply join that kind, though: see 2.1.

### A backing that crashed under dcfs

`docs/design.md`, "A crashed backing filesystem" (step 11.5), describes
this case, and `test/qemu/guest/fault_shutdown.sh` pins it. The test runs
on ext4, xfs and btrfs, with each flag, and stops the backing directly
with `testutil shutdown` on the backing mount. Its row in
`test/qemu/README.md` lists what it pins:

- dcfs keeps serving what it has cached. The held create, new mutations
  and reads of contents fail. Nothing is served that was not served
  before.
- The clean shutdown's sync point fails, so `clean_shutdown` stays 0 and
  the dirty set survives. `dcfs/backing.cc:SyncfsMadeDurable` guarantees
  the sync point fails:
  - xfs (from Linux 5.17) and ext4 (from 6.13) fail `syncfs` itself.
  - On 6.12's ext4, f2fs and every other filesystem, the source's root is
    fsynced after a `syncfs` that succeeded, and that fsync fails. The
    kernel test is
    `test/qemu/guest/kernel_facts_test.cc:ShutDownXfsFactsTest`, and
    `StoppedExt4FactsTest` in the same file.
- A start without a remount is refused on xfs, because the open of SOURCE
  fails. On ext4 the start succeeds, serves nothing new, and every create
  fails.
- After the remount, everything served matches the backing. `nologflush`
  lost the unsynced create; `default` and `logflush` kept it.

The model leaves this out. `formal/README.md`, "What is modelled, and what
is not", says so: a `syncfs` that succeeds while making nothing durable is
outside the model, and the code guards it instead.

### What changes when the request comes through dcfs

- **The stop arrives as a request.** dcfs is single-threaded inside
  libfuse's session loop (`dcfs/dir_cache_fs.h:MaybeSyncNow`), so the
  stop runs between two requests. It can never fall inside a dcfs
  mutation or a sync point. That rules out the "held in phase 1/2" cases
  of `fault_shutdown`, and the D3 window (a stop inside
  `sync_filesystem`, step 24.8). Those remain possible only for a stop
  made directly on the backing.
- **The flag is lost on the way.** See 2.1.
- **The reply must not write the caller's buffer.** See 2.1.
- **Every inode reaches the backing.** The ioctl may be sent on any
  inode, not only the root. `generic/623` sends it on a regular file
  (`xfs_io -x -c shutdown`). The existing descriptor logic in `Ioctl` (the
  shared fd, the removed record's, or one opened by handle) already covers
  any inode.

## 2. The semantics

### 2.1 Flags: FUSE does not carry them

`FS_IOC_SHUTDOWN` is `_IOR('X', 125, __u32)`. It has that one number under
every name: `include/uapi/linux/fs.h` from v7.1, `EXT4_IOC_SHUTDOWN`,
`XFS_IOC_GOINGDOWN`, `BTRFS_IOC_SHUTDOWN` and `F2FS_IOC_SHUTDOWN`. The
direction bits say "read" (kernel to user), but the argument is an input.
Every filesystem reads it with `get_user`:

- `fs/ext4/ioctl.c:ext4_ioctl_shutdown`
- `fs/xfs/xfs_ioctl.c:xfs_file_ioctl`
- `fs/btrfs/ioctl.c:btrfs_ioctl_shutdown`

all at v7.3-rc7; ext4 and xfs are the same at v6.12.

FUSE frames a regular file's ioctl as restricted
(`fs/fuse/ioctl.c:fuse_file_ioctl` passes flags 0) and builds its buffers
from `_IOC_DIR` and `_IOC_SIZE` (`fs/fuse/ioctl.c:fuse_do_ioctl`, v6.12
and v7.3-rc7). A `_IOR` command therefore reaches the daemon with
`in_size` 0 and `out_size` 4. Only `FS_IOC_MEASURE_VERITY` and
`FS_IOC_ENABLE_VERITY` are special-cased, and a restricted ioctl may not
ask for `FUSE_IOCTL_RETRY`. So dcfs receives the caller's pointer
(`fuse_ioctl_in.arg`, libfuse's `arg`, which
`dcfs/fuse_ops.cc:Ioctl` drops today) and never the flag value.

Two consequences follow.

**Adding the command to `kForwardedIoctls` as `kAddressesFilesystem`
would be wrong twice.**

- `FilesystemIoctlFd` would pass a zeroed four-byte buffer, so every stop
  would become `FS_SHUTDOWN_FLAGS_DEFAULT`: a freeze, which makes
  everything durable. `fault_shutdown` already shows that `nologflush`
  loses what `default` keeps, so a caller would see the difference.
- On success the reply would carry those four zero bytes, and
  `fuse_do_ioctl` copies a reply's bytes into the caller's buffer.
  Natively nothing is written there. The reply must carry no bytes.

**Behaving like the backing needs the caller's own value.** The options
are in Question 1. The recommended one reads the four bytes at `arg` from
the caller's memory through `/proc/<tid>/mem`, opened from dcfs's startup
/proc descriptor (`dcfs/backing.h:ProcDir`). Reading is safe, for these
reasons:

- `fuse_req.in.h.pid` is the calling thread's id in the connection's pid
  namespace (`fs/fuse/req.c:fuse_fill_creds` sets `args->pid` from
  `pid_nr_ns(task_pid(current), fc->pid_ns)`, v7.3-rc7).
- Once the request has been read by dcfs, the calling thread waits
  uninterruptibly for the reply (`fs/fuse/dev.c:request_wait_answer`:
  `wait_event` after `FR_SENT`, v7.3-rc7). Its id cannot be reused, and
  its address space is the one that made the call. (An exec in another
  thread waits for it in `de_thread`.)
- A sibling thread may change the u32 concurrently. Natively it can
  change it between syscall entry and `get_user` too, so that race is the
  caller's own.

Correction (2026-12-19, the review of the forward): dcfs reads the flag
with `process_vm_readv(2)`, not `/proc/<tid>/mem`. The /proc read uses
`FOLL_FORCE` (`fs/proc/base.c:mem_rw`), so it reads a `PROT_NONE` page:
a privileged caller whose pointer is in a guard page gets `EFAULT`
natively and stops nothing, but a forced read there finds zeros and
stops the backing filesystem. `process_vm_readv` pins without
`FOLL_FORCE` (`mm/process_vm_access.c:process_vm_rw_single_vec`, v6.12
and v7.3-rc7), so it reads what the caller may read; the guest kernels
gained `CONFIG_CROSS_MEMORY_ATTACH` (the need `cross_memory_attach`) for
it. The read goes through `//dcfs:syscalls`. A kernel without the
option answers `ENOSYS`; dcfs then answers the ioctl `ENOTTY`, as before
the forward, and logs one WARNING in the run: the option is needed for
this ioctl alone, never to run.

A second correction (2026-12-19, the review of the fixes): dcfs reads
the caller's memory only for a caller that holds `CAP_SYS_ADMIN`, as the
backing checks the capability before it reads the flag. Any other
caller's flag goes down as a null pointer and gets the backing's `EPERM`.
Reading first let any user stall dcfs, which serves on one thread: a
pointer into a mapped file of the user's own FUSE filesystem makes
`process_vm_readv` fault the page in, and that server need never answer.
The residual: a caller with `CAP_SYS_ADMIN` can still do that. The FUSE
change of row F1635, which would copy the argument in, removes it.

The order of errors must match the backing's. Every backing checks
`capable(CAP_SYS_ADMIN)` before `get_user`, so `EPERM` comes before
`EFAULT`. If the read fails (the caller is outside dcfs's pid namespace,
`EFAULT`, or an LSM refuses), dcfs answers `EPERM` when the caller's
/proc shows no `CAP_SYS_ADMIN` in dcfs's namespace, and `EFAULT`
otherwise. With Yama's `ptrace_scope` at 3 the read always fails, so a
privileged caller gets `EFAULT`. That is a stated limitation, not a
silent change of flag.

**The flag goes through unchanged.** The backing validates it:

- ext4: `EINVAL` above `NOLOGFLUSH`.
- xfs: `EINVAL` in `xfs_fs_goingdown`'s default case.
- btrfs: `EINVAL` from `BTRFS_SHUTDOWN_FLAGS_LAST` up.

A repeat stop answers 0 on ext4 and btrfs (`ext4_force_shutdown`,
`btrfs_ioctl_shutdown`). A 32-bit caller has the same layout (one u32), so
its ioctl is forwarded as it is (`same_in_compat`). A backing without the
ioctl answers `ENOTTY`, and that is passed back too:

- btrfs before v7.1. Commit 6b1ac78dd0f2 added the ioctl in v6.19 behind
  `CONFIG_BTRFS_EXPERIMENTAL`, and 41e706c07ef9 (v7.1-rc2) enabled it for
  every build.
- tmpfs.

### 2.2 dcfs's own state at the stop

There is nothing to do before or with the stop. The invariants this rests
on:

1. **Serialized.** The forwarded stop runs between requests, so no dcfs
   mutation is between its phase 1 and its phase 3 when the backing stops.
   (2.4 discusses FUSE passthrough I/O, which bypasses dcfs.)
2. **Dirty covers non-durable.** Every backing change dcfs made since the
   last sync point that succeeded has a dirty row. Phase 1 commits it with
   `kSync` before the syscall (`formal/README.md`, `CrashSafe`). dcfs is
   SOURCE's only writer, so a clean row describes durable state. A fill
   after the stop that still succeeds (ext4's lookups can be answered
   from its buffer cache) reads the backing's memory. Only dcfs's own
   dirty mutations make that memory differ from the disk, and a fill does
   not clear a dirty row.
3. **No sync point clears after a stop.** `SyncfsMadeDurable` makes every
   sync point fail:
   - xfs and ext4 (6.13 on): their `syncfs` fails.
   - btrfs: its `syncfs` fails with `EROFS`. `btrfs_force_shutdown` sets
     `fs_error`, and `start_transaction` refuses with `EROFS` once it is
     set, before it looks for a running transaction
     (`fs/btrfs/transaction.c:start_transaction`, reached from
     `fs/btrfs/super.c:btrfs_sync_fs` by
     `btrfs_attach_transaction_barrier`, v7.3-rc7). The fsync of an idle
     root that follows does not catch a stop: `btrfs_sync_file` returns 0
     at `skip_inode_logging` before it starts a transaction.
   - 6.12's ext4 and f2fs: the root fsync fails.

   Correction (2026-12-19): the first version of this note said a stopped
   btrfs answers `syncfs` with 0 when no transaction runs. It does not:
   the `EROFS` check comes first. Step 1's
   `test/qemu/guest/kernel_facts_shutdown_test.cc` pins the `EROFS` and
   the root fsync's 0.
4. **Recovery is a power loss with a perfect cache disk.** After the
   remount the backing is one of the states a crash at the stop may leave
   (`BCrash` under its regime; `default` leaves exactly the current
   state, because it freezes first). The cache is whatever the run
   committed. `CrashSafe` already covers that combination.

An in-memory "stopped" mark that refuses every later sync point would make
point 3 independent of per-filesystem facts. It has no reachable cause
once the btrfs fact is pinned: no known filesystem answers both `syncfs`
and the root fsync with success after a stop. The rule "every branch
names its reachable cause" therefore leaves it out, and the kernel facts
tests are what guard point 3.

One more case to pin. If the cache database lives on the stopped
superblock, the next durable point fails, the run is poisoned
(`formal/durability.tla`, `poisoned`), and the daemon ends with the cache
renamed aside. That is fail-safe. The mount is left dead (F1452's ruling:
dcfs never unmounts itself).

### 2.3 The running daemon after the stop: native ext4 and xfs differ

After a stop, native ext4 and native xfs do not agree with each other:

| Operation (natively) | ext4 | xfs |
|---|---|---|
| `stat`, cached inode | 0 (`ext4_getattr`) | `EIO` (`xfs_vn_getattr`) |
| lookup of a name | may succeed from buffer cache | `EIO` (`xfs_lookup`) |
| open | `EIO` (`ext4_file_open`) | `EIO` |
| `fsync` | `EIO` | `EIO` |
| any mutation | `EIO` | `EIO` |

All rows are v7.3-rc7; `xfs_vn_getattr` checks the same way at v6.12.
Through dcfs today:

- The kernel's FUSE caches (infinite timeouts) answer `stat` and cached
  lookups without asking dcfs.
- dcfs answers cached lookups, attributes and complete listings.
- Everything that reaches the backing fails with the backing's error.

That matches ext4 closely. On xfs, `stat` and lookups succeed where
native fails. The options for closing that gap, and their costs, are
Question 2. The existing `fault_shutdown` expectations ("nothing is served
that was not served before"; new mutations and content reads fail) are
the recommended behaviour, unchanged.

### 2.4 Who may call it

The caller, never the daemon. Each backing's only check is
`capable(CAP_SYS_ADMIN)` in the init user namespace, and FUSE makes no
check of its own. This is exactly `kAddressesFilesystem`'s rule, through
`FilesystemIoctlFd`:

- A root caller that dropped the capability gets `EPERM`.
- A root of a child user namespace gets `EPERM`, because
  `CapabilitiesShown` counts no capability outside dcfs's namespace.
- An unprivileged caller gets `EPERM`.

The stop affects the whole superblock, including other mounts of it and,
in russ's deployment (dcfs over the whole btrfs), the system's root
filesystem. Natively, the same privilege on the backing path does the
same, so this adds no power.

Passthrough opens (FUSE passthrough of file I/O) are the backing's own
files. Their I/O after the stop fails in the backing like native I/O, and
their page cache is the backing's, which the crash regime (`BCrash`)
already describes.

### 2.5 xfstests

From `common/rc` in the pinned archive:

- `_require_scratch_shutdown` needs `src/godown` to exist. It then runs
  `_scratch_mkfs` (a no-op for `FSTYP=fuse`), `_scratch_mount`,
  `src/godown -f $SCRATCH_MNT`, which must succeed (otherwise
  "fuse does not support shutdown"), and `_scratch_unmount`.
- `_scratch_shutdown [-f]` runs `src/godown`: `-f` means `LOGFLUSH`, no
  flag means `NOLOGFLUSH`. Nothing in the suite sends `DEFAULT`.
- `_require_xfs_io_command shutdown` (behind `_require_xfs_io_shutdown`,
  `generic/623`) runs `xfs_io -x -c shutdown` on a file in TEST_DIR, then
  `_test_cycle_mount`. It stops the TEST filesystem, not the scratch one.

What a FUSE filesystem must do to pass `_require_scratch_shutdown`:

1. The image must contain `src/godown`. All 31 lines in each
   `xfstests.<fstype>.notrun` today read "src/godown executable not
   found", or "xfs_io shutdown failed" for 623.
   `third_party/xfstests/README.md` notes that it is not built because the
   shim lacks the XFS ioctls.
2. The ioctl on the mount's root must return 0.
3. After `_scratch_cycle_mount` the filesystem must be usable and hold
   what the crash kept. Natively, unmounting and mounting the device
   replays the log. Under dcfs the backing is mounted by the harness
   (`test/qemu/guest/xfstests.sh`: `backing_mount` of vda and vdb on
   `/backing/test` and `/backing/scratch`). A dcfs cycle mount leaves the
   backing stopped: xfs refuses the start, and ext4 serves nothing new.
   So the guest's `mount.fuse.dcfs` wrapper (or `umount.fuse.dcfs`) must
   act as the administrator and remount the backing device before dcfs
   starts. This applies to both TEST and SCRATCH, because of 623's probe.
   See Question 3.

Which of the 31 it enables. The order of each test's `_require_*` lines
decides this.

- **Stop at a later requirement whose reason is already in
  `test/qemu/guest/xfstests.skipped_reasons` (6):**
  - `generic/042` and `generic/050`: `_require_local_device`.
  - `generic/052`, `054` and `055`: `_require_logstate`, "fuse does not
    support log state".
  - `generic/766`: `_require_logdev`, "requires a valid ...".

  766's reason is not in `skipped_reasons` and would be listed as an
  ordinary "not run".
- **Would run (25):** `generic/043`, `044`, `045`, `046`, `047`, `048`,
  `049`, `051`, `392`, `417`, `461`, `468`, `474`, `505`, `507`, `508`,
  `530`, `536`, `599`, `622`, `623`, `635`, `646`, `705` and `737`.

  Of these, `508` (`_require_scratch_btime`), `417` and `599` (read-only
  mounts and remounts) and `622` (lazytime) depend on other dcfs support
  and may stop or fail for those reasons. Only `generic/623.out` expects
  an errno after the stop (`fsync: Input/output error`), and dcfs gives
  it, because the `FSYNC` reaches the backing.
- **On btrfs before v7.1:** all of them answer `ENOTTY` through dcfs.
  The reason becomes "fuse does not support shutdown", which matches
  `^fuse does not ` in `skipped_reasons`, a good reason.

## 3. Proposed behaviour

1. Add a fourth `IoctlEffect`, `kStopsFilesystem`, for `FS_IOC_SHUTDOWN`
   (`same_in_compat`). Plumb libfuse's `arg` through `fuse_ops.cc:Ioctl`
   to `DirCacheFS::Ioctl`.
2. Read the u32 at `arg` from `/proc/<tid>/mem`, with the error order of
   2.1.
3. Send it as the caller with `FilesystemIoctlFd` (as input), on the
   inode's descriptor, as the existing code opens it.
4. Reply with the backing's result and no bytes.
5. Afterwards, nothing new. Requests keep the crashed-backing behaviour of
   `docs/design.md`, and sync points fail as they do today. The clean
   shutdown leaves `clean_shutdown` 0. The next start, over the
   administrator's remount, recovers.
6. Design text goes in `docs/rules/design/_sections.md` ("Ioctls" and "A
   crashed backing filesystem"; regenerated with `//tools:rules_gen`).
   That includes the administrator's procedure: unmount dcfs, remount the
   backing, mount dcfs.

## 4. Model changes (before the code)

These are in `formal/dcfs_steps.tla`, with the README's tables. The
backing stop becomes modelled instead of "outside the model":

- **`BackingStop(flag)`.** A request step while `mode = "up"`. It fixes
  `bAfter`, the backing state a remount will find:
  - `DEFAULT`: `{bCur}`.
  - `LOGFLUSH` and `NOLOGFLUSH`: `BCrash` under the regime. The two
    differ in data, which the model abstracts.

  It sets `stopped`.
- **While `stopped`:** every action that reaches the backing (a
  mutation's syscall, a fill, a probe, the sync's `syncfs` arm) fails
  without changing `bCur`. That is `SyncCanFail` forced to failure for
  every sync step (`formal/dcfs_sync.tla:FailOpts`). The cache serves as
  it is.
- **`Remount`.** After the daemon has stopped (clean exit or crash):
  `bSeq := <<bAfter>>`, `stopped := FALSE`. Then the existing `Restart`.
- **Properties.**
  - `CacheNeverWrong` is unchanged while stopped: it compares with `bCur`,
    the backing's memory, which is what native ext4 shows.
  - New `NoClearWhileStopped`: no `SyncClearDirty` or `StopClear` fires
    while `stopped`.
  - `CrashRefines` is extended to the remount after a stop.
- **Known bug.** Add `formal/known_bugs/stopped_sync_clears.cfg`. It lets
  a sync point "succeed" while stopped (6.12's ext4 without the root
  fsync), and it must fail `CrashSafe` after the remount. This is the
  model's own copy of step 24.4's finding.
- **Trace validation.** Map the new `Ioctl` stop to `BackingStop`, so
  that `formal/Trace.tla` follows `fault_shutdown`'s through-dcfs runs.

`formal/durability.tla` is unchanged: the cache disk's lag does not move.

## 5. Test-first steps

Order as in the row: kernel facts, the TLA+ step, then the forward.

1. **Kernel facts**, in `test/qemu/guest/kernel_facts_test.cc`:
   - FUSE frames `FS_IOC_SHUTDOWN` with `in_size` 0, `out_size` 4 and
     `arg` set to the caller's pointer. Record this with
     `RecordingFuseServer`'s `IOCTL` records.
   - Natively on ext4, xfs and btrfs (v7.1 and later), using vdc:
     - `EPERM` without `CAP_SYS_ADMIN`, ahead of a bad pointer's
       `EFAULT`.
     - `EINVAL` for flag 3.
     - A repeat answers 0.
     - After a stop, `stat` of a cached inode: ext4 0, xfs `EIO`.
   - btrfs after a stop: `syncfs` fails with `EROFS`, and the fsync of
     its idle root answers 0 (point 3 of 2.2).
   - btrfs before v7.1: `ENOTTY`.
2. **TLA+**, as in section 4: `MC_` targets green, and the known-bug
   configuration red as it should be.
3. **Red tests for the forward:**
   - Extend `fault_shutdown` with a through-dcfs flavour:
     `testutil shutdown` on the dcfs mount, each flag, ext4, xfs and
     btrfs. It has the same expectations as the direct stop, plus "after
     the remount everything served matches the backing".
   - Caller-credential cases next to `FITRIM`'s in the guest's
     `caller_capabilities_test`: a root that dropped `CAP_SYS_ADMIN`, a
     namespaced root, and an unprivileged caller get `EPERM`, and the
     backing stays up.
   - The caller's u32 is unchanged after the call.
   - A 32-bit caller.
   - `ENOTTY` from a backing without the ioctl.
   - A unit test in `dcfs/dir_cache_fs_test.cc` that the command is
     forwarded with the flag read from the caller, against a fake /proc
     `mem`.
4. **The forward** (section 3), with its design text.
5. **xfstests:**
   - Build `src/godown`. Declare `XFS_IOC_GOINGDOWN` in the shim or
     point godown at `FS_IOC_SHUTDOWN`'s number.
   - Make the guest wrapper remount the backing (Question 3).
   - Then move the 31 lines: 25 leave `.notrun`, each passing or listed
     in `expected_failures` with its reason, and 6 change reason.

## Decisions (russ, 2026-12-19)

1. **The flag: read the caller's memory.** russ: "Read the caller's memory
   and let's add a kernel fix to our backlog of fixes to do". dcfs reads
   the u32 at `arg` through `/proc/<tid>/mem`. A flag it cannot read
   (Yama `ptrace_scope` 3, or the caller gone) gets the read's error as
   the reply, ordered after the backing's `EPERM` as in 2.1. The upstream
   FUSE change that would carry the argument is row F1635.
2. **After a stop: as today.** russ: "As today (Recommended)". dcfs
   serves what it has cached and passes back the backing's errors. There
   is no in-memory stopped mark and no abort.
3. **The xfstests guest: remount the backing.** Left to Product, which
   took option (a): the guest's mount wrapper unmounts and mounts the
   backing device before dcfs starts. Its cost is measured; if it is
   large, the remount is made only for the shutdown tests.

The options that were put to russ:

1. The flag: (a) read the caller's u32 from `/proc/<tid>/mem`; (b) always
   send one flag; (c) an upstream FUSE change.
2. After the stop: (a) today's crashed-backing behaviour; (b) `EIO` from
   dcfs after a stop on an xfs backing; (c) as (b), plus dropping the
   kernel's caches; (d) aborting the connection.
3. The harness: (a) always remount the backing before dcfs starts; (b)
   remount only a stopped backing.
