# syncfs(2) on a dcfs mount: the options

Written by: Sonnet 5.5 (2026-12-19), a worker for Product

Status: research note for row F1643, no code changed. Nothing was built or
run, so nothing here is measured: every claim is from kernel source at the
tags v6.12, v6.18 and v7.3-rc7 (`git show TAG:PATH` in `~/Sources/linux`),
from the dcfs tree, or from mailing-list pages (marked WEB). A statement
that is my inference, or that I did not check, says so where it stands.
lore.kernel.org returned 403; the 2026-06 and 2021 list pages were read
through lkml.rescloud.iu.edu and lkml.iu.edu.

## Answer in brief

- russ ruled on 2026-12-19, relayed by Main ("Yes I agree"): syncfs(2)
  not reaching the backing is a bug to fix under "behave like the
  backing", not a limitation to choose.
- The kernel sends FUSE_SYNCFS only where `fc->sync_fs` is set: virtiofs,
  and fuseblk from v6.18. A plain /dev/fuse server never gets it, so
  `fuse_sync_fs` returns 0 and nothing is made durable. Verified below.
- Interim, being built now: `mount.fuse.dcfs` makes a read-only remount
  durable by remounting, then asking the daemon through a dcfs ioctl on the
  mount root to run a sync point, and reverts on failure. The same ioctl is
  how a program can make a dcfs mount durable until syncfs(2) reaches it.
  It does not make syncfs(2) itself work.
- Option (a), mount as fuseblk: not recommended. It works on 6.18 and
  later only, needs a placeholder block device per mount, renames the
  fstype to `fuseblk.dcfs` in every parser, and changes behaviour on
  other kernels.
- Option (b), an INIT flag letting a privileged server opt in: already in
  flight upstream (Jimmy Zuber, 2026-06). Smallest patch, needs a dcfs
  handler for one opcode.
- Option (c1), the kernel syncing the passthrough backing superblocks
  itself, shaped like `ovl_sync_fs`, with no server round trip: no stall
  argument applies, but it is a larger patch and is complete only if dcfs
  adds a NEW long-lived registration per backing filesystem.
- Timers, tracepoints, eBPF and O_SYNC backing files are rejected.
- Which patch first: section 6.

## 0. The facts in the problem statement, verified

- `fs/fuse/inode.c:fuse_sync_fs` (v6.12, v6.18, v7.3-rc7): returns 0 at
  once for `wait == 0` ("Userspace cannot handle the wait == 0 case"), 0
  if `!sb->s_root`, 0 if `!fc->sync_fs`; else `fuse_sync_fs_writes(fc)`
  and a FUSE_SYNCFS request on the root nodeid. `-ENOSYS` clears
  `fc->sync_fs` and counts as success.
- v6.12: `fc->sync_fs` is set only in `fs/fuse/virtio_fs.c:virtio_fs_get_tree`.
  `fuse_fill_super_common` does not set it.
- v6.18 and v7.3-rc7: `fuse_fill_super_common` sets `fc->sync_fs = 1` in
  the `ctx->is_bdev` branch. Commit d3906d8f3cee ("fuse: enable
  FUSE_SYNCFS for all fuseblk servers", Darrick Wong, 2025-09-15) is in
  v6.18 (`git tag --contains`). Its message: "Turn on syncfs for all
  fuseblk servers so that the ones in the know can flush cached
  intermediate data and logs to disk."
- 2d82ab251ef0 "virtiofs: propagate sync() to file server" (Greg Kurz,
  v5.14). Its commit message says: "Since a typical FUSE file server is an
  untrusted piece of software running in userspace, this is disabled by
  default." Only virtiofs enables it.
- `fs/fuse/fuse_i.h:struct fuse_conn` has `unsigned int sync_fs:1`
  ("Propagate syncfs() to server"), also read in
  `fs/fuse/file.c:fuse_writepage_add_to_bucket`.
- `include/uapi/linux/fuse.h:struct fuse_syncfs_in` is one
  `uint64_t padding`. The request header carries the root nodeid. No
  flags, no wait bit.
- Since v7.0, commit 76f9377cd2ab "writeback: don't block sync for
  filesystems with no data integrity guarantees" (Joanne Koong,
  2026-03-19): `fuse_sb_defaults` sets `SB_I_NO_DATA_INTEGRITY` on every
  FUSE superblock, and `fs/fs-writeback.c:sync_inodes_sb` then only wakes
  the flusher threads and returns. v6.18 has no such flag. This matters
  to writeback-cache servers. dcfs never grants FUSE_WRITEBACK_CACHE:
  `dcfs/fuse_init_policy_test.cc` lists it among the flags "Offered and
  never granted", and no non-test dcfs source names it. The kernel also
  refuses passthrough together with it (`process_init_reply`).

