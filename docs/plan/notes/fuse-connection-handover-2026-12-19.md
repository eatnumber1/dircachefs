# A FUSE connection that survives a restart

Written by: Opus 5.5 (2026-12-19), a worker for Product

Status: design exploration, no code changed. Row F1597; it would close
F1605 and F1607 and most of F1625. Kernel facts are from
`~/Sources/linux` at v6.12 (`git show v6.12:PATH`) and v7.3-rc7 (the
checkout's HEAD), systemd facts from `~/Sources/systemd` (v253-2473,
between v253 and v254) and the systemd.service(5) page of systemd 255.
Nothing was run: where a fact needs an experiment, section 9 describes the
test instead.

The asks this note answers:

- russ, 2026-12-18 (F1597): "keep the FUSE connection alive across a
  daemon crash by holding /dev/fuse in a process or fd store that outlives
  the daemon, so the new daemon takes over the same connection, open files
  keep working and their closes arrive as RELEASE." He chose "Deploy first,
  handover after".
- russ, 2026-12-19: "F1605 is fixed by keeping the FUSE connection alive
  (e.g. by saving the fd in systemd). Let's explore that option." And:
  "reconstruct as much state as possible after a crash".
- F440 (russ, 2026-12-19): dcfs drops libfuse and speaks the FUSE protocol
  itself. This note depends on that (section 2.5).

## 0. The answer in brief

- **The connection does survive.** The kernel aborts a FUSE connection only
  when the last `struct file` of `/dev/fuse` for it is released, not when
  the daemon dies. Any process or service manager holding a reference to
  the same open file (a `dup`, an inherited descriptor, `SCM_RIGHTS`, the
  systemd fd store) keeps it connected. The requests the dead daemon read
  but never answered stay on the device's processing list; their callers
  wait, uninterruptibly once the request was read. A new daemon can answer
  them by their unique id through the kept descriptor, or have the kernel
  queue them again with `FUSE_NOTIFY_RESEND` (Linux 6.9, within dcfs's
  minimum of 6.12).
- **The kernel keeps its half; dcfs must keep its half.** The kernel keeps
  nodeids, its lookup counts, open files, the registered passthrough
  backing ids and the negotiated INIT. dcfs keeps today, in memory only,
  the lookup counts, the fh table, which backing id each inode has, the
  writer state, the removed records with their descriptors, and the
  negotiated INIT. All of that must outlive the process. The note proposes
  a **connection store**: a second SQLite database on tmpfs
  (`/run/dcfs/...`), `synchronous=OFF`, written ahead of each reply that
  changes the kernel's state, plus the few descriptors that cannot be
  reopened (objects with no name left) held beside `/dev/fuse`.
  `synchronous=OFF` is enough because the connection store is worth
  nothing after a kernel crash or power loss, which end the connection
  too; a process crash loses no committed transaction.
- **Who holds the descriptors.** Today's deployment runs each daemon in a
  systemd *mount* unit generated from fstab, and the fd store is a
  *service* unit feature only (`FileDescriptorStoreMax=` is in
  systemd.service(5); `src/core/mount.c` has no fd store). So the fd store
  needs a new deployment shape (a service per instance). The alternative
  that works under mount units, plain `mount -a` and no systemd at all is a
  **keeper**: a small process of dcfs's own that holds the descriptors,
  restarts the daemon when it dies, and hands them over. The note
  recommends the keeper, and asks russ (section 12).