## 1. Option (a): mount as fuseblk

### What it needs

- `fs/fuse/inode.c:fuseblk_fs_type` has the flags
  FS_REQUIRES_DEV, FS_HAS_SUBTYPE and FS_ALLOW_IDMAP at v6.12 and v7.3-rc7
  (read, but not re-checked by the fact-check). No `FS_USERNS_MOUNT`: it needs
  CAP_SYS_ADMIN in the initial user namespace, which dcfs has.
- `fuse_get_tree` with `ctx->is_bdev` calls `get_tree_bdev`
  (`fs/super.c:get_tree_bdev_flags`): the mount source must be a path
  that `lookup_bdev` resolves to a block device. `sget_dev` keys the
  superblock by `dev_t`; if a live superblock of this type exists for the
  device, `fill_super` is skipped.
- `fuse_fill_super` still needs the `fd=` of /dev/fuse, rootmode, user_id
  and group_id: today's mount data plus a block device source.

### Which device

- The backing filesystem's own device: no. `setup_bdev_super` opens it
  with holder = the new superblock, and `block/bdev.c:bd_may_claim`
  returns false while another holder (ext4's superblock) is set. The
  mount fails; the errno (EBUSY) is my inference.
- A placeholder: a loop device on a small sparse file (a `brd` or
  `null_blk` node would do). `setup_bdev_super` refuses a read-only
  device for a writable mount (EACCES) and a frozen one (EBUSY).
- One device per mount. A second mount of the same device finds the first
  superblock in `sget_dev` and takes its root (`get_tree_bdev_flags`:
  `if (s->s_root)`), then `fuse_get_tree` discards the new connection
  (`fuse_mount_destroy`): the new daemon never receives a request. This
  bites dcfs's dead-mount design: a dead mount keeps its superblock, so a
  restarted dcfs on the same placeholder would attach to the dead one.
  `fuse_umount_begin` calls `retire_super` for a bdev superblock (v6.12
  and v7.3-rc7) and `super_s_dev_test` skips retired ones, so only a
  forced unmount frees the device for reuse.
- dcfs would create and free a loop device per mount
  (`LOOP_CTL_GET_FREE`, `LOOP_CONFIGURE`, autoclear). INFERENCE: I did not
  read `drivers/block/loop.c`; a crashed daemon could leak devices.

### fuse versus fuseblk in fs/fuse

Grep of `is_bdev`, `s_bdev`, `destroy`, `blksize` and `bmap` at the three
tags. Each item says helps, hurts or neutral for dcfs.

1. `fc->sync_fs = 1`, v6.18 and later only. Helps from 6.18. On 6.12 to
   6.17 fuseblk does not set it: option (a) does nothing there.
2. `ctx->destroy = true` (`fuse_init_fs_context`), so `fuse_conn_destroy`
   sends DESTROY and waits for the answer. Unmount waits for the daemon.
   Helps the README limitation that an unmount outside the helper does
   not wait. Hurts if the daemon is wedged: `umount` blocks (inference
   from `fuse_send_destroy` being a synchronous request). On a dead
   connection (`AbortConnection` in `dcfs/main.cc` aborts it) the request
   fails at once: neutral for dead mounts.
3. Synchronous RELEASE. v6.12 `fs/fuse/file.c` passes
   `fc->destroy` to `fuse_file_put`, so close() waits for the server on fuseblk.
   Commit 26e5c67deb2e "fuse: fix livelock in synchronous file put from
   fuseblk workers" (2025-09-15, in v6.18) changed it: v6.18 passes
   `false`, v7.3-rc7 passes `ff->fm->fc->auto_submounts`. So the
   difference exists on 6.12 to 6.17 (mainline tags; a stable backport of
   26e5c67deb2e was not checked). Hurts slightly.
4. `fs/fuse/file.c:fuse_bmap` sends BMAP only if `sb->s_bdev`; dcfs answers
   ENOSYS and the kernel sets `no_bmap`. Neutral.
5. `fuse_bdi_init`: for a bdev superblock it drops the device's bdi and
   makes a private one with the suffix `-fuseblk`. Writeback and readahead
   do not use the loop device's bdi. Neutral.
6. Block size. `fuse_fill_super_common` calls `sb_set_blocksize`
   with `ctx->blksize`, default `FUSE_DEFAULT_BLKSIZE` 512, for fuseblk only
   (`blksize=` is accepted only there); plain fuse uses PAGE_SIZE. Attr
   code falls back to `sb->s_blocksize_bits` when `attr->blksize == 0`, so
   `st_blksize` is 512 unless dcfs always sets it (not checked). v6.18
   saves `fc->blkbits` and then forces PAGE_SIZE; commit 93570c652b80
   "fuse: remove fc->blkbits workaround for partial writes" (in v6.19)
   removed that, so v6.19 and v7.3-rc7 use `ctx->blksize` again. The
   difference is therefore visible on 6.12 to 6.17 and on 6.19 and later,
   not on v6.18. `fuse_show_options` prints `,blksize=` when it is not 512.
   Hurts unless dcfs sets the attr block size.
7. `fuse_umount_begin`: `retire_super` for bdev superblocks only. Helps
   the restart-after-dead-mount case (needs a forced unmount).
8. `fs/sync.c:sync_filesystem` also calls `sync_blockdev_nowait` and
   `sync_blockdev` on the placeholder: cheap. `fs/super.c:fs_bdev_sync` and
   `fs_bdev_mark_dead` apply to the superblock (FUSE has no `->shutdown`).
   Neutral. A loop detach under the mount is a new way to disturb it
   (inference).
9. `/proc/self/mountinfo` shows `fs/proc_namespace.c` type "." subtype:
   `fuseblk.dcfs`, not `fuse.dcfs`. Hurts: the type checks for `fuse.dcfs`
   in `dcfs/main.cc`, `dcfs/mount_dcfs.cc` and `dcfs/umount_helper.cc`
   (two checks), the umount helper lookup (umount(8) would look for
   `umount.fuseblk.dcfs`, then `umount.fuseblk`: inference), docs and tests.
10. No difference for allow_other, default_permissions, FUSE_PASSTHROUGH
    (the INIT gate has no is_bdev test), io_uring (no `is_bdev` or
    `s_bdev` in `fs/fuse/dev_uring.c` at v7.3-rc7), or
    `allow_sys_admin_access`. Neutral.

### Is there a way to get fc->sync_fs without a block device?

No, from source: the setters are virtiofs and `ctx->is_bdev`, and
`is_bdev` is set only when the filesystem type is `fuseblk_fs_type`,
which forces `get_tree_bdev`. A loop device is the nearest thing. No
FUSE_DEV_IOC ioctl sets it.

### Verdict (a)

Works only on 6.18 and later, for the price of a loop device per mount,
the fstype rename, one-device-per-live-superblock discipline and a changed
block size on 6.12 to 6.17 and 6.19 or later. The kernel-enforced wait for
DESTROY at unmount is a side benefit. Not recommended.

## 2. Option (b): an INIT flag

### Gating today

Passthrough registration needs `capable(CAP_SYS_ADMIN)`
(`fs/fuse/backing.c:fuse_backing_open`; "TODO: relax CAP_SYS_ADMIN once
backing files are visible to lsof"). `fc->user_ns` is the mounter's
namespace; `fuse_sb_defaults` sets `SB_I_UNTRUSTED_MOUNTER` when the
superblock's namespace is not the initial one. There is no "privileged
server" bit besides these.

### Upstream history (WEB)

- 2021. Greg Kurz's v2/v3 text says "Since a typical FUSE file server is an
  untrusted piece of software ... Only enable it with virtiofs for now
  since virtiofsd is supposedly trusted by the guest kernel"
  (lkml.iu.edu/hypermail/linux/kernel/2105.0/03172.html). The v3 changelog
  credits "ignore the wait == 0 case (Miklos)". I did not find Miklos
  Szeredi's or Amir Goldstein's 2021 positions that search snippets
  suggested, nor Vivek Goyal's question: unverified, not relied on.
- 2025. d3906d8f3cee was part of Darrick Wong's fuseblk series. I found
  no objection text.
- 2026-06-16. Jimmy Zuber, "[PATCH 0/2] fuse: allow FUSE_SYNCFS for
  privileged userspace servers"
  (lkml.rescloud.iu.edu/2606.2/01331.html). The cover says a plain
  /dev/fuse server can opt in with an INIT flag `FUSE_HAS_SYNCFS`,
  "honored only for mounts owned by the initial user namespace", gated in
  `process_init_reply`; patch 2 is a selftest. The page states no bit
  number and no minor version (I did not read the diff).
- 2026-06-17. Miklos Szeredi's reply to patch 1/2
  (lkml.rescloud.iu.edu/2606.2/02416.html): "Sounds really easy to trick:
  start the server in the initial user ns, then clone the mounter with a
  new user/mount namespace."
- A v2 that checks CAP_SYS_ADMIN of the /dev/fuse opener rests on search
  snippets only: unverified.
- At v7.3-rc7, `include/uapi/linux/fuse.h` already uses bit 43
  (`FUSE_HAS_IO_URING_BUFPOOL`) and minor 46, the highest. INFERENCE: the
  patch needs renumbering to merge on current mainline. Its claimed
  "bit 43, minor 45 to 46" is unverified.

### The smallest acceptable patch (inference)

An INIT flag the kernel honours when the /dev/fuse opener has
CAP_SYS_ADMIN in the initial user namespace, recorded at open time (what
Miklos's objection points to), setting `fc->sync_fs`. dcfs side: answer
FUSE_SYNCFS with a sync point (syncfs of each backing filesystem), then
the result.

The request: FUSE_SYNCFS on the root nodeid, an 8-byte body, an error
reply. libfuse 3.18.2 has no syncfs hook: its source does not name SYNCFS
outside `fuse_kernel.h`, and it answers the opcode with ENOSYS, as
`docs/plan/notes/own-fuse-protocol-2026-12-19.md` records. dcfs replaces
libfuse (row F440), so the handler is a new opcode in dcfs's own
dispatcher.

sync(2) and syncfs(2): `fs/sync.c:ksys_sync` runs `sync_fs_one_sb` with
wait 0 then 1 over every writable superblock without `SB_I_SKIP_SYNC`;
`fuse_sync_fs` skips wait 0, so FUSE sends one FUSE_SYNCFS per sync(2) and
one per syncfs(2) (`sync_filesystem` calls `->sync_fs` with 0, then 1).
sync(2) already syncs the backing superblock itself, so dcfs's syncfs of
it would be redundant there (a second pass finds clean data). A wedged dcfs
could stall sync(2): the original objection.

Cost: months to merge, and only kernels with it. The minimum is 6.12, so
there is a fallback anyway.

## 3. Option (c)

### (c1) The kernel syncs the backing superblocks itself

What FUSE tracks per connection (v6.12 `fs/fuse/passthrough.c`, v7.3-rc7
`fs/fuse/backing.c`). `struct fuse_backing` in `fs/fuse/fuse_i.h` is
`{ file, cred, count, rcu }`, identical at both tags except that `cred` is
`const struct cred *` at v7.3-rc7.

- `fc->backing_files_map` is an IDR from id to `fuse_backing`.
  `fuse_backing_open` (FUSE_DEV_IOC_BACKING_OPEN) takes `fget_raw(fd)`,
  requires `backing_sb->s_stack_depth < fc->max_stack_depth`, allocates
  the id. `fuse_backing_close` removes it and drops the registration's
  reference. At v7.3-rc7 it also requires a regular file (`d_is_reg`);
  v6.12 has no such check.
- An open file with passthrough holds the `fuse_backing` (through the
  inode) and a `backing_file` made by `backing_file_open` on
  `fb->file->f_path`; that path pins the backing mount and superblock.
- Nothing records a set of backing superblocks, and the connection has no
  list of its open files.

How dcfs registers today (dcfs/dir_cache_fs.cc, the open path and
PassthroughClose): one id per inode on first open ("at most once per
inode"), reused by later opens of that inode, closed in Release. Nothing
is held for the run. So a walk of the IDR reaches only superblocks of
files that are open or registered now. It misses:

1. A file whose id was closed and that no open file holds, though its
   dirty pages are still in the backing superblock.
2. Metadata dcfs changed on the backing directly (creates, renames,
   setattr): no backing id covers them.
3. Non-passthrough fallback writes (dcfs writes to the backing).

Completeness therefore needs the kernel to remember the set of backing
superblocks for the connection's life, or dcfs to keep one registration
per backing filesystem for the run. The second is a NEW dcfs registration;
dcfs makes none like it today. Because `fuse_backing_open` requires a
regular file at v7.3-rc7, the served root directory will not do. Candidates
(all inference, none tried):

- A file dcfs creates: an `O_TMPFILE` file on each backing filesystem (no
  name, gone at exit; dcfs already handles O_TMPFILE inodes), or a created
  and unlinked file where the filesystem lacks O_TMPFILE. It costs one
  orphan inode and one id per filesystem, and nothing is visible in the
  clone. It must be created in a directory dcfs may write to on every
  backing filesystem, including read-only ones (where there is nothing
  to sync).
- An existing file dcfs already holds: the first file it opens on that
  filesystem. If that file is later unlinked, the held file keeps its
  space until dcfs exits, so this is worse.

What holding it open costs: the registration holds `fb->file`, whose
mount reference makes `umount` of that backing filesystem fail with
EBUSY for as long as dcfs runs, unless the unmount is lazy (inference;
whether dcfs's own held directory descriptors already have this effect
was not checked). A submount that appears later needs its own
registration when dcfs first meets it.

With such a registration per backing filesystem, a walk of the IDR reaches
every backing superblock, and `sync_filesystem` of each covers all three
cases above.

Locking and lifetime (inference from `fs/overlayfs/super.c:ovl_sync_fs`,
which does `down_read(&upper_sb->s_umount)`, `sync_filesystem(upper_sb)`
and `up_read` for wait 1 only, with `SB_I_SKIP_SYNC` set so sync(2) skips
it; and from `fs/sync.c:syncfs`, which takes `s_umount` shared itself):

- Reference: FUSE would hold `fb->file`, so the mount and superblock stay
  active. Under `fc->lock`, walk the IDR, `fuse_backing_get` (a
  `refcount_inc_not_zero`) each entry, drop the lock, sync, then
  `fuse_backing_put`. Deduplicate by `file_inode(fb->file)->i_sb`, which
  also handles two mounts of one filesystem.
- Order: the FUSE superblock's `s_umount` is held shared by the caller,
  then the backing's shared. The `s_stack_depth` check bounds the nesting
  and prevents a loop. `s_umount` has one lockdep class per filesystem
  type, so FUSE on FUSE needs a nesting annotation (not run).
- A frozen backing superblock makes the sync wait, as for any syncer.
- Wait: return 0 for wait 0 (as ovl does); walk for wait 1. Set
  `SB_I_SKIP_SYNC` on the FUSE superblock when only the walk applies, so
  sync(2) does not call it. syncfs(2) still reaches `->sync_fs` through
  `sync_filesystem`, which does not test that flag (verified).
- Errors: `sync_inodes_sb` is void, so writeback errors surface only
  through the superblock's `s_wb_err` errseq, which syncfs(2) checks
  per fd. Overlayfs ignores them for non-volatile mounts
  (`ovl_sync_status`). To keep "syncfs OK means durable", the walk must
  sample each backing superblock's `s_wb_err` against a per-connection
  cursor set when the superblock joins the set, as dcfs's syncfs on a
  backing fd does through its `f_sb_err`.

Why overlayfs can and FUSE passthrough does not: overlayfs holds the
upper mount for life and its data path is entirely in the kernel;
passthrough holds files per registration and was designed for the data
path only (inference about the history; the structure is verified).

Upstreamability: the stall argument (2d82ab251ef0) does not apply, since no
server request is sent, and registration already needs CAP_SYS_ADMIN. The
new questions are lifetime of the set, errseq, lockdep, and that a stalled
backing stalls syncfs(2) of the FUSE mount (as with overlayfs). Outline
for fuse-devel:

```text
fs/fuse/fuse_i.h : a per-connection set of backing superblocks
fs/fuse/backing.c: fuse_backing_open adds the superblock (deduplicated);
                   it leaves the set only when the connection ends
fs/fuse/inode.c  : fuse_sync_fs, for wait 1 and fc->passthrough: walk the
                   set, down_read(s_umount), sync_filesystem(), up_read,
                   then errseq_check_and_advance per superblock; then the
                   existing FUSE_SYNCFS if fc->sync_fs is set
                   SB_I_SKIP_SYNC when only the walk applies
```

### (c2) Learning of a syncfs without the request

fanotify has no syncfs event. A tracepoint or eBPF program runs beside or
after the call: a hook after syncfs returned cannot make it durable
before it returns, and one before it cannot block it without waiting on
a clock. Correctness would rest on timing: rejected (no timers).

### (c3) Making the write path durable

- Open backing files O_DSYNC or O_SYNC for passthrough: every write goes
  through `fuse_passthrough_write_iter` and `backing_file_write_iter` with
  the iocb flags, so each write waits for the journal commit: a flush per
  write, and creates and renames are still missed. Rejected.
- fsync per create or rename: a per-operation flush; dcfs's rule is that
  a sync point uses syncfs, never the fsync of one file or directory.
- Writeback of the FUSE superblock's own inodes does nothing for the
  backing data: the passthrough file's mapping is the backing inode's
  (verified by structure, not run).
- `sync -f FILE` is syncfs on an fd: the same path. fsfreeze: FUSE has no
  `freeze_fs`, so `freeze_super` only syncs the FUSE superblock (the same
  no-op for backing data) and does not block passthrough writes
  (inference; `freeze_super` not read in full).

## 4. What syncfs must cover, and which option covers it

- Passthrough file data: (a), (b) via the handler's syncfs of each
  backing filesystem; (c1) yes.
- Fallback writes (dcfs writes to the backing): (a), (b) via the handler;
  (c1) for superblocks in the set.
- Backing metadata (creates, renames, setattr): (a), (b) via the handler;
  (c1) for superblocks in the set, which needs the new registration.
- dcfs's cache database: (a), (b) the handler may; not in the
  application's contract; (c1) no, since no dcfs code runs.
- Errors: (a), (b) through the handler's backing descriptor; (c1) needs
  the per-superblock errseq cursor.
- Kernels: (a) 6.18 and later; (b) and (c1) only kernels that carry the
  patch (none today).

## 5. The interim mechanism

`mount.fuse.dcfs` makes a read-only remount durable: `fuse_reconfigure`
calls `sync_filesystem` (a no-op for backing data, as above), so the
helper remounts, then asks the daemon through a dcfs ioctl on the mount
root to run a sync point, and reverts the remount on failure. The ioctl
is also how a program makes a dcfs mount durable until syncfs(2) reaches
the daemon. It is a workaround for callers that know about dcfs; plain
`syncfs(2)`, `sync -f` and `sync(2)` called by other programs still do
not run it (sync(2) does reach the backing through the kernel's own
syncing of every superblock). I did not read the implementation.

## 6. Recommendation

1. All kernels 6.12 and later, now: the interim ioctl and helper, and the
   README text that syncfs(2) does not reach the backing yet and how to
   make a mount durable (the ioctl). Under russ's ruling this is a bridge
   to the fix, not the end state.
2. Kernel patch to propose first: the opt-in flag (b), by joining Zuber's
   series. It is already in flight with a selftest, it is the smallest
   change, and it needs dcfs only to handle one opcode with the sync point
   dcfs already has; dcfs's handler can also sync its own cache database
   at the same time. Ask for the opener-capability check recorded at open
   time (Miklos's objection to the v1 check), and a renumbering for
   v7.3. Cost: months, and kernels without it stay on the interim.
3. Then, if russ wants no server round trip at all, propose (c1). It
   removes the stall objection and makes syncfs(2) work even if dcfs is
   slow, but it is a larger patch (set tracking, errseq, lockdep) and is
   complete only with the new per-filesystem registration in dcfs, with
   its umount cost. Why (b) first: the flag exists upstream already and
   decides the privilege question Miklos raised; (c1) would reopen the
   design of passthrough's lifetime rules. This is my judgment.
4. Not (a) except for its side benefit; not (c2) or (c3).

By kernel:

- 6.12 to 6.17, and any kernel without the patch: the interim ioctl and
  helper only; syncfs(2) and sync -f on a dcfs mount remain a documented
  bug, with sync(2), fsync of a file or directory and unmount durable.
- 6.18 and later: the same until a patch is carried; fuseblk (a) would
  work from here but is not worth its price.
- A kernel with (b) or (c1): the fix, with the interim ioctl kept for
  older kernels.

Not verified: loop autoclear and detach details; FUSE-on-FUSE lockdep;
umount(8) helper naming for `fuseblk.dcfs`; whether dcfs's held
descriptors already pin the backing mounts; the upstream v2 of Zuber's
series; the interim mechanism's code; every 2021 list position other than
Kurz's own text.