- **What it deletes:** the adoption (`DirCacheFS::Adopt`, `EndAdopted`),
  the `/proc` scan (`dcfs/dead_holders.*`, `dcfs/dead_holder_scan.*`), its
  inotify watches, the `held_mounts` table, and F1605's misses. F1607
  closes too, because the connection store and the connection outlive a
  poisoned cache database. A connection that really dies (the keeper
  killed, a kernel request timeout, an admin's `abort`) still leaves a dead
  mount, but the connection store then names every writer exactly, so the
  fallback needs no scan (section 7).
- **The hard part** is not the kernel; it is making every in-flight
  request finish exactly once across the restart (section 5), and making
  every start-time step that assumes "a new mount's kernel holds no
  nodeids" (`dir_cache_fs.h`, `lookups_`'s comment) take the held ones
  into account. Model first: `formal/lifetime.tla` gains a `Takeover`
  beside `Crash` and `Restart`, and `formal/dcfs_steps.tla` loses `Adopt`
  (section 11).

## 1. The problem

When the daemon dies today, its `/dev/fuse` descriptor is its only one,
so the kernel aborts the connection. Files opened with passthrough keep
reading and writing the backing file: the write path checks no
connection (`fs/fuse/passthrough.c:fuse_passthrough_write_iter`, Linux
v6.18 and v7.3-rc7, `docs/design.md`, "Access times"). The next start
mounts a new connection and, to learn which of those writers still write,
scans `/proc` for descriptors of the dead mount (F1555, F1596). The scan
cannot be exact (F1605): a holder that forks and closes during the scan,
a descriptor in flight in `SCM_RIGHTS`, an exited thread-group leader
whose threads live, a thread after `unshare(CLONE_FILES)`, an LSM refusal,
and possibly a writable shared mapping with no descriptor. When it misses
one, `EndAdopted` ends an open that is still written, and dcfs serves
stale attributes (`formal/limitations/scan_misses_a_holder`). After a
poisoned run (F1607) the fresh database has no `held_mounts` rows, so
nothing is adopted at all. And the dead mount itself serves what the
kernel cached forever, `ENOTCONN` for the rest (F1625).

All of this follows from one event: the connection ends while its files
live. If the connection never ends, every close arrives as a `RELEASE`
and every eviction as a `FORGET`, as in a run that never stopped.

## 2. Kernel facts

### 2.1 What ends a connection

- **v6.12**, `fs/fuse/dev.c:fuse_dev_release`: the release of a
  `/dev/fuse` file ends the requests on *its* processing lists
  (`end_requests(&to_end)`, which fails them with `ECONNABORTED`), and only
  `if (atomic_dec_and_test(&fc->dev_count))`, the last device of the
  connection, calls `fuse_abort_conn(fc)`.
- **v7.3-rc7**, same function, restructured around `struct fuse_chan`:
  it ends its own processing lists, removes the device from
  `fch->devices`, and calls `fuse_chan_abort(fch, false)` only when that
  list is empty (`last = list_empty(&fch->devices)`).
- `release` is a `file_operations` method: the VFS calls it when the last
  reference to the `struct file` goes (`fput`), not at each `close(2)`. A
  `dup`, a descriptor inherited across `fork`, or one passed with
  `SCM_RIGHTS` (the systemd fd store receives it this way) references the
  same `struct file`. So while another process holds such a reference, the
  daemon's death closes its descriptor without calling `fuse_dev_release`
  at all: the processing lists are untouched and the connection stays
  connected.
- A *clone* (`FUSE_DEV_IOC_CLONE`, a second `open("/dev/fuse")` attached to
  the connection) is a separate `struct file` and a separate `fuse_dev`
  with its own processing lists. If the daemon dies holding a clone that
  nobody else holds, that clone's release fails its requests with
  `ECONNABORTED`, without aborting the connection. Rule: every device
  descriptor the daemon reads from is held by the keeper, or the daemon
  reads from one only. dcfs today reads from one (libfuse's single-threaded
  loop).
- Other aborts, which the handover cannot prevent: an unmount
  (`fs/fuse/inode.c:fuse_conn_destroy`, v6.12: `fuse_abort_conn` after the
  optional `DESTROY`), `umount -f` (`fuse_umount_begin`), a write to
  `/sys/fs/fuse/connections/N/abort`, and, since Linux 6.15, the request
  timeout: `fs/fuse/req_timeout.c:fuse_init_server_timeout` (v7.3-rc7)
  applies `fs.fuse.default_request_timeout` to a server that asked for none
  and caps any with `fs.fuse.max_request_timeout`; `fuse_check_timeout`
  aborts the connection when the oldest pending or processing request is
  older (sysctls from commit `0f6439f61a6e`, `v6.15-rc1`). Both sysctls are
  0 by default. An administrator who sets one turns a slow takeover into an
  abort (section 7 covers the abort).

### 2.2 What the waiting callers see

`fs/fuse/dev.c:request_wait_answer` (v6.12; the same at v7.3-rc7 line
~746):

- Before the daemon reads the request (`FR_PENDING`), any signal queues an
  interrupt mark, and a fatal signal takes the request back (`-EINTR`): the
  caller can be killed.
- After the daemon read it (`FR_SENT`, on a processing list), the waits are
  first interruptible (a signal queues a `FUSE_INTERRUPT`), then killable, and
  then, for a request already in userspace,
  `wait_event(req->waitq, test_bit(FR_FINISHED, ...))`: **uninterruptible**. A
  caller whose request the dead daemon read sits in state D, unkillable, until a
  reply, a resend and a reply, or an abort.
- Background requests (`RELEASE`, readahead) block no caller; synchronous
  ones that arrive during the gap (`LOOKUP`, `GETATTR`, `FLUSH` at each
  `close(2)` of a dcfs file) wait pending, killably, for the new daemon.
  Passthrough `read`/`write` need no daemon and go on.

### 2.3 Answering after a restart: by unique, or by resend

- The processing list belongs to the `fuse_dev` of the kept `struct file`.
  A reply written through that descriptor by any process is matched by
  `request_find(fpq, oh.unique)` (v6.12 `fuse_dev_do_write`). So a new
  daemon that knows the unique id of a request the dead one read can answer
  it directly, with no resend.
- `FUSE_NOTIFY_RESEND` (notification code 7) moves every request on every
  device's processing lists back to the head of the input queue, marks it
  `FUSE_UNIQUE_RESEND` (bit 63 of `unique`) and clears `FR_SENT`
  (v6.12 `fs/fuse/dev.c:fuse_resend`; v7.3-rc7
  `fs/fuse/dev.c:fuse_chan_resend`, called from
  `fs/fuse/notify.c:fuse_notify_resend`). Added by `760eac73f9f6` with
  `FUSE_HAS_RESEND` (init flag bit 39) and protocol 7.40, in `v6.9-rc1`.
  The kernel checks no negotiated flag before resending; `FUSE_HAS_RESEND`
  only tells the daemon the kernel can. The daemon must echo the unique as
  received, bit 63 included, since that is the value on the request.
- An interrupted request that is resent gets its `FUSE_INTERRUPT` again:
  `fuse_dev_do_read` queues one whenever it hands out a request with
  `FR_INTERRUPTED` set (v6.12 and v7.3-rc7, `queue_interrupt` after
  `list_move_tail(... processing ...)`).
- The resend path has needed fixes: `42815f8ac54c` and `246014876d78`
  (`v6.10-rc1`), `97f30876c943` (`v6.11-rc7`, stable 6.9+),
  `f8fce75fedf7` (`v7.2-rc1`: stale `intr_entry` after a resend) and
  `ed9c881f3b49` (`v7.3-rc1`, "fix race between interrupt and resend",
  `Cc: stable # 6.9`). Whether the last two reached the 6.12 stable series
  is unchecked; section 9 pins the behaviour dcfs relies on instead of the
  version.
- A `FORGET` is never on a processing list: it is dequeued and freed when
  read (`fuse_read_single_forget`, `fuse_read_batch_forget`). A `FORGET` the
  dead daemon read but did not apply is lost; resend does not bring it
  back. The same holds for an `INTERRUPT` (but see above: resend re-queues
  it).
- Notifications (`FUSE_NOTIFY_INVAL_INODE`, which dcfs sends through
  `SessionLoop::DropAttributes`) are fire-and-forget writes. One the dead
  daemon did not get to write is lost.

### 2.4 Passthrough backing ids

- `FUSE_DEV_IOC_BACKING_OPEN` puts a `struct fuse_backing` in the
  connection's `idr` (`fs/fuse/backing.c:fuse_backing_open`,
  `fc->backing_files_map`, v7.3-rc7); the ids live as long as the
  connection or until `FUSE_DEV_IOC_BACKING_CLOSE`. They survive the
  daemon's death with the connection.
- An inode with passthrough opens is bound to one backing:
  `fs/fuse/iomode.c:fuse_inode_uncached_io_start` refuses a different one
  (`-EBUSY`), and `fuse_file_io_open` refuses an open without
  `FOPEN_PASSTHROUGH` of an inode that has one (`-EINVAL`); both reach the
  caller's `open(2)` as `EIO` (v7.3-rc7). So after a takeover, a new open
  of an inode the old daemon's opens still hold must carry **the same
  backing id**. There is no ioctl to ask the kernel which id an inode has:
  the uapi has `FUSE_DEV_IOC_CLONE`, `BACKING_OPEN`, `BACKING_CLOSE` and
  `SYNC_INIT` only (`include/uapi/linux/fuse.h`, v7.3-rc7). The id must
  be persisted.
- A `fuse_backing` holds its own reference to the backing file, so a
  passthrough-registered object stays alive while its id is registered,
  whatever happens to the daemon's descriptors.

### 2.5 INIT and libfuse

The kernel sends `INIT` once per connection. A new daemon on a kept
connection gets none, so it must know what was negotiated (protocol minor,
flags, `max_write`, `max_readahead`, `max_pages`, `time_gran`,
`max_stack_depth`, whether passthrough is on). libfuse cannot resume:
`lib/fuse_lowlevel.c:fuse_req_opcode_sanity_ok` (libfuse at
`fe66006f`) refuses every opcode but `FUSE_INIT` with `EIO` until
`se->got_init`, and nothing sets it except the INIT handler. libfuse's
newer `fuse_service.c` (Oracle, 2025-2026) passes a `/dev/fuse`
descriptor to a sandboxed server over a socket but has no resume of a
negotiated session. With F440, dcfs parses INIT itself and can persist
its reply.

### 2.6 What the fd store's poll does with `/dev/fuse`

systemd closes a stored descriptor on `EPOLLHUP` or `EPOLLERR`
(`src/core/service.c:on_fd_store_io`). `fs/fuse/dev.c:fuse_dev_poll`
returns `EPOLLERR` when the connection is aborted, and also when the
device is not attached to a connection yet (v6.12: `fuse_get_dev` returns
NULL; v7.3-rc7: `fuse_get_dev` returns `-EPERM` unless `sync_init`). So:
store the descriptor only after `mount(2)` succeeded; after an unmount or
abort systemd drops it by itself, which is what is wanted.

## 3. The design

### 3.1 Pieces

1. **The kept connection.** The `/dev/fuse` descriptor of the mount is
   held by a holder (3.3) from just after `mount(2)` until the clean stop.
2. **The connection store.** `/run/dcfs/<instance>/connection.db`, SQLite,
   WAL, `synchronous=OFF`, owned by root, 0600. It holds what the kernel
   holds of dcfs and dcfs keeps only in memory today (section 4). Its
   header row names the boot id, the FUSE connection (the device number of
   the mount, which is also the `/sys/fs/fuse/connections/N` name), the
   cache database's identity, and a schema version.

   Why a separate database, not tables in the cache: the cache's commits
   are made durable at sync points, and every lookup would become a cache
   write; the connection store needs no durability at all (a kernel crash
   ends the connection), only atomicity across a process death, which
   SQLite gives with `synchronous=OFF` (SQLite's PRAGMA synchronous: "If
   the application running SQLite crashes, the data will be safe, but the
   database might become corrupted if the operating system crashes or the
   computer loses power"; quoted from memory of sqlite.org, to be checked
   against the pinned SQLite's docs). And it outlives a poisoned cache database
   (section 6.4). It lives on tmpfs so its writes reach no disk; on a
   system whose `/run` is a disk, the boot id in its header marks a file
   from an earlier boot as stale.
3. **The descriptor table.** Beside `/dev/fuse`, the holder keeps the
   descriptors that cannot be reopened by handle: the instance lock's
   (so that no other daemon or `fsck.dcfs` takes the database during the
   gap: a `flock` belongs to the open file description, which the holder's
   reference keeps), and one per object that may have no name left
   (`removed_`, `tmpfiles_`, a `BackingFile` whose last link went). Each
   is named by its nodeid.
4. **The takeover**, at a start that finds a live connection (section 5).

### 3.2 The write-ahead rules

These are the invariants the code must keep; each is a model property
(section 11).

- **W1, ahead of the reply.** A reply that changes the kernel's state
  (an entry reply: +1 to a nodeid's lookup count; an `OPEN`/`CREATE`
  reply: an fh and maybe a backing id; an `OPENDIR` reply: an fh) is
  committed to the connection store before it is written. A crash between
  the commit and the write leaves the store one ahead of the kernel; the
  request is still on the processing list, and its completion (5.2)
  either replays the reply or, for a lookup, counts it once more. Ahead is
  the safe direction: a count too high keeps a row or a removed record
  until the unmount; a count too low would drop one the kernel still
  uses (`formal/lifetime.tla`'s `ReferencedServed`).
- **W2, behind the forget.** A `FORGET` or `BATCH_FORGET` is applied in
  one transaction after it is read. A crash before that loses it (2.3) and
  leaves the count high: W1's safe direction again.
- **W3, fh never reused.** The fh counter (`next_handle_`) is persisted
  as a high-water mark, advanced in the same transaction as the open. It is
  not derived from the largest live fh at the takeover: a `RELEASE`
  applied just before a crash removes its fh, and a counter rebuilt from
  the survivors could hand that fh out again, to which the resent `RELEASE`
  would then apply.
- **W4, a request with no start record had no effect.** Before a request
  touches the backing filesystem or commits to the cache, its start
  record (unique, opcode, the nodeids and names it acts on) is committed.
  The takeover finishes each recorded request (5.2) and has the kernel
  resend the rest (`FUSE_NOTIFY_RESEND`), which is safe because they did
  nothing. A pure read that touches the backing (a `READ` dcfs serves, a
  fill) needs no record if repeating it is harmless.
- **W5, unknown fh.** A `RELEASE` or `RELEASEDIR` of an fh the store does
  not hold has been applied already (W3 makes that the only cause); it is
  answered 0 and changes nothing.
- **W6, descriptors before they become irreplaceable.** The descriptor
  `HoldForRemoval` takes before a backing removal is in the holder before
  that removal's syscall, and an `O_TMPFILE`'s before its reply.
- **W7, the row before the nodeid.** Every reply that hands out a nodeid
  follows the commit (not the durability) of its row. A process crash
  then never loses a row the kernel holds. This is believed true of the
  code today and is to be checked, not assumed.

### 3.3 The holder: a keeper, or the systemd fd store

**The keeper (recommended).** A mode of the dcfs binary, started by
`mount.dcfs` in place of the daemon today:

- It opens the instance lock, starts the daemon as its child with the
  lock's descriptor and a `socketpair`; the daemon mounts and sends its
  `/dev/fuse` descriptor back with `SCM_RIGHTS`, and later the per-object
  descriptors of 3.1 (3), each acknowledged, so the daemon knows the
  holder has it before W6's syscall.
- When the child exits: status 0 after a clean stop (the daemon says
  "end" first), the keeper closes everything and exits 0. Otherwise it
  starts a new daemon at once and hands it every descriptor with its name.
  No timer: if a started daemon dies before it reports the takeover
  complete, that counts as a failed takeover, and after a fixed number in
  a row (no clock involved) the keeper gives up: it closes everything, so
  the kernel aborts the connection, logs at ERROR and exits non-zero, which
  leaves today's dead mount and the fallback (section 7).
- It is single-threaded and does no I/O but `recvmsg`, `sendmsg`,
  `waitid` and `exec`. It sets its own `oom_score_adj` to -1000. Under a
  mount unit it lives in the unit's cgroup, so a stop of the unit, which
  runs `umount.fuse.dcfs` first, then signals what is left, ends it after
  the unmount.
- Works under systemd mount units, `mount -a` and no systemd at all, and
  needs nothing from the service manager. One mechanism for all
  deployments.

**The systemd fd store.** Facts (systemd.service(5), systemd 255;
`src/core/service.c`):

- `FileDescriptorStoreMax=N` (default 0, meaning no store) lets the main process
  store descriptors with `sd_pid_notify_with_fds(..., "FDSTORE=1\nFDNAME=...")`;
  `FDSTOREREMOVE=1` with `FDNAME=` drops them. They come back to the next main
  process as `LISTEN_FDS` and `LISTEN_FDNAMES` (`sd_listen_fds_with_names`). A
  duplicate of a stored file is suppressed (`same_fd`), and a store beyond `N`
  closes the extra descriptor with a warning in the journal and **no reply to
  the service** (`service_add_fd_store_set`, `-EXFULL`): the daemon must count
  its own stored descriptors against `$FDSTORE`.
- `FileDescriptorStorePreserve=` (systemd 254): `restart` (the default)
  keeps the store "as long as the unit is neither inactive nor failed, or
  a job is queued for the service, or the service is expected to be
  restarted"; `no` releases it at stop; `yes` keeps it while the unit is
  loaded, even inactive.
- So: a crash with `Restart=on-failure` keeps the store (the service is
  expected to restart); `systemctl restart` keeps it (a job is queued); a
  crash with `Restart=no`, or one that exhausts the start rate limit,
  leaves the unit failed and releases the store, aborting the connection;
  `systemctl stop` releases it (with `restart` or `no`).
- A notification sent just before the daemon dies is not lost to the
  `SIGCHLD`: systemd dispatches the notify socket at a higher priority
  "so that we can still identify to which service an exit message
  belongs" (`src/core/manager.c`, `SD_EVENT_PRIORITY_NORMAL-8` against
  `-6` for signals).
- **The fd store is a service feature; mount units have none.** Today
  each dcfs daemon runs in the mount unit generated from its fstab line
  (`test/qemu/guest/mount_dcfs_systemd.sh`: "The daemons live in their
  mount units'" cgroups). Using the fd store means a service per instance
  (`dcfs@<escaped mount point>.service`, `Type=notify`,
  `Restart=on-failure`, `FileDescriptorStoreMax=`) that performs the mount
  itself, with `mount.dcfs` asking systemd to start it, or fstab replaced by
  the service. That changes the deployment russ is about to use (M3), and
  leaves non-systemd mounts without the handover.

Both can coexist (the daemon stores into whichever it finds: `$FDSTORE`
set, or the keeper's socket), but that is two ways to test. The keeper is
recommended as the one way; the question is in section 12.

## 4. State, one item at a time

"Kernel" means the kernel keeps it across the gap; "cache" means the cache
database already has it, committed (a process crash keeps WAL commits that
are not yet durable); "store" means the connection store must get it;
"holder" means a descriptor kept by the keeper or the fd store.

| State | Where today | Across a takeover | Cost of keeping it |
| --- | --- | --- | --- |
| nodeid to row (identity, generation) | cache | cache (W7) | nothing new |
| lookup count per nodeid (`lookups_`) | memory | store, W1/W2 | a store write in each request that hands out or forgets nodeids, one transaction per request (a `READDIRPLUS` of many entries is one) |
| nodeid to backing handle (for 6.4) | cache | store, when the count goes 0 to 1 | one row insert per newly held nodeid, deleted at its last `FORGET` |
| removed records (`removed_`: row copy and descriptor) | memory | store (row fields) and holder (descriptor), W6 | rare: objects removed while the kernel holds them |
| unnamed `O_TMPFILE`s (`tmpfiles_`) | memory | store and holder | rare |
| fh table (`open_files_`: inode, writable, own-fd flags) | memory | store, W1, W3 | one write per `OPEN`/`CREATE`/`RELEASE` |
| shared backing per inode (`BackingFile`): backing id, refs, writable refs, writable mode | memory | store (id, counts); the descriptor reopened by handle, or from the holder if the object has no name | one write per open and release, in the same transaction as the fh |
| `BackingFile::write_fd`, `write_fd_appends`, `own_fd` | memory | reopened at first use (they are reopens of the shared descriptor with other flags) | nothing |
| `capability_removed` | memory | store | a write per `REMOVEXATTR` of `security.capability` on an open file |
| `open_for_write_`, `open_files_held_` | memory | derived from the fh table | nothing |
| `written_` (set, and its held O_PATH descriptors) | memory | the set in store; descriptors not kept (they only save a disk read) | a write per first writable open of an inode |
| subvolume pins (`Pin`: handle and O_PATH descriptor) | memory | handles in store, reopened at the takeover (`CheckPinLive` already reopens by handle) | a write per new pin |
| negotiated INIT (flags, sizes, minor) | libfuse's session | store, once | one write per connection |
| interrupts in flight | kernel (2.3) | kernel: resent with their requests | nothing |
| requests read, not answered | kernel processing list | kernel; finished by 5.2 | W4's start record per mutation |
| kernel attribute and entry caches | kernel | kernel, unchanged | nothing; but see the next row |
| a `DropAttributes` the dead daemon did not send | lost | redone from the start record (5.2) | in W4's record |
| adoption state (`adopted_`, watches, scans) | memory | deleted (section 6) | nothing |
| `last_sync_`, `failed_at_inserts_`, `durable_point_due_` | memory | lost; the takeover runs a sync point first | nothing |
| mountpoints and stubs logged | memory | lost; a repeated log line | nothing |

The cost of a store write is to be measured, not estimated: step 3 of
section 11 measures it against today's request times. The largest stream
is the lookup counts. If a write per request is too dear, the
alternative is to give up exact counts: after a takeover every nodeid of
unknown count is treated as held until the unmount (no `removed_` record
or held row is ever dropped early; the cost is rows and descriptors kept
too long). That is correct but leaks for a long-lived mount, so the note
proposes exact counts first.

### 4.1 What the cache's own recovery must change

The takeover is an unclean start of the cache (`clean_shutdown = 0`), so
`StartRun`'s recovery runs as today, with three changes, because today
every start may assume the kernel holds nothing:

- `ForgetUnnamedRows` (the sweep of nameless rows) must spare a row whose
  nodeid has a count or an fh in the store (an `O_TMPFILE` still open).
- `ProbeRecoveredRows` may find a recovered row's object freed (`ESTALE`)
  while the kernel holds its nodeid; it keeps answering `ESTALE`, as
  today, but the row's lookup count stays in the store until its last
  `FORGET`.
- A recovered dirty row of an inode with a writable fh in the store stays
  unknown (it is in `open_for_write_` again), not probed into a clean
  state.

## 5. The takeover

### 5.1 Order

1. The new daemon receives its descriptors (keeper socket or
   `LISTEN_FDS`) and opens the connection store; it checks the header
   (boot id, connection, cache identity, schema version). A mismatch is a
   failed takeover: the store is not this connection's.
2. It opens the cache database (the instance lock is already held by the
   kept descriptor) and runs the recovery of 4.1 against the store.
3. It rebuilds its maps from the store: lookup counts, removed records
   (descriptors from the holder), fh table, backing files (reopening the
   shared descriptors by handle; the backing ids are the stored ones),
   written set, pins.
4. It finishes every request that has a start record (5.2), writing each
   reply by its unique id through the kept descriptor.
5. It sends `FUSE_NOTIFY_RESEND`, which requeues every other request the
   dead daemon read; by W4 those had no effect.
6. It runs a sync point, reports "takeover complete" to the keeper, and
   serves. The first requests it reads are the resent ones (they are put
   at the head of the queue).

### 5.2 Finishing a recorded request

The single-threaded loop has at most one request being served, plus at
most one read ahead by `SessionLoop::Drain` (which has not started, so it
has no record). So there is at most one start record, and the store keeps
one slot for it (with coroutines, one per request in flight).

For a recorded request the new daemon decides from the record and the
cache's phase marks (the dirty row the request's phase 1 committed):

- **Reply recorded** (the daemon composed it and died before or after
  writing it): write it again. If the first write had succeeded the
  request is gone from the processing list and the kernel answers
  `ENOENT` to the second write, which is harmless.
- **No phase 1 committed**: nothing happened; resend it like the rest.
- **Phase 1 committed, backing call possibly made**: the operation's
  completion probe, the same question recovery asks of a dirty row (did
  the backing change happen?), answered from the backing: for a `MKDIR`,
  `CREATE`, `MKNOD`, `SYMLINK`, `LINK`, whether the name exists and is not
  the row cached before; for an `UNLINK`/`RMDIR`, whether it is gone; for
  a `RENAME`, which name holds the object; for a `SETATTR`, `SETXATTR`,
  `REMOVEXATTR` or a write dcfs serves itself, nothing to decide (repeating
  them is harmless: absolute values, an absolute offset; an `O_APPEND`
  write dcfs serves is the exception and must record its offset). Then
  phase 3 and the reply as the first daemon would have made them, the
  kernel attribute drops of the record's nodeids included (2.3: the lost
  `DropAttributes`). dcfs already treats out-of-band backing changes as
  unsupported, so "the name exists now" is read as "the request made it".

This is NFS's duplicate request cache problem, smaller: one slot, and the
cache's phase marks already say where a mutation stopped. It is the part
of the design with the most cases, and the model must carry it before the
code (section 11).

## 6. What it deletes and what it closes

### 6.1 Deleted

- `dcfs/dead_holders.{h,cc}` and `_test`, `dcfs/dead_holder_scan.{h,cc}`
  (the `/proc` scan and its helper thread), `DirCacheFS::Adopt`,
  `EndAdopted`, `adopted_`, `adopted_watch_`, `watched_`,
  `adopted_closes_`, `scan_done_`, `scan_`, the closes sets,
  `Context::adopted`, and `SessionLoop`'s extra descriptors for them.
- The `held_mounts` table (`dcfs/schema.sql:held_mounts`) and its statements.
- In the model: `dcfs_steps.tla`'s `Adopt`, `AdoptNothing`, `DeadWrite`,
  `DeadClose`; `dcfs_atime.tla`'s `ScanSeesNoHolder`;
  `formal/limitations/scan_misses_a_holder`,
  `dead_writers_no_fusectl`, `dead_close_before_start`,
  `dead_writer_limits`; the `adopted_*` known bugs.
- The dead-mount kernel facts that only adoption needed
  (`FindTheWriterTest` in `kernel_facts_dead_mount_test`); the ones that
  describe what a dead mount does stay for the fallback (section 7).
- The concurrency the scan brought (design.md, "Concurrency, today": "The
  one other thread, the adoption's scans of `/proc`"): back to one
  thread.

### 6.2 Closed

- **F1605**: nothing is scanned; every close of every open arrives as a
  `RELEASE` on the same connection.
- **F1555's dead-mount half**: writers left at a crash are simply this
  connection's writers.
- **F1625**, for crashes and restarts: there is no dead mount to pin. It
  stays for a connection that really dies (section 7).
- **F1604** (a dead mount's writer that writes and closes between a
  clean stop and the next start leaves its write unmarked) closes for a
  restart through the keeper: no stop happens, the writer stays this
  connection's, and its row stays dirty until its `RELEASE`. A stop that
  still leaves a dead mount (a `SIGTERM` under question 2 of section 12)
  takes the fallback of section 7, whose start makes each writer of the
  old store a writer again (`BeginWriting`'s phase 1, so its row is dirty
  and a sync point does not clear it) before it serves; that closes the
  F1604 window too, which today's scan leaves open because it finds no
  holder once P has closed.

### 6.3 Unchanged

The clean stop by unmount, the sync point, `FinishRun` and the
clean-shutdown flag; the cache's crash recovery after a power loss or a
kernel crash (the connection is gone then, and so is the store's worth).

### 6.4 The poisoned cache (F1607)

Today the poisoned daemon aborts the connection, renames the database
aside and exits 32 (design.md, "poisoned"). With the handover it renames
the database and exits **without** aborting. The keeper starts a new
daemon, which finds no cache database but a live connection and a store
whose header names the old cache's identity. It makes a fresh database
and seeds it from the store: a row for each held nodeid, with its id,
generation and backing handle, every attribute unknown (as a fresh
database starts with `sync_owed`). The fresh database's id allocation
starts above the largest seeded id. Then the takeover goes on as in 5.1,
and every writer the old run had is a writer of this one. So F1607
closes too, and the seeding is why the store keeps the handle per held
nodeid (section 4's third row).

Open point: a row keyed only by handle, with no name or parent, must be
servable (a `LOOKUP` below it, a `GETATTR`, an open). The NFS export path
already resolves by handle, which suggests it is; to be checked against
`DirCacheFS`'s requirements of a row.

## 7. When the connection really dies

The handover does not cover: the keeper killed (`SIGKILL` by an admin, or OOM
despite -1000), the fd store released (a failed unit, `systemctl stop` with a
crashed daemon), a kernel request timeout (2.1), an admin's `abort` or
`umount -f`, and a keeper that gives up after repeated failed takeovers. In each
the kernel aborts the connection while files may stay open, as today.

Today's answer is the adoption scan. The store makes a better one
possible, with no `/proc` and no misses: the store names every fh of the
dead connection and whether it was writable. The next start (on a new
connection, after the admin unmounted the dead one, as README "Shutdown,
crashes and restarts" requires) treats every inode with a writable fh in
the old store as written, attributes unknown, until the dead
connection's superblock is gone. The superblock lives exactly as long as
the mount or an open file pins it (design.md, "Access times":
`fuse_ctl_add_conn`, `fuse_conn_destroy`), and after the unmount only
open files and the like pin it, so "its `/sys/fs/fuse/connections/N` is
gone" means "every open of it has ended". It never ends a writer early
(the F1605 class cannot occur); it may keep an inode unknown longer than
needed, while a reader of the dead mount holds the superblock. That
costs a `statx` per attribute request of those inodes, not correctness.
When to look again without a timer: at each request that touches such an
inode, a `stat` of the connection's directory (cheap, no other
filesystem). Without fusectl, the inodes stay unknown until the next
clean start, a stated limitation in place of
`formal/limitations/dead_writers_no_fusectl`.

Whether to keep any fallback at all is a question for russ: a
keeper-killed crash is rare, but the alternative (serve stale attributes
silently) breaks CacheNeverWrong. The note recommends the store-based
fallback, which is small: no scan, no thread, no watches.

## 8. Clean stop, the mount helper, upgrades

- **Clean stop.** The connection should end at the unmount and only
  there: `umount` aborts it in the kernel (`fuse_conn_destroy`), the
  daemon's read returns `ENODEV`, it makes today's clean shutdown, tells
  the keeper "end", releases the instance lock and exits 0; the keeper
  closes the rest and exits 0. `umount.fuse.dcfs` waits for the daemon's
  lock file today; it must wait for the keeper's exit instead (the keeper
  holds the lock's descriptor last).
- **Signals.** russ's ruling stands today: "on a signal just leave a dead
  mount" (design.md ~4651). With the handover a signalled daemon must
  tell the keeper whether to restart. Proposed: `SIGTERM`, `SIGINT` keep
  that meaning (the daemon tells the keeper "end" and aborts the
  connection, as today); a crash, `SIGKILL`, and a new explicit restart
  request (`SIGHUP`, or a `dcfs restart MOUNTPOINT` command) restart. A
  question for russ.
- **`mount.dcfs` and fstab.** `mount.dcfs` starts the keeper instead of
  the daemon; its startup channel waits for the daemon's report as now,
  relayed by the keeper. A `mount` of a mount point whose keeper is alive
  finds the instance lock held and refuses, as a second daemon does
  today.
- **Upgrades.** A restart through the keeper re-executes the binary from
  its installed path, so installing a new dcfs and asking for a restart
  upgrades it without unmounting. The store's schema version decides: a
  new binary reads the versions it knows; one it does not know is a failed
  takeover (and, after the keeper's count, the fallback). The keeper itself
  is the old binary until the next mount; its protocol with the daemon
  needs a version too, and should stay small enough to rarely change.
  (Per "Not shipped: no migrations", 2026-12-10, nothing older than the
  shipping version needs reading until dcfs ships.)

## 9. Kernel-facts tests that would pin the assumptions

Each in `test/qemu/guest/`, as a new `KernelFacts` case in C++, with a raw
`/dev/fuse` server (no libfuse), on every kernel the matrix runs (6.12 and
the test kernel):

1. **The connection outlives its daemon.** Mount with descriptor A; fork a
   holder that keeps a `dup` (and, a second case, one received by
   `SCM_RIGHTS`); `SIGKILL` the server; `stat` a new name from a third
   process: it blocks (not `ENOTCONN`); a new server reads the request
   through the holder's descriptor and answers; the `stat` returns.
   `/sys/fs/fuse/connections/N/waiting` counts the waiter meanwhile.
2. **A read request is finished by unique.** The server reads a `LOOKUP`
   and dies; the caller is in state D and survives `SIGKILL` (2.2); a new
   server writes the reply with the recorded unique; the caller returns.
   A second write of the same reply gets `ENOENT`.
3. **Resend.** As 2, but the new server sends `FUSE_NOTIFY_RESEND`, then
   reads the same request with bit 63 set, replies with that unique.
4. **An interrupt survives the resend.** The caller is signalled after the
   server read its request; the server dies; after the resend the new
   server reads an `INTERRUPT` for it (f8fce75fedf7 and ed9c881f3b49 are
   the fixes this guards; the test says which kernels have them).
5. **A FORGET is not resent.** The server reads a `FORGET` and dies; the
   new server's resend brings no `FORGET`.
6. **Backing ids survive and bind.** Register a backing id, open a file
   with passthrough, kill the server; a new server answers a second open
   of the same inode with the same id: passthrough works; with a new id:
   the open fails `EIO`; without `FOPEN_PASSTHROUGH`: `EIO` (2.4).
7. **A clone's death ends only its requests.** Read a request on a clone,
   close the clone: the caller gets `ECONNABORTED`, and a request on the
   main descriptor still works.
8. **Poll.** `/dev/fuse` polls `EPOLLERR` before the mount and after an
   abort, not between (2.6), which is what the fd store's auto-removal
   relies on.
9. **Request timeout.** With `fs.fuse.max_request_timeout` set (6.15+), a
   request held unanswered past it aborts the connection; with it 0 it does
   not.
10. **Reopen by handle of an unlinked, pinned object** (ext4, xfs, btrfs):
    `open_by_handle_at` of a file unlinked while a passthrough backing
    holds it. This decides whether an open `BackingFile` of an unlinked
    file needs the holder (W6) or a reopen suffices.

## 10. Risks and unknowns

- **Exactly-once completion (5.2)** is the riskiest piece: every mutation
  needs a completion probe, and a wrong one answers a caller wrongly
  after a crash (a `MKDIR` that succeeded reported `EEXIST`). The model
  must carry it, per opcode, before the code.
- **Hidden "the kernel holds nothing at start" assumptions.** The
  comment on `lookups_` says so outright; others may not. The model's
  `Takeover` will find the ones it models; a review of `StartRun` and every
  start-time sweep must find the rest.
- **The cost of the store writes** on the lookup path is unmeasured.
- **Resend's history**: five fixes since 6.9, two in 2026 (v7.2, v7.3)
  with a stable tag back to 6.9. dcfs can avoid relying on resend for the
  requests it recorded (answer by unique) but needs it for the rest.
  Tests 3 and 4 on 6.12 decide.
- **Callers in state D** during the gap: a takeover that never completes
  hangs them until the keeper gives up and the abort frees them. The
  keeper's give-up rule is count-based, so a daemon that hangs (rather
  than dies) during the takeover hangs them indefinitely; the keeper
  cannot tell a slow takeover from a hung one without a clock. A clock
  may decide efficiency, never correctness (AGENTS.md); here it would
  only decide when to give up, which is availability. Question for russ.
- **The keeper is new code that must never crash** and runs as root with
  the instance's descriptors. It must stay tiny; it is its own
  `cc_binary` mode with its own tests.
- **io_uring** (F333, later): FUSE over io_uring routes requests to ring
  entries, and a daemon's death cancels its entries
  (`fs/fuse/dev_uring.c:fuse_uring_cancel`, v7.3-rc7). Whether a new
  daemon can register entries again on a ring that was ready, and whether
  resend covers requests queued to the ring, is unchecked. The first
  handover should keep io_uring off, as dcfs does today.
- **The fd store, if chosen**: no acknowledgement and a silent close past
  `FileDescriptorStoreMax`; a failed unit releases it; and it needs a
  service-per-instance deployment.
- **Security**: the store and the holder carry descriptors on objects of
  any user's; the store is root-only on a root-only tmpfs path, and the
  keeper accepts descriptors only from its own child's socket.

## 11. Proposed steps, model first

1. **Model.** `formal/lifetime.tla` gains the connection store and a
   `Takeover` action beside `Crash`/`Restart`: the kernel's counts and
   opens survive, dcfs's are rebuilt from the store, and the write-ahead
   rules W1 to W6 are steps; `ReferencedServed` and `NodeidStable` must
   hold across a takeover, with known bugs for W1 reversed (the reply
   before the commit), W3 broken (fh rebuilt from the survivors) and a
   lost `FORGET` counted as applied. `formal/dcfs_steps.tla` replaces
   `Adopt`/`DeadWrite`/`DeadClose` with the takeover's writers (an open
   that lives through it) and keeps a dead-connection fallback per section
   7; the CacheNeverWrong invariant must then hold with no limitation cfg.
   The completion of a recorded mutation (5.2) is a new module or an
   extension of `dcfs_phase1.tla`, one probe per opcode.
2. **Kernel facts** 1 to 10 of section 9, on 6.12 and the test kernel.
3. **The connection store** written by today's daemon (no takeover yet),
   with its cost measured on the existing benchmarks.
4. **The keeper** and the descriptor handover, with a fault test that
   `SIGKILL`s the daemon under load and checks no caller hangs and no
   write is unseen (the F1605 trace `known_bugs/adopted_end_while_held`
   turned into a passing guest test).
5. **The takeover** (5.1), then the completion of recorded requests
   (5.2), opcode by opcode.
6. **Poison** (6.4): the fresh database seeded from the store.
7. **The fallback** of section 7, then the deletions of 6.1.

Steps 3 to 5 depend on F440 (dcfs's own FUSE protocol code).

## 12. Questions for russ

1. **Holder**: dcfs's own keeper (works under today's fstab mount units
   and without systemd; recommended), or the systemd fd store (needs a
   service per instance in place of the mount units; no handover without
   systemd)?
2. **Signals**: should `SIGTERM` keep "leave a dead mount" and a new
   explicit request restart in place (recommended), or should `SIGTERM`
   restart?
3. **Lookup counts**: exact (a connection-store write per request that
   hands out or forgets nodeids; recommended, pending the measurement of
   step 3), or "unknown means held until the unmount" (no write, rows and
   descriptors kept too long after a crash)?
4. **Fallback**: keep a dead-connection fallback for a keeper that dies
   (section 7, the store-based one: exact, no `/proc`; recommended), or
   accept stale attributes for writers left on a connection that really
   died, as a stated limitation?
5. **Giving up**: may the keeper use a clock to decide that a hung
   (not dead) takeover has failed, so that callers in state D are freed
   by the abort? It decides availability only; correctness holds either
   way (the fallback).
6. **Order against deployment**: russ chose "Deploy first, handover
   after" on 2026-12-18. The store and the keeper change the shape of what
   is deployed (the process tree under each mount unit); doing step 3 and
   4 before M3 would avoid redeploying. Keep the order?
